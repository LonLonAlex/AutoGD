#pragma once

#include <Geode/loader/Mod.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

using namespace geode::prelude;

namespace autogd {

inline constexpr std::size_t ObservationObjectCount = 24;
inline constexpr std::size_t FeaturesPerObject = 12;
inline constexpr std::size_t GlobalFeatureCount = 16;
inline constexpr std::size_t ActionHistoryCount = 8;
inline constexpr std::size_t FeaturesPerAction = 4;
inline constexpr std::size_t ActionHistoryFeatureCount =
    ActionHistoryCount * FeaturesPerAction;

using State = std::array<float,
    GlobalFeatureCount + ActionHistoryFeatureCount +
    ObservationObjectCount * FeaturesPerObject>;

struct ActionMemory {
    float distance = 0.0f;
    float holdFrames = 0.0f;
    float pressed = 0.0f;
    float outcome = 0.0f;
};

struct PolicyDecision {
    int action = 0;
    float oldLogProbability = 0.0f;
    float value = 0.0f;
    float jumpProbability = 0.5f;
};

// IPC adapter only. Neural networks, rollout buffer, GAE and PPO update are
// imported directly from GeoDashML's original Python files.
class PPOBridge {
public:
    PPOBridge() = default;
    PPOBridge(const PPOBridge&) = delete;
    PPOBridge& operator=(const PPOBridge&) = delete;
    ~PPOBridge() { shutdown(); }

    bool load() {
#if !defined(_WIN32)
        return false;
#else
        if (m_started) return m_process != nullptr;
        m_started = true;

        const auto resources = geode::Mod::get()->getResourcesDir();
        const auto workerPath = resources / "python" / "autogd_worker.py";
        const auto checkpointPath =
            geode::Mod::get()->getPersistentDir() / "autogd-geodashml-ppo.pt";
        const auto logPath =
            geode::Mod::get()->getPersistentDir() / "autogd-ppo-python.log";

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE childIn = nullptr, parentIn = nullptr;
        HANDLE parentOut = nullptr, childOut = nullptr;
        if (!CreatePipe(&childIn, &parentIn, &sa, 0) ||
            !CreatePipe(&parentOut, &childOut, &sa, 0)) {
            closeHandle(childIn); closeHandle(parentIn);
            closeHandle(parentOut); closeHandle(childOut);
            m_failed = true;
            log::error("AutoGD PPO: could not create Python pipes");
            return false;
        }
        SetHandleInformation(parentIn, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentOut, HANDLE_FLAG_INHERIT, 0);

        const auto errorLogWide = toWide(logPath.string());
        HANDLE errorLog = CreateFileW(
            errorLogWide.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr
        );

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = childIn;
        si.hStdOutput = childOut;
        si.hStdError = errorLog != INVALID_HANDLE_VALUE ? errorLog : childOut;

        PROCESS_INFORMATION pi{};
        const auto worker = toWide(workerPath.string());
        const auto checkpoint = toWide(checkpointPath.string());
        const auto cwd = toWide(resources.string());

        const std::array<std::wstring, 3> pythonLaunchers = {
            L"py.exe -3.13 -u",
            L"py.exe -3 -u",
            L"python.exe -u"
        };

        bool launched = false;
        for (const auto& launcher : pythonLaunchers) {
            std::wstring command =
                launcher + L" \"" + worker +
                L"\" --checkpoint \"" + checkpoint + L"\"";
            std::vector<wchar_t> writable(command.begin(), command.end());
            writable.push_back(L'\0');

            if (CreateProcessW(
                nullptr, writable.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi
            )) {
                launched = true;
                break;
            }
        }

        closeHandle(childIn);
        closeHandle(childOut);
        if (errorLog != INVALID_HANDLE_VALUE) closeHandle(errorLog);

        if (!launched) {
            closeHandle(parentIn);
            closeHandle(parentOut);
            m_failed = true;
            log::error(
                "AutoGD PPO: Python launch failed; install Python + numpy + torch"
            );
            return false;
        }

        m_stdin = parentIn;
        m_stdout = parentOut;
        m_process = pi.hProcess;
        closeHandle(pi.hThread);
        log::info("AutoGD PPO: original GeoDashML worker launched");
        return true;
#endif
    }

    bool runtimeReady() {
#if defined(_WIN32)
        return pollHandshake();
#else
        return false;
#endif
    }

    bool runtimeFailed() const { return m_failed; }

