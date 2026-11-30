#pragma once

// AutoGD's native adapter for the pinned, unmodified GDsolver reachability-DP core.
// The solver runs on a worker thread; Geometry Dash is never blocked by the search.
#include <dpcore.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace autogd {

struct DPInputEdge {
    long long tick = 0;
    bool down = false;
    bool player2 = false;
    // Geometry Dash platformer buttons: 1 = jump, 2 = left, 3 = right.
    // Classic GDsolver routes leave this at the default jump button (1).
    int button = 1;
};

// The native core's Trigger Shadow reads a family of sidecar files from one
// data directory. Keep them together so an in-process solve receives the same
// inputs as the official GDsolver mod's menu-Solve path.
struct GDsolverFiles {
    std::string dataDir;
    long long horizon = 0;
    bool useCapLadder = true;
    std::string triggers;
    std::string objectGroups;
    std::string triggerExtensions;
    std::string multi;
    std::string stopDump;
    std::string areaEffects;
    std::string areaTargets;
    std::string items;
    std::string levelSettings;
    std::string levelFlags;
    std::string levelString;
    std::string objRects;
    std::string areaEdit;
    std::string areas;
    std::string forceBlocks;
    std::string rotGameplay;
};

class GDsolverRoute {
public:
    enum class Status : int { Idle = 0, Searching = 1, Ready = 2, Failed = 3 };

    GDsolverRoute() = default;
    GDsolverRoute(const GDsolverRoute&) = delete;
    GDsolverRoute& operator=(const GDsolverRoute&) = delete;

    ~GDsolverRoute() {
        if (m_worker.joinable()) {
            dpcore::cancel(true);
            m_worker.join();
        }
    }

