#pragma once

#include <Geode/loader/Mod.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace autogd {

inline constexpr std::size_t ObservationObjectCount = 24;
inline constexpr std::size_t FeaturesPerObject = 12;
inline constexpr std::size_t GlobalFeatureCount = 16;
inline constexpr std::size_t ActionHistoryCount = 8;
inline constexpr std::size_t FeaturesPerAction = 4;
inline constexpr std::size_t ActionHistoryFeatureCount = ActionHistoryCount * FeaturesPerAction;

using State = std::array<float,
    GlobalFeatureCount + ActionHistoryFeatureCount +
    ObservationObjectCount * FeaturesPerObject>;

struct ActionMemory {
    float distance = 0.0f;
    float holdFrames = 0.0f;
    float pressed = 0.0f;
    float outcome = 0.0f;
};

struct Experience {
    State state{};
    float target = 0.0f;
};

class NeuralPolicy {
public:
    static constexpr std::size_t InputCount =
        GlobalFeatureCount + ActionHistoryFeatureCount +
        ObservationObjectCount * FeaturesPerObject;
    static constexpr std::size_t HiddenCount = 48;

    NeuralPolicy() {
        // Small deterministic weights keep the initial policy cautious.
        std::uint64_t seed = 0x9E3779B97F4A7C15ull;
        for (auto& row : m_w1) {
            for (auto& weight : row) {
                weight = randomSigned(seed) * 0.025f;
            }
        }
        for (auto& weight : m_w2) {
            weight = randomSigned(seed) * 0.025f;
        }
        m_b2 = -0.35f;
    }