    PolicyDecision chooseAction(const State& state, bool explore) {
        PolicyDecision fallback{};
#if defined(_WIN32)
        if (!pollHandshake()) return fallback;

        const std::uint8_t type = MsgAct;
        const std::uint8_t flags = explore ? 1u : 0u;
        if (!writeExact(m_stdin, &type, sizeof(type)) ||
            !writeExact(m_stdin, &flags, sizeof(flags)) ||
            !writeExact(m_stdin, state.data(),
                static_cast<DWORD>(sizeof(float) * state.size()))) {
            fail("failed to send observation");
            return fallback;
        }

        WorkerResponse response{};
        if (!readExact(m_stdout, &response, sizeof(response)) ||
            response.type != RespAct || response.status != 0) {
            fail("invalid action response from Python worker");
            return fallback;
        }
        updateStats(response);
        return {
            std::clamp(response.action, 0, 1),
            response.logProbability,
            response.value,
            std::clamp(response.jumpProbability, 0.0f, 1.0f)
        };
#else
        (void)state; (void)explore;
        return fallback;
#endif
    }

    // Register the exact timing-fallback press as action=1 in the upstream
    // policy distribution, so stored training data matches executed input.
    void forceJump(const State& state, bool record) {
#if defined(_WIN32)
        if (!pollHandshake()) return;
        const std::uint8_t type = MsgForce;
        const std::uint8_t flags = record ? 1u : 0u;

        if (!writeExact(m_stdin, &type, sizeof(type)) ||
            !writeExact(m_stdin, &flags, sizeof(flags)) ||
            !writeExact(m_stdin, state.data(),
                static_cast<DWORD>(sizeof(float) * state.size()))) {
            fail("failed to record timing-fallback action");
            return;
        }

        WorkerResponse response{};
        if (!readExact(m_stdout, &response, sizeof(response)) ||
            response.type != RespForce || response.status != 0) {
            fail("invalid forced-action response from Python worker");
            return;
        }
        updateStats(response);
#else
        (void)state; (void)record;
#endif
    }

    // Passing a hazard is a non-terminal transition. Death terminates the
    // current level attempt in the upstream RolloutBuffer.
    void finishObstacle(bool survived) {
#if defined(_WIN32)
        if (!pollHandshake()) return;
        const std::uint8_t type = MsgFinish;
        const std::uint8_t outcome = survived ? 1u : 0u;

        if (!writeExact(m_stdin, &type, sizeof(type)) ||
            !writeExact(m_stdin, &outcome, sizeof(outcome))) {
            fail("failed to send obstacle outcome");
            return;
        }

        WorkerResponse response{};
        if (!readExact(m_stdout, &response, sizeof(response)) ||
            response.type != RespFinish || response.status != 0) {
            fail("invalid obstacle-outcome response from Python worker");
            return;
        }
        updateStats(response);
        ++m_unsaved;
#endif
    }

    std::array<float, ActionHistoryFeatureCount> historyFeatures() const {
        std::array<float, ActionHistoryFeatureCount> features{};
        const auto first = m_historyCount == ActionHistoryCount ? m_historyHead : 0;
        for (std::size_t i = 0; i < m_historyCount; ++i) {
            const auto& a = m_history[(first + i) % ActionHistoryCount];
            const auto base = i * FeaturesPerAction;
            features[base + 0] = a.distance;
            features[base + 1] = a.holdFrames;
            features[base + 2] = a.pressed;
            features[base + 3] = a.outcome;
        }
        return features;
    }

    void rememberAction(float distance, int holdFrames, bool pressed, bool survived) {
        auto& a = m_history[m_historyHead];
        a.distance = std::clamp(distance / 1800.0f, 0.0f, 1.5f);
        a.holdFrames = std::clamp(
            static_cast<float>(holdFrames) / 30.0f, 0.0f, 1.0f
        );
        a.pressed = pressed ? 1.0f : 0.0f;
        a.outcome = survived ? 1.0f : -1.0f;
        m_historyHead = (m_historyHead + 1) % ActionHistoryCount;
        m_historyCount = std::min<std::size_t>(
            m_historyCount + 1, ActionHistoryCount
        );
    }

    bool save() {
#if defined(_WIN32)
        if (!pollHandshake()) return false;
        const std::uint8_t type = MsgSave;
        if (!writeExact(m_stdin, &type, sizeof(type))) return false;

        WorkerResponse response{};
        if (!readExact(m_stdout, &response, sizeof(response)) ||
            response.type != RespSave || response.status != 0) {
            fail("Python PPO checkpoint save failed");
            return false;
        }
        updateStats(response);
        m_unsaved = 0;
        return true;
#else
        return false;
#endif
    }