    bool start(
        std::string csv,
        GDsolverFiles files,
        std::string planPath,
        std::string startArg
    ) {
        std::lock_guard<std::mutex> guard(m_mutex);
        if (m_status.load(std::memory_order_acquire) != Status::Idle) return false;
        if (m_worker.joinable()) m_worker.join();

        m_status.store(Status::Searching, std::memory_order_release);
        m_error.clear();
        m_edges.clear();
        m_startedAt = std::chrono::steady_clock::now();
        m_lastProgressAt = m_startedAt;
        m_lastProgressTick = -1;
        m_progressSeen = false;
        m_progressWasRunning = false;
        m_watchdogReason.clear();
        m_watchdogTriggered.store(false, std::memory_order_release);
        if (files.horizon <= 0) files.horizon = 3000;

        // Clear cancellation on the caller thread before the worker exists.
        // Clearing it inside the worker races with an immediate cancelAndReset().
        dpcore::cancel(false);
        m_worker = std::thread([this, csv = std::move(csv), files = std::move(files),
                                planPath = std::move(planPath),
                                startArg = std::move(startArg)]() mutable {
            try {
                std::filesystem::create_directories(files.dataDir);
                std::remove(planPath.c_str());

                const auto filePath = [&](const char* name) {
                    return (std::filesystem::path(files.dataDir) / name).string();
                };
                const auto writeFile = [&](const char* name, const std::string& content) {
                    const auto path = filePath(name);
                    std::ofstream out(path, std::ios::out | std::ios::trunc | std::ios::binary);
                    if (!out) throw std::runtime_error(std::string("Could not create GDsolver file: ") + name);
                    out.write(content.data(), static_cast<std::streamsize>(content.size()));
                    out.close();
                    if (!out) throw std::runtime_error(std::string("Could not write GDsolver file: ") + name);
                    return path;
                };

                const auto objRectsPath = writeFile("objrects.txt", files.objRects);
                const auto triggersPath = writeFile("triggers.txt", files.triggers);
                const auto groupsPath = writeFile("objgroups.txt", files.objectGroups);
                const auto trigExtPath = writeFile("trigext.txt", files.triggerExtensions);
                const auto areaEditPath = writeFile("areaedit.txt", files.areaEdit);
                const auto areasPath = writeFile("areas.txt", files.areas);
                const auto forceBlocksPath = writeFile("forceblocks.txt", files.forceBlocks);
                const auto rotGameplayPath = writeFile("rotgameplay.txt", files.rotGameplay);
                const auto multiPath = writeFile("multi.txt", files.multi);
                const auto stopPath = writeFile("stopdump.txt", files.stopDump);
                const auto areaEffectPath = writeFile("areaeffect.txt", files.areaEffects);
                const auto areaTargetsPath = writeFile("areatargets.txt", files.areaTargets);
                const auto itemsPath = writeFile("items.txt", files.items);
                const auto settingsPath = writeFile("levelsettings.txt", files.levelSettings);
                const auto levelFlagsPath = writeFile("levelflags.txt", files.levelFlags);
                const auto levelStringPath = writeFile("levelstr.lvl", files.levelString);

                // Keep the search below normal Windows scheduling priority so
                // it does not starve Geometry Dash's render/audio threads.
                std::vector<std::string> args{
                    "--out", planPath,
                    "--triggers", triggersPath,
                    "--objgroups", groupsPath,
                    "--levelsettings", settingsPath,
                    "--areas", areasPath,
                    "--forceids", forceBlocksPath,
                    "--rotgameplay", rotGameplayPath,
                    "--levelflags", levelFlagsPath,
                    "--start", startArg,
                    // Original GDsolver's safe full-level bound.
                    "--horizon", std::to_string(files.horizon),

                    // Same worker and frontier limits as the original mod.
                    // The cap ladder is added only for shorter levels below.
                    "--cap", "2000",
                    "--shipyq", "0.25",
                    "--shipvq", "1",
                    "--threads", "8",
                    "--groupfire",
                    "--areaadd",
                    "--shadowstep=all",

                    // Mirror the original mod's menu-Solve Trigger Shadow setup.
                    // This is essential: it supplies live trigger state, event
                    // transitions, world geometry and camera/scale information.
                    "--trigshadowlive", files.dataDir + "," + files.dataDir,
                    "--trigshadowevents",
                    "--trigshadowopts",
                    "all,cammodel=" + levelStringPath + ",scale=" + levelStringPath +
                        ",camlock,screen,settings",
                    "--trigshadowworld",
                    "--trigsupply-all",
                    "--trigsupplytake",
                    "--trigsupplycam",
                    "--trigsupplyarea",
                    "--camyband",

                    // The pinned core requires explicit shadow stepping.
                    "--shadowstep=all"
                };
                if (files.useCapLadder) {
                    args.push_back("--capladder");
                    args.push_back("125");
                }

                (void)objRectsPath;
                (void)trigExtPath;
                (void)areaEditPath;
                (void)areasPath;
                (void)forceBlocksPath;
                (void)rotGameplayPath;
                (void)multiPath;
                (void)stopPath;
                (void)areaEffectPath;
                (void)areaTargetsPath;

                const int rc = dpcore::solveInProcess(csv, args);
                const auto outcome = dpcore::outcome();

                if (m_watchdogTriggered.load(std::memory_order_acquire)) {
                    m_error = m_watchdogReason;
                    m_status.store(Status::Failed, std::memory_order_release);
                    return;
                }

                std::vector<DPInputEdge> edges;
                if (rc == 0 && outcome.verdict == dpcore::OutcomeSolved &&
                    !outcome.horizonCut) {
                    std::ifstream input(planPath);
                    const bool planOpened = input.is_open();
                    std::string line;
                    int previousMask = 0;
                    while (std::getline(input, line)) {
                        if (line.rfind("input=", 0) != 0) continue;
                        const auto comma = line.find(',', 6);
                        if (comma == std::string::npos) continue;
                        char* endTick = nullptr;
                        char* endMask = nullptr;
                        const auto tick = std::strtoll(line.c_str() + 6, &endTick, 10);
                        const auto mask = std::strtol(line.c_str() + comma + 1, &endMask, 10);
                        if (endTick != line.c_str() + comma ||
                            endMask == line.c_str() + comma + 1)
                            continue;

                        // GDsolver's input mask is bit 0 = player 1, bit 1 = player 2.
                        // Preserve both rising and falling edges; dropping bit 1 makes
                        // two-player routes (notably Hexagon Force) impossible to replay.
                        const int currentMask = static_cast<int>(mask) & 3;
                        if ((currentMask ^ previousMask) & 1)
                            edges.push_back({tick, (currentMask & 1) != 0, false});
                        if ((currentMask ^ previousMask) & 2)
                            edges.push_back({tick, (currentMask & 2) != 0, true});
                        previousMask = currentMask;
                    }
                    if (planOpened && !input.bad()) {
                        {
                            std::lock_guard<std::mutex> resultGuard(m_mutex);
                            m_edges = std::move(edges);
                        }
                        m_status.store(Status::Ready, std::memory_order_release);
                        return;
                    }
                    m_error = "DP returned a solved result but did not write a readable input plan";
                } else if (outcome.verdict == dpcore::OutcomeCancelled) {
                    m_error = "GDsolver search was cancelled before it produced a route";
                } else if (!outcome.unsupported.empty()) {
                    m_error = "Unsupported level: " + outcome.unsupported;
                } else {
                    std::ostringstream error;
                    error << "DP did not find a complete route (verdict " << outcome.verdict
                          << ", code " << rc << ", deepest tick " << outcome.deepT
                          << ", deepest x " << outcome.deepX
                          << ", cap hits " << outcome.capHits;
                    if (outcome.resimDead >= 0)
                        error << ", resim death tick " << outcome.resimDead
                              << " (" << (outcome.resimWhy ? outcome.resimWhy : "unknown") << ")";
                    error << ')';
                    m_error = error.str();
                }
            } catch (const std::exception& e) {
                m_error = m_watchdogTriggered.load(std::memory_order_acquire)
                    ? m_watchdogReason : e.what();
            } catch (...) {
                m_error = m_watchdogTriggered.load(std::memory_order_acquire)
                    ? m_watchdogReason : "Unknown GDsolver error";
            }
            m_status.store(Status::Failed, std::memory_order_release);
        });
#ifdef _WIN32
        if (m_worker.joinable())
            SetThreadPriority(m_worker.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        return true;
    }

    // Stop a search and release its worker before the level goes away or the
    // route mode is disabled. Join outside the mutex: the worker may need that
    // mutex to publish its final plan/status.
    void cancelAndReset() {
        dpcore::cancel(true);
        if (m_worker.joinable()) m_worker.join();
        dpcore::cancel(false);

        std::lock_guard<std::mutex> guard(m_mutex);
        m_edges.clear();
        m_error.clear();
        m_watchdogReason.clear();
        m_watchdogTriggered.store(false, std::memory_order_release);
        m_progressSeen = false;
        m_progressWasRunning = false;
        m_status.store(Status::Idle, std::memory_order_release);
    }

    Status status() const {
        return m_status.load(std::memory_order_acquire);
    }

    const std::vector<DPInputEdge>& edges() const {
        return m_edges;
    }

    const std::string& error() const {
        return m_error;
    }

    dpcore::SolveProgress progress() const {
        return dpcore::progress();
    }

    // The core publishes its tick every search layer. Cancel only after a long
    // period without a tick, so slow but active searches are allowed to continue.
    bool checkWatchdog(std::chrono::seconds noProgressTimeout,
                       std::chrono::seconds startupTimeout) {
        if (status() != Status::Searching ||
            m_watchdogTriggered.load(std::memory_order_acquire))
            return false;

        const auto now = std::chrono::steady_clock::now();
        const auto p = progress();
        if (p.running) {
            if (!m_progressSeen || !m_progressWasRunning ||
                p.tick != m_lastProgressTick) {
                m_progressSeen = true;
                m_lastProgressTick = p.tick;
                m_lastProgressAt = now;
            }
            m_progressWasRunning = true;
        } else {
            m_progressWasRunning = false;
        }

        std::string reason;
        if (!m_progressSeen && now - m_startedAt >= startupTimeout) {
            reason = "GDsolver did not enter its search phase within " +
                std::to_string(startupTimeout.count()) + " seconds";
        } else if (m_progressSeen && now - m_lastProgressAt >= noProgressTimeout) {
            reason = "GDsolver made no tick progress for " +
                std::to_string(noProgressTimeout.count()) + " seconds (tick " +
                std::to_string(p.tick) + ", active states " +
                std::to_string(p.alive) + ")";
        }

        if (reason.empty()) return false;
        m_watchdogReason = std::move(reason);
        m_watchdogTriggered.store(true, std::memory_order_release);
        dpcore::cancel(true);
        return true;
    }

    bool watchdogTriggered() const {
        return m_watchdogTriggered.load(std::memory_order_acquire);
    }

    void joinIfFinished() {
        if (status() != Status::Searching && m_worker.joinable()) {
            std::lock_guard<std::mutex> guard(m_mutex);
            if (m_worker.joinable()) m_worker.join();
        }
    }

private:
    mutable std::mutex m_mutex;
    std::thread m_worker;
    std::atomic<Status> m_status{Status::Idle};
    std::vector<DPInputEdge> m_edges;
    std::string m_error;
    std::chrono::steady_clock::time_point m_startedAt{};
    std::chrono::steady_clock::time_point m_lastProgressAt{};
    long long m_lastProgressTick = -1;
    bool m_progressSeen = false;
    bool m_progressWasRunning = false;
    std::string m_watchdogReason;
    std::atomic<bool> m_watchdogTriggered{false};
};

} // namespace autogd