    bool load() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-brain-v5.bin"
        );
        if (!result) {
            return loadLegacyV4();
        }

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint32_t inputCount = 0;
        std::uint32_t hiddenCount = 0;
        std::uint64_t successes = 0;
        std::uint64_t failures = 0;
        std::uint64_t experienceCount = 0;
        std::uint32_t historyCount = 0;
        std::uint32_t historyHead = 0;

        if (!readPod(bytes, cursor, magic) ||
            !readPod(bytes, cursor, version) ||
            !readPod(bytes, cursor, inputCount) ||
            !readPod(bytes, cursor, hiddenCount) ||
            !readPod(bytes, cursor, successes) ||
            !readPod(bytes, cursor, failures) ||
            !readPod(bytes, cursor, experienceCount) ||
            !readPod(bytes, cursor, historyCount) ||
            !readPod(bytes, cursor, historyHead)) {
            return false;
        }

        if (magic != FileMagic || version != FileVersion ||
            inputCount != InputCount || hiddenCount != HiddenCount ||
            historyCount > ActionHistoryCount || historyHead >= ActionHistoryCount) {
            return false;
        }

        constexpr std::size_t WeightCount =
            HiddenCount * InputCount + HiddenCount + HiddenCount + 1;
        constexpr std::size_t HistoryBytes =
            ActionHistoryCount * FeaturesPerAction * sizeof(float);
        const std::size_t bytesPerExperience = sizeof(float) * (InputCount + 1);
        if (cursor > bytes.size() ||
            experienceCount > (bytes.size() - cursor) / bytesPerExperience) {
            return false;
        }
        const std::size_t expectedBytes =
            cursor + WeightCount * sizeof(float) + HistoryBytes +
            static_cast<std::size_t>(experienceCount) * bytesPerExperience;
        if (expectedBytes != bytes.size()) {
            return false;
        }

        auto w1 = m_w1;
        auto b1 = m_b1;
        auto w2 = m_w2;
        float b2 = 0.0f;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            for (std::size_t i = 0; i < InputCount; ++i) {
                if (!readFiniteFloat(bytes, cursor, w1[h][i])) return false;
            }
        }
        for (auto& value : b1) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        for (auto& value : w2) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        if (!readFiniteFloat(bytes, cursor, b2)) return false;

        auto actionHistory = m_actionHistory;
        for (auto& action : actionHistory) {
            if (!readFiniteFloat(bytes, cursor, action.distance) ||
                !readFiniteFloat(bytes, cursor, action.holdFrames) ||
                !readFiniteFloat(bytes, cursor, action.pressed) ||
                !readFiniteFloat(bytes, cursor, action.outcome)) {
                return false;
            }
        }

        std::vector<Experience> experiences;
        experiences.reserve(static_cast<std::size_t>(experienceCount));
        for (std::uint64_t n = 0; n < experienceCount; ++n) {
            Experience item;
            for (auto& feature : item.state) {
                if (!readFiniteFloat(bytes, cursor, feature)) return false;
            }
            if (!readFiniteFloat(bytes, cursor, item.target)) return false;
            item.target = std::clamp(item.target, 0.0f, 1.0f);
            experiences.push_back(item);
        }

        m_w1 = w1;
        m_b1 = b1;
        m_w2 = w2;
        m_b2 = b2;
        m_experiences = std::move(experiences);
        m_actionHistory = actionHistory;
        m_historyCount = historyCount;
        m_historyHead = historyHead;
        m_successes = successes;
        m_failures = failures;
        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    float predict(const State& state) const {
        const auto hidden = forwardHidden(state);
        float output = m_b2;
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            output += m_w2[h] * hidden[h];
        }
        return sigmoid(output);
    }

    // Every labelled example is retained in the persistent archive.
    // The small replay batch is only a compute budget; it never discards data.
    void learn(const State& state, float target, float learningRate = 0.0045f) {
        target = std::clamp(target, 0.0f, 1.0f);
        m_experiences.push_back(Experience{state, target});

        const auto newest = m_experiences.size() - 1;
        const float lr = std::clamp(learningRate, 0.0001f, 0.02f);
        trainOne(m_experiences[newest], lr);

        const std::size_t replayCount = std::min<std::size_t>(12, m_experiences.size() - 1);
        for (std::size_t i = 0; i < replayCount; ++i) {
            const auto index = static_cast<std::size_t>(nextRandom() % m_experiences.size());
            if (index == newest) continue;
            trainOne(m_experiences[index], lr * 0.35f);
        }

        m_dirty = true;
        ++m_unsavedExamples;
    }

    std::array<float, ActionHistoryFeatureCount> historyFeatures() const {
        std::array<float, ActionHistoryFeatureCount> features{};
        const std::size_t first = m_historyCount == ActionHistoryCount
            ? m_historyHead
            : 0;
        for (std::size_t slot = 0; slot < m_historyCount; ++slot) {
            const auto& action = m_actionHistory[(first + slot) % ActionHistoryCount];
            const auto base = slot * FeaturesPerAction;
            features[base + 0] = action.distance;
            features[base + 1] = action.holdFrames;
            features[base + 2] = action.pressed;
            features[base + 3] = action.outcome;
        }
        return features;
    }

    void rememberAction(float distance, int holdFrames, bool pressed, bool survived) {
        auto& action = m_actionHistory[m_historyHead];
        action.distance = std::clamp(distance / 1800.0f, 0.0f, 1.5f);
        action.holdFrames = std::clamp(static_cast<float>(holdFrames) / 30.0f, 0.0f, 1.0f);
        action.pressed = pressed ? 1.0f : 0.0f;
        action.outcome = survived ? 1.0f : -1.0f;
        m_historyHead = (m_historyHead + 1) % ActionHistoryCount;
        m_historyCount = std::min<std::size_t>(m_historyCount + 1, ActionHistoryCount);
        m_dirty = true;
        ++m_unsavedExamples;
    }

    void recordOutcome(bool survived) {
        if (survived) ++m_successes;
        else ++m_failures;
        m_dirty = true;
    }

    bool save() {
        if (!m_dirty) return true;

        geode::ByteVector bytes;
        constexpr std::size_t FixedFloats =
            HiddenCount * InputCount + HiddenCount + HiddenCount + 1;
        constexpr std::size_t HistoryBytes =
            ActionHistoryCount * FeaturesPerAction * sizeof(float);
        constexpr std::size_t HeaderBytes = 48;
        const std::size_t bytesPerExperience = sizeof(float) * (InputCount + 1);
        if (m_experiences.size() >
            (std::numeric_limits<std::size_t>::max() - HeaderBytes -
             FixedFloats * sizeof(float) - HistoryBytes) / bytesPerExperience) {
            return false;
        }

        bytes.reserve(
            HeaderBytes + FixedFloats * sizeof(float) + HistoryBytes +
            m_experiences.size() * bytesPerExperience
        );

        appendPod(bytes, FileMagic);
        appendPod(bytes, FileVersion);
        appendPod(bytes, static_cast<std::uint32_t>(InputCount));
        appendPod(bytes, static_cast<std::uint32_t>(HiddenCount));
        appendPod(bytes, m_successes);
        appendPod(bytes, m_failures);
        appendPod(bytes, static_cast<std::uint64_t>(m_experiences.size()));
        appendPod(bytes, static_cast<std::uint32_t>(m_historyCount));
        appendPod(bytes, static_cast<std::uint32_t>(m_historyHead));

        for (const auto& row : m_w1) {
            for (float value : row) appendPod(bytes, value);
        }
        for (float value : m_b1) appendPod(bytes, value);
        for (float value : m_w2) appendPod(bytes, value);
        appendPod(bytes, m_b2);

        for (const auto& action : m_actionHistory) {
            appendPod(bytes, action.distance);
            appendPod(bytes, action.holdFrames);
            appendPod(bytes, action.pressed);
            appendPod(bytes, action.outcome);
        }

        for (const auto& item : m_experiences) {
            for (float value : item.state) appendPod(bytes, value);
            appendPod(bytes, item.target);
        }

        auto writeResult = geode::utils::file::writeBinarySafe(
            geode::Mod::get()->getPersistentDir() / "autogd-brain-v5.bin",
            bytes
        );
        if (!writeResult) {
            return false;
        }

        m_dirty = false;
        m_unsavedExamples = 0;
        return true;
    }

    std::uint64_t successCount() const { return m_successes; }
    std::uint64_t failureCount() const { return m_failures; }
    std::size_t sampleCount() const { return m_experiences.size(); }
    std::size_t unsavedCount() const { return m_unsavedExamples; }
    bool ready() const { return m_experiences.size() >= 16; }