    std::uint64_t successCount() const { return m_successes; }
    std::uint64_t failureCount() const { return m_failures; }
    std::size_t sampleCount() const { return static_cast<std::size_t>(m_decisions); }
    std::size_t unsavedCount() const { return m_unsaved; }
    std::uint64_t updateCount() const { return m_updates; }
    bool ready() const { return m_ready; }

private:
#if defined(_WIN32)
#pragma pack(push, 1)
    struct WorkerResponse {
        std::uint8_t type = 0;
        std::int32_t action = 0;
        float logProbability = 0.0f;
        float value = 0.0f;
        float jumpProbability = 0.5f;
        std::uint64_t decisions = 0;
        std::uint64_t updates = 0;
        std::uint64_t successes = 0;
        std::uint64_t failures = 0;
        std::uint8_t status = 0;
    };
#pragma pack(pop)
    static_assert(sizeof(WorkerResponse) == 50);

    static constexpr std::uint8_t MsgAct = 1;
    static constexpr std::uint8_t MsgFinish = 2;
    static constexpr std::uint8_t MsgSave = 3;
    static constexpr std::uint8_t MsgShutdown = 4;
    static constexpr std::uint8_t MsgForce = 5;
    static constexpr std::uint8_t RespReady = 0xA0;
    static constexpr std::uint8_t RespAct = 0xA1;
    static constexpr std::uint8_t RespFinish = 0xA2;
    static constexpr std::uint8_t RespSave = 0xA3;
    static constexpr std::uint8_t RespShutdown = 0xA4;
    static constexpr std::uint8_t RespForce = 0xA5;

    HANDLE m_stdin = nullptr;
    HANDLE m_stdout = nullptr;
    HANDLE m_process = nullptr;
#endif
    bool m_started = false;
    bool m_ready = false;
    bool m_failed = false;
    std::array<ActionMemory, ActionHistoryCount> m_history{};
    std::size_t m_historyCount = 0;
    std::size_t m_historyHead = 0;
    std::size_t m_unsaved = 0;
    std::uint64_t m_decisions = 0;
    std::uint64_t m_updates = 0;
    std::uint64_t m_successes = 0;
    std::uint64_t m_failures = 0;

#if defined(_WIN32)
    static std::wstring toWide(const std::string& utf8) {
        if (utf8.empty()) return {};
        const int length = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
            static_cast<int>(utf8.size()), nullptr, 0
        );
        if (length <= 0) return {};
        std::wstring wide(static_cast<std::size_t>(length), L'\0');
        if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
            static_cast<int>(utf8.size()), wide.data(), length
        ) != length) {
            return {};
        }
        return wide;
    }

    static void closeHandle(HANDLE& h) {
        if (h && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            h = nullptr;
        }
    }

    static bool writeExact(HANDLE h, const void* data, DWORD size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        DWORD total = 0;
        while (total < size) {
            DWORD written = 0;
            if (!WriteFile(h, bytes + total, size - total, &written, nullptr) ||
                written == 0) return false;
            total += written;
        }
        return true;
    }

    static bool readExact(HANDLE h, void* data, DWORD size) {
        auto* bytes = static_cast<std::uint8_t*>(data);
        DWORD total = 0;
        while (total < size) {
            DWORD received = 0;
            if (!ReadFile(h, bytes + total, size - total, &received, nullptr) ||
                received == 0) return false;
            total += received;
        }
        return true;
    }

    bool pollHandshake() {
        if (m_ready) return true;
        if (m_failed || !m_process || !m_stdout) return false;

        DWORD available = 0;
        if (!PeekNamedPipe(m_stdout, nullptr, 0, nullptr, &available, nullptr)) {
            fail("Python worker pipe closed");
            return false;
        }
        if (available < sizeof(WorkerResponse)) {
            if (WaitForSingleObject(m_process, 0) == WAIT_OBJECT_0) {
                fail("Python worker exited before ready; see autogd-ppo-python.log");
            }
            return false;
        }

        WorkerResponse response{};
        if (!readExact(m_stdout, &response, sizeof(response)) ||
            response.type != RespReady || response.status != 0) {
            fail("invalid Python worker handshake");
            return false;
        }
        updateStats(response);
        m_ready = true;
        log::info(
            "AutoGD PPO: original GeoDashML runtime ready ({} decisions, {} updates)",
            m_decisions, m_updates
        );
        return true;
    }

    void updateStats(const WorkerResponse& r) {
        m_decisions = r.decisions;
        m_updates = r.updates;
        m_successes = r.successes;
        m_failures = r.failures;
    }

    void fail(const char* reason) {
        if (m_failed) return;
        m_failed = true;
        m_ready = false;
        log::error("AutoGD PPO: {}. See autogd-ppo-python.log", reason);
    }

    void shutdown() {
        if (m_ready && m_stdin) {
            // Keep the output pipe open until the worker has saved and exited;
            // otherwise its final acknowledgement would hit a closed handle.
            const std::uint8_t type = MsgShutdown;
            (void)writeExact(m_stdin, &type, sizeof(type));
        }
        if (m_process) {
            const auto wait = WaitForSingleObject(m_process, 5000);
            if (wait == WAIT_TIMEOUT) {
                TerminateProcess(m_process, 0);
                WaitForSingleObject(m_process, 1000);
            }
        }
        closeHandle(m_stdin);
        closeHandle(m_stdout);
        closeHandle(m_process);
    }
