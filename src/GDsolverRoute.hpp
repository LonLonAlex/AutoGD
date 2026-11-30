#pragma once

// AutoGD's native adapter for the GDsolver reachability-DP core.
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
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace autogd {

struct DPInputEdge {
    long long tick = 0;
    bool down = false;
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
        std::string triggerCsv,
        std::string objectGroups,
        std::string planPath,
        std::string triggersPath,
        std::string groupsPath,
        std::string startArg
    ) {
        std::lock_guard<std::mutex> guard(m_mutex);
        if (m_status.load(std::memory_order_acquire) != Status::Idle) return false;
        if (m_worker.joinable()) m_worker.join();

        m_status.store(Status::Searching, std::memory_order_release);
        m_error.clear();
        m_edges.clear();

        // Clear cancellation on the caller thread before the worker exists.
        // Clearing it inside the worker races with an immediate cancelAndReset().
        dpcore::cancel(false);
        m_worker = std::thread([this, csv = std::move(csv),
                                triggerCsv = std::move(triggerCsv),
                                objectGroups = std::move(objectGroups),
                                planPath = std::move(planPath),
                                triggersPath = std::move(triggersPath),
                                groupsPath = std::move(groupsPath),
                                startArg = std::move(startArg)]() mutable {
            try {
                // Cancellation is owned by start()/cancelAndReset(); do not
                // clear it here, or an immediate disable could be lost.
                std::remove(planPath.c_str());
                {
                    std::ofstream triggerFile(triggersPath, std::ios::out | std::ios::trunc);
                    std::ofstream groupsFile(groupsPath, std::ios::out | std::ios::trunc);
                    if (!triggerFile || !groupsFile)
                        throw std::runtime_error("Could not create GDsolver trigger/group metadata files");
                    triggerFile << triggerCsv;
                    groupsFile << objectGroups;
                    triggerFile.close();
                    groupsFile.close();
                    if (!triggerFile || !groupsFile)
                        throw std::runtime_error("Could not write GDsolver trigger/group metadata files");
                }
                // Keep the search to one worker and below normal Windows
                // scheduling priority: it must not starve Geometry Dash's
                // render/audio threads while the route is being found.
                const std::vector<std::string> args{
                    "--out", planPath,
                    "--triggers", triggersPath,
                    "--objgroups", groupsPath,
                    "--start", startArg,
                    // Match the current original GDsolver mod's measured base profile:
                    // 8 workers, a bounded 2,000-state frontier, and its 125-state
                    // cap ladder. The ladder widens only when the narrow pass needs it.
                    "--cap", "2000",
                    "--shipyq", "0.25",
                    "--shipvq", "1",
                    "--threads", "8",
                    "--capladder", "125",
                    "--groupfire",
                    // The current core requires explicit shadow stepping.
                    "--shadowstep=all"
                };
                const int rc = dpcore::solveInProcess(csv, args);
                const auto outcome = dpcore::outcome();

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
                        if (endTick != line.c_str() + comma || endMask == line.c_str() + comma + 1)
                            continue;
                        const int currentMask = static_cast<int>(mask) & 1;
                        if (currentMask != previousMask) {
                            edges.push_back({tick, currentMask != 0});
                            previousMask = currentMask;
                        }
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
                } else if (!outcome.unsupported.empty()) {
                    m_error = "Unsupported level: " + outcome.unsupported;
                } else {
                    m_error = "DP did not find a complete route (verdict " +
                        std::to_string(outcome.verdict) + ", code " +
                        std::to_string(rc) + ")";
                }
            } catch (const std::exception& e) {
                m_error = e.what();
            } catch (...) {
                m_error = "Unknown GDsolver error";
            }
            m_status.store(Status::Failed, std::memory_order_release);
        });
#ifdef _WIN32
        if (m_worker.joinable()) {
            SetThreadPriority(m_worker.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
        }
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

    // The core publishes this snapshot specifically for polling from another thread.
    dpcore::SolveProgress progress() const {
        return dpcore::progress();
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
};

} // namespace autogd