private:
    static constexpr std::uint32_t FileMagic = 0x35444741; // AGD5
    static constexpr std::uint32_t FileVersion = 5;

    std::array<std::array<float, InputCount>, HiddenCount> m_w1{};
    std::array<float, HiddenCount> m_b1{};
    std::array<float, HiddenCount> m_w2{};
    float m_b2 = 0.0f;

    std::vector<Experience> m_experiences;
    std::array<ActionMemory, ActionHistoryCount> m_actionHistory{};
    std::size_t m_historyCount = 0;
    std::size_t m_historyHead = 0;
    std::uint64_t m_successes = 0;
    std::uint64_t m_failures = 0;
    std::uint64_t m_rng = 0xD1B54A32D192ED03ull;
    std::size_t m_unsavedExamples = 0;
    bool m_dirty = false;

    // Preserve the previous persistent brain when upgrading from v0.3.x.
    // The feature layout changed, so old object observations are remapped
    // around the newly inserted action-history feature block.
    bool loadLegacyV4() {
        auto result = geode::utils::file::readBinary(
            geode::Mod::get()->getPersistentDir() / "autogd-brain-v4.bin"
        );
        if (!result) return false;

        constexpr std::size_t LegacyGlobalCount = 16;
        constexpr std::size_t LegacyObjectCount = 16;
        constexpr std::size_t LegacyFeaturesPerObject = 12;
        constexpr std::size_t LegacyInputCount =
            LegacyGlobalCount + LegacyObjectCount * LegacyFeaturesPerObject;
        constexpr std::size_t LegacyHiddenCount = 32;

        const auto& bytes = result.unwrap();
        std::size_t cursor = 0;
        std::uint32_t magic = 0;
        std::uint32_t version = 0;
        std::uint32_t inputCount = 0;
        std::uint32_t hiddenCount = 0;
        std::uint64_t successes = 0;
        std::uint64_t failures = 0;
        std::uint64_t experienceCount = 0;

        if (!readPod(bytes, cursor, magic) ||
            !readPod(bytes, cursor, version) ||
            !readPod(bytes, cursor, inputCount) ||
            !readPod(bytes, cursor, hiddenCount) ||
            !readPod(bytes, cursor, successes) ||
            !readPod(bytes, cursor, failures) ||
            !readPod(bytes, cursor, experienceCount)) {
            return false;
        }

        if (magic != 0x34444741u || version != 4 ||
            inputCount != LegacyInputCount || hiddenCount != LegacyHiddenCount) {
            return false;
        }

        constexpr std::size_t LegacyWeightCount =
            LegacyHiddenCount * LegacyInputCount +
            LegacyHiddenCount + LegacyHiddenCount + 1;
        const std::size_t bytesPerExperience =
            sizeof(float) * (LegacyInputCount + 1);
        if (cursor > bytes.size() ||
            experienceCount > (bytes.size() - cursor) / bytesPerExperience) {
            return false;
        }
        const std::size_t expectedBytes =
            cursor + LegacyWeightCount * sizeof(float) +
            static_cast<std::size_t>(experienceCount) * bytesPerExperience;
        if (expectedBytes != bytes.size()) return false;

        std::array<std::array<float, LegacyInputCount>, LegacyHiddenCount> oldW1{};
        std::array<float, LegacyHiddenCount> oldB1{};
        std::array<float, LegacyHiddenCount> oldW2{};
        float oldB2 = 0.0f;

        for (auto& row : oldW1) {
            for (auto& value : row) {
                if (!readFiniteFloat(bytes, cursor, value)) return false;
            }
        }
        for (auto& value : oldB1) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        for (auto& value : oldW2) {
            if (!readFiniteFloat(bytes, cursor, value)) return false;
        }
        if (!readFiniteFloat(bytes, cursor, oldB2)) return false;

        auto migrated = std::vector<Experience>();
        migrated.reserve(static_cast<std::size_t>(experienceCount));
        for (std::uint64_t n = 0; n < experienceCount; ++n) {
            std::array<float, LegacyInputCount> oldState{};
            for (auto& value : oldState) {
                if (!readFiniteFloat(bytes, cursor, value)) return false;
            }

            Experience item;
            for (std::size_t i = 0; i < LegacyGlobalCount; ++i) {
                item.state[i] = oldState[i];
            }
            for (std::size_t object = 0; object < LegacyObjectCount; ++object) {
                for (std::size_t feature = 0; feature < LegacyFeaturesPerObject; ++feature) {
                    const auto oldIndex =
                        LegacyGlobalCount + object * LegacyFeaturesPerObject + feature;
                    const auto newIndex =
                        GlobalFeatureCount + ActionHistoryFeatureCount +
                        object * FeaturesPerObject + feature;
                    item.state[newIndex] = oldState[oldIndex];
                }
            }

            if (!readFiniteFloat(bytes, cursor, item.target)) return false;
            item.target = std::clamp(item.target, 0.0f, 1.0f);
            migrated.push_back(item);
        }

        // Copy the legacy neurons while leaving new observation/history
        // connections initialized by the new model constructor.
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            m_w1[h].fill(0.0f);
            m_b1[h] = 0.0f;
            m_w2[h] = 0.0f;
        }
        for (std::size_t h = 0; h < LegacyHiddenCount; ++h) {
            m_b1[h] = oldB1[h];
            m_w2[h] = oldW2[h];
            for (std::size_t oldIndex = 0; oldIndex < LegacyInputCount; ++oldIndex) {
                const auto newIndex = oldIndex < LegacyGlobalCount
                    ? oldIndex
                    : GlobalFeatureCount + ActionHistoryFeatureCount +
                        (oldIndex - LegacyGlobalCount);
                m_w1[h][newIndex] = oldW1[h][oldIndex];
            }
        }
        m_b2 = oldB2;
        m_experiences = std::move(migrated);
        m_successes = successes;
        m_failures = failures;
        m_dirty = true;
        m_unsavedExamples = 1;

        // Write the migrated model to the new, matching v5 load/save path.
        (void)save();
        return true;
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

    static bool readFiniteFloat(
        const geode::ByteVector& bytes,
        std::size_t& cursor,
        float& value
    ) {
        return readPod(bytes, cursor, value) && std::isfinite(value);
    }

    static float randomSigned(std::uint64_t& seed) {
        seed ^= seed >> 12;
        seed ^= seed << 25;
        seed ^= seed >> 27;
        const auto value = seed * 0x2545F4914F6CDD1Dull;
        const auto mantissa = static_cast<std::uint32_t>(value >> 40);
        return (static_cast<float>(mantissa) / 8388607.5f) - 1.0f;
    }

    std::uint64_t nextRandom() {
        m_rng ^= m_rng >> 12;
        m_rng ^= m_rng << 25;
        m_rng ^= m_rng >> 27;
        return m_rng * 0x2545F4914F6CDD1Dull;
    }

    static float sigmoid(float value) {
        value = std::clamp(value, -16.0f, 16.0f);
        return 1.0f / (1.0f + std::exp(-value));
    }

    std::array<float, HiddenCount> forwardHidden(const State& state) const {
        std::array<float, HiddenCount> hidden{};
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            float value = m_b1[h];
            for (std::size_t i = 0; i < InputCount; ++i) {
                value += m_w1[h][i] * state[i];
            }
            hidden[h] = std::tanh(value);
        }
        return hidden;
    }

    void trainOne(const Experience& item, float learningRate) {
        const auto hidden = forwardHidden(item.state);
        float outputRaw = m_b2;
        for (std::size_t h = 0; h < HiddenCount; ++h) {
            outputRaw += m_w2[h] * hidden[h];
        }

        const float output = sigmoid(outputRaw);
        const float outputDelta = output - item.target;
        const auto oldOutputWeights = m_w2;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            m_w2[h] -= learningRate * outputDelta * hidden[h];
        }
        m_b2 -= learningRate * outputDelta;

        for (std::size_t h = 0; h < HiddenCount; ++h) {
            const float hiddenDelta =
                outputDelta * oldOutputWeights[h] *
                (1.0f - hidden[h] * hidden[h]);
            for (std::size_t i = 0; i < InputCount; ++i) {
                m_w1[h][i] -= learningRate * hiddenDelta * item.state[i];
            }
            m_b1[h] -= learningRate * hiddenDelta;
        }
    }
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