#else
    void shutdown() {}
#endif
};

} // namespace autogd


namespace autogd {

struct TimingEntry {
    std::uint64_t signature = 0;
    std::uint32_t failures = 0;
    bool solved = false;
    float solvedDistance = -1.0f;
    std::uint8_t solvedHoldFrames = 1;
};

struct ActionSuggestion {
    float distance = 68.0f;
    int holdFrames = 1;
    bool useNeuralNudge = true;
    bool exploring = false;
};

// A per-obstacle timing search. When the same pattern kills the player,
// the next run deliberately tries a different jump distance. The calibration
// file is independent from the neural model archive and is saved immediately.
class TimingOptimizer {
public:
    bool load() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-timing-v2.bin"
        );
        if (!result) return false;

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint64_t count = 0;

        if (!readPod(bytes, cursor, magic) ||
            !readPod(bytes, cursor, version) ||
            !readPod(bytes, cursor, count) ||
            magic != FileMagic || version != FileVersion) {
            return false;
        }

        constexpr std::size_t EntryBytes =
            sizeof(std::uint64_t) + sizeof(std::uint32_t) +
            sizeof(std::uint8_t) + sizeof(float) + sizeof(std::uint8_t);
        if (count > (bytes.size() - cursor) / EntryBytes ||
            cursor + static_cast<std::size_t>(count) * EntryBytes != bytes.size()) {
            return false;
        }

        std::vector<TimingEntry> loaded;
        loaded.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i = 0; i < count; ++i) {
            TimingEntry entry;
            std::uint8_t solved = 0;
            if (!readPod(bytes, cursor, entry.signature) ||
                !readPod(bytes, cursor, entry.failures) ||
                !readPod(bytes, cursor, solved) ||
                !readPod(bytes, cursor, entry.solvedDistance) ||
                !readPod(bytes, cursor, entry.solvedHoldFrames)) {
                return false;
            }
            if (solved > 1 || !std::isfinite(entry.solvedDistance) ||
                entry.solvedHoldFrames == 0 || entry.solvedHoldFrames > 30) return false;
            entry.solved = solved != 0;
            loaded.push_back(entry);
        }

        m_entries = std::move(loaded);
        return true;
    }

    ActionSuggestion suggestedAction(
        std::uint64_t signature,
        float fallback,
        bool robotMode = false
    ) const {
        const auto* entry = find(signature);
        if (!entry) return {fallback, 1, true, false};
        if (entry->solved) {
            // A proven schedule is replayed exactly. The neural net must not
            // perturb a known-good timing on the next attempt.
            return {
                entry->solvedDistance,
                static_cast<int>(entry->solvedHoldFrames),
                false,
                false
            };
        }

        // Once a section has killed the player, deterministic schedule search
        // has priority over the neural score so the next attempt cannot be
        // nudged back toward the same failed action.
        if (robotMode) {
            static constexpr std::array<ActionSuggestion, 24> RobotTrials = {{
                {68.0f, 1}, {84.0f, 1}, {52.0f, 1}, {100.0f, 1},
                {36.0f, 1}, {116.0f, 1}, {132.0f, 1}, {148.0f, 1},
                {68.0f, 2}, {84.0f, 2}, {52.0f, 2}, {100.0f, 2},
                {36.0f, 2}, {116.0f, 2}, {132.0f, 2}, {148.0f, 2},
                {68.0f, 3}, {84.0f, 3}, {52.0f, 3}, {100.0f, 3},
                {36.0f, 3}, {116.0f, 3}, {132.0f, 3}, {148.0f, 3}
            }};
            if (entry->failures < RobotTrials.size()) {
                auto trial = RobotTrials[entry->failures];
                trial.useNeuralNudge = false;
                trial.exploring = true;
                return trial;
            }
            const auto extra = entry->failures - static_cast<std::uint32_t>(RobotTrials.size());
            return {
                40.0f + static_cast<float>(extra % 16) * 16.0f,
                1 + static_cast<int>((extra / 16) % 8),
                false,
                true
            };
        }

        static constexpr std::array<float, 16> CubeTrials = {
            68.0f, 84.0f, 52.0f, 100.0f,
            36.0f, 116.0f, 24.0f, 132.0f,
            148.0f, 164.0f, 180.0f, 196.0f,
            212.0f, 228.0f, 244.0f, 260.0f
        };
        if (entry->failures < CubeTrials.size()) {
            return {CubeTrials[entry->failures], 1, false, true};
        }
        const auto extra = entry->failures - static_cast<std::uint32_t>(CubeTrials.size());
        return {
            24.0f + static_cast<float>(extra % 24) * 8.0f,
            1,
            false,
            true
        };
    }

    float suggestedDistance(std::uint64_t signature, float fallback) const {
        return suggestedAction(signature, fallback).distance;
    }

    int suggestedHoldFrames(std::uint64_t signature, float fallback) const {
        return suggestedAction(signature, fallback).holdFrames;
    }

    void record(
        std::uint64_t signature,
        bool survived,
        float actualJumpDistance,
        int actualHoldFrames
    ) {
        auto* entry = find(signature);
        if (!entry) {
            m_entries.push_back(TimingEntry{signature});
            entry = &m_entries.back();
        }

        if (survived) {
            entry->solved = true;
            // -1 means the obstacle was passed without jumping.
            entry->solvedDistance = actualJumpDistance;
            entry->solvedHoldFrames = static_cast<std::uint8_t>(
                std::clamp(actualHoldFrames, 1, 30)
            );
        } else {
            // A previously learned timing can fail in another section with
            // different context. Re-open the search instead of treating a
            // past success as permanently correct.
            entry->solved = false;
            entry->solvedDistance = -1.0f;
            if (entry->failures < std::numeric_limits<std::uint32_t>::max()) {
                ++entry->failures;
            }
        }

        // The caller can continue operating if storage is unavailable;
        // the next level update or quit will retry the persistent save.
        (void)save();
    }

    bool save() const {
        geode::ByteVector bytes;
        constexpr std::size_t EntryBytes =
            sizeof(std::uint64_t) + sizeof(std::uint32_t) +
            sizeof(std::uint8_t) + sizeof(float) + sizeof(std::uint8_t);
        bytes.reserve(16 + m_entries.size() * EntryBytes);

        appendPod(bytes, FileMagic);
        appendPod(bytes, FileVersion);
        appendPod(bytes, static_cast<std::uint64_t>(m_entries.size()));

        for (const auto& entry : m_entries) {
            appendPod(bytes, entry.signature);
            appendPod(bytes, entry.failures);
            appendPod(bytes, static_cast<std::uint8_t>(entry.solved ? 1 : 0));
            appendPod(bytes, entry.solvedDistance);
            appendPod(bytes, entry.solvedHoldFrames);
        }

        auto result = geode::utils::file::writeBinarySafe(
            geode::Mod::get()->getPersistentDir() / "autogd-timing-v2.bin",
            bytes
        );
        return result.isOk();
    }

    std::size_t patternCount() const { return m_entries.size(); }

private:
    static constexpr std::uint32_t FileMagic = 0x32544741; // AGT2
    static constexpr std::uint32_t FileVersion = 2;

    std::vector<TimingEntry> m_entries;

    const TimingEntry* find(std::uint64_t signature) const {
        auto it = std::find_if(
            m_entries.begin(),
            m_entries.end(),
            [signature](const TimingEntry& entry) {
                return entry.signature == signature;
            }
        );
        return it == m_entries.end() ? nullptr : &*it;
    }

    TimingEntry* find(std::uint64_t signature) {
        auto it = std::find_if(
            m_entries.begin(),
            m_entries.end(),
            [signature](const TimingEntry& entry) {
                return entry.signature == signature;
            }
        );
        return it == m_entries.end() ? nullptr : &*it;
    }

    template <class T>
    static void appendPod(geode::ByteVector& bytes, const T& value) {
        const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
        bytes.insert(bytes.end(), begin, begin + sizeof(T));
    }

    template <class T>
    static bool readPod(
        const geode::ByteVector& bytes,
        std::size_t& cursor,
        T& value
    ) {
        if (cursor > bytes.size() || sizeof(T) > bytes.size() - cursor) {
            return false;
        }
        std::memcpy(&value, bytes.data() + cursor, sizeof(T));
        cursor += sizeof(T);
        return true;
    }
};

} // namespace autogd
