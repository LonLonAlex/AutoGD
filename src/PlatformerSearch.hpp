#pragma once

// Experimental 2D platformer route search for AutoGD.
// This is deliberately separate from GDsolver's classic one-button DP.
// It searches X/Y movement with jump + left/right controls and verifies the
// resulting input sequence in the real Geometry Dash game during playback.

#include "GDsolverRoute.hpp"
#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace autogd {

struct PlatformerRect {
    double left = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    double top = 0.0;
    bool passable = false;
    bool slope = false;
    bool slopeFloorTop = true;
    double slopeYLeft = 0.0;
    double slopeYRight = 0.0;
    bool ground = false;
};

struct PlatformerWorldData {
    std::vector<PlatformerRect> solids;
    std::vector<PlatformerRect> hazards;
    PlatformerRect goal;

    double startX = 0.0;
    double startY = 0.0;
    double startVX = 0.0;
    double startVY = 0.0;
    double halfWidth = 10.0;
    double halfHeight = 10.0;
    bool grounded = false;

    // These are conservative starting estimates for the first experimental
    // platformer model. Playback is always verified by the game itself.
    double maxRunSpeed = 4.8;
    double groundAcceleration = 0.72;
    double airAcceleration = 0.34;
    double groundFriction = 0.76;
    double airFriction = 0.97;
    double gravity = 0.52;
    double jumpVelocity = 9.6;
    double maxFallSpeed = 15.0;
    double minY = -240.0;
    double maxY = 2400.0;
    int maxTicks = 5000;
    std::size_t maxExpanded = 350000;
};

struct PlatformerSearchProgress {
    double x = 0.0;
    long long tick = 0;
    long long from = 0;
    long long horizon = 0;
    std::size_t alive = 0;
    bool running = false;
};

class PlatformerRoute {
public:
    using Status = GDsolverRoute::Status;

    PlatformerRoute() = default;
    PlatformerRoute(const PlatformerRoute&) = delete;
    PlatformerRoute& operator=(const PlatformerRoute&) = delete;

    ~PlatformerRoute() {
        this->cancelAndReset();
    }

    bool start(PlatformerWorldData world) {
        std::lock_guard<std::mutex> guard(m_mutex);
        if (m_status.load(std::memory_order_acquire) != Status::Idle)
            return false;
        if (m_worker.joinable())
            m_worker.join();

        if (world.goal.right <= world.goal.left || world.goal.top <= world.goal.bottom)
            return false;
        if (world.maxTicks < 1)
            world.maxTicks = 1;
        if (world.maxExpanded < 1000)
            world.maxExpanded = 1000;

        m_edges.clear();
        m_error.clear();
        m_watchdogReason.clear();
        m_watchdogTriggered.store(false, std::memory_order_release);
        m_cancel.store(false, std::memory_order_release);
        m_startedAt = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> progressGuard(m_progressMutex);
            m_lastProgressAt = m_startedAt;
            m_progress = {};
        }
        m_progress.horizon = world.maxTicks;
        m_progress.x = world.startX;
        m_progress.running = true;
        m_status.store(Status::Searching, std::memory_order_release);

        m_worker = std::thread([this, world = std::move(world)]() mutable {
            this->runSearch(std::move(world));
        });
#ifdef _WIN32
        if (m_worker.joinable())
            SetThreadPriority(m_worker.native_handle(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        return true;
    }

    void cancelAndReset() {
        m_cancel.store(true, std::memory_order_release);
        if (m_worker.joinable())
            m_worker.join();

        std::lock_guard<std::mutex> guard(m_mutex);
        m_edges.clear();
        m_error.clear();
        m_watchdogReason.clear();
        m_watchdogTriggered.store(false, std::memory_order_release);
        m_cancel.store(false, std::memory_order_release);
        m_progress = {};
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

    PlatformerSearchProgress progress() const {
        std::lock_guard<std::mutex> guard(m_progressMutex);
        return m_progress;
    }

    bool watchdogTriggered() const {
        return m_watchdogTriggered.load(std::memory_order_acquire);
    }

    bool checkWatchdog(std::chrono::seconds noProgressTimeout,
                       std::chrono::seconds startupTimeout) {
        if (status() != Status::Searching ||
            m_watchdogTriggered.load(std::memory_order_acquire))
            return false;

        const auto now = std::chrono::steady_clock::now();
        bool hasProgress = false;
        std::chrono::steady_clock::time_point lastProgress;
        {
            std::lock_guard<std::mutex> guard(m_progressMutex);
            hasProgress = m_progress.tick > 0 || m_progress.alive > 0;
            lastProgress = m_lastProgressAt;
        }

        std::string reason;
        if (!hasProgress && now - m_startedAt >= startupTimeout) {
            reason = "Platformer search did not expand any states within " +
                std::to_string(startupTimeout.count()) + " seconds";
        } else if (hasProgress && now - lastProgress >= noProgressTimeout) {
            reason = "Platformer search made no progress for " +
                std::to_string(noProgressTimeout.count()) + " seconds";
        }

        if (reason.empty())
            return false;

        m_watchdogReason = std::move(reason);
        m_watchdogTriggered.store(true, std::memory_order_release);
        m_cancel.store(true, std::memory_order_release);
        return true;
    }

    void joinIfFinished() {
        if (status() != Status::Searching && m_worker.joinable()) {
            std::lock_guard<std::mutex> guard(m_mutex);
            if (m_worker.joinable())
                m_worker.join();
        }
    }

private:
    struct State {
        double x = 0.0;
        double y = 0.0;
        double vx = 0.0;
        double vy = 0.0;
        int buttons = 0;      // bit 0 = jump, bit 1 = left, bit 2 = right
        bool grounded = false;
        int parent = -1;
        int tick = 0;
    };

    struct StateKey {
        int x = 0;
        int y = 0;
        int vx = 0;
        int vy = 0;
        uint8_t buttons = 0;
        uint8_t grounded = 0;

        bool operator==(const StateKey& rhs) const {
            return x == rhs.x && y == rhs.y && vx == rhs.vx &&
                vy == rhs.vy && buttons == rhs.buttons &&
                grounded == rhs.grounded;
        }
    };

    struct StateKeyHash {
        std::size_t operator()(const StateKey& key) const {
            std::size_t h = 1469598103934665603ull;
            const auto mix = [&h](uint32_t v) {
                h ^= static_cast<std::size_t>(v);
                h *= 1099511628211ull;
            };
            mix(static_cast<uint32_t>(key.x));
            mix(static_cast<uint32_t>(key.y));
            mix(static_cast<uint32_t>(key.vx));
            mix(static_cast<uint32_t>(key.vy));
            mix(key.buttons);
            mix(key.grounded);
            return h;
        }
    };

    struct OpenEntry {
        double score = 0.0;
        int node = -1;
    };

    struct OpenCompare {
        bool operator()(const OpenEntry& a, const OpenEntry& b) const {
            return a.score > b.score;
        }
    };

    struct CellGrid {
        static constexpr double kCell = 120.0;
        std::unordered_map<int64_t, std::vector<int>> cells;
        std::vector<int> oversized;

        static int64_t key(int x, int y) {
            return (static_cast<int64_t>(static_cast<uint32_t>(x)) << 32) |
                static_cast<uint32_t>(y);
        }

        void build(const std::vector<PlatformerRect>& rects) {
            cells.clear();
            oversized.clear();
            for (std::size_t i = 0; i < rects.size(); ++i) {
                const auto& r = rects[i];
                const int x0 = static_cast<int>(std::floor(r.left / kCell));
                const int x1 = static_cast<int>(std::floor(r.right / kCell));
                const int y0 = static_cast<int>(std::floor(r.bottom / kCell));
                const int y1 = static_cast<int>(std::floor(r.top / kCell));
                const long long count =
                    static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1);
                if (count > 64) {
                    oversized.push_back(static_cast<int>(i));
                    continue;
                }
                for (int x = x0; x <= x1; ++x)
                    for (int y = y0; y <= y1; ++y)
                        cells[key(x, y)].push_back(static_cast<int>(i));
            }
        }

        void collect(const std::vector<PlatformerRect>& rects,
                     double left, double right, double bottom, double top,
                     std::vector<int>& out) const {
            out.clear();
            const int x0 = static_cast<int>(std::floor(left / kCell));
            const int x1 = static_cast<int>(std::floor(right / kCell));
            const int y0 = static_cast<int>(std::floor(bottom / kCell));
            const int y1 = static_cast<int>(std::floor(top / kCell));
            for (int idx : oversized)
                out.push_back(idx);
            for (int x = x0; x <= x1; ++x) {
                for (int y = y0; y <= y1; ++y) {
                    auto it = cells.find(key(x, y));
                    if (it == cells.end())
                        continue;
                    out.insert(out.end(), it->second.begin(), it->second.end());
                }
            }
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
        }
    };

    static StateKey makeKey(const State& s) {
        return {
            static_cast<int>(std::llround(s.x / 3.0)),
            static_cast<int>(std::llround(s.y / 3.0)),
            static_cast<int>(std::llround(s.vx / 0.65)),
            static_cast<int>(std::llround(s.vy / 0.65)),
            static_cast<uint8_t>(s.buttons & 7),
            static_cast<uint8_t>(s.grounded ? 1 : 0)
        };
    }

    static bool overlaps(double x, double y, double halfW, double halfH,
                         const PlatformerRect& r) {
        return x + halfW > r.left && x - halfW < r.right &&
            y + halfH > r.bottom && y - halfH < r.top;
    }

    static bool overlapsGoal(const State& s, const PlatformerWorldData& world) {
        return overlaps(s.x, s.y, world.halfWidth, world.halfHeight, world.goal);
    }

    static double slopeHeightAt(const PlatformerRect& r, double x) {
        const double width = r.right - r.left;
        if (width <= 0.001) return r.slopeYLeft;
        const double t = std::clamp((x - r.left) / width, 0.0, 1.0);
        return r.slopeYLeft + (r.slopeYRight - r.slopeYLeft) * t;
    }

    enum class StepFailure : uint8_t {
        None,
        Collision,
        Hazard,
        Bounds
    };

    static bool intersectsHazard(const State& s,
                                 const PlatformerWorldData& world,
                                 const CellGrid& grid,
                                 std::vector<int>& candidates) {
        grid.collect(world.hazards, s.x - world.halfWidth, s.x + world.halfWidth,
                     s.y - world.halfHeight, s.y + world.halfHeight, candidates);
        for (int index : candidates) {
            if (index >= 0 && static_cast<std::size_t>(index) < world.hazards.size() &&
                overlaps(s.x, s.y, world.halfWidth, world.halfHeight,
                         world.hazards[static_cast<std::size_t>(index)]))
                return true;
        }
        return false;
    }

    static StepFailure step(State& s, int nextButtons,
                            const PlatformerWorldData& world,
                            const CellGrid& solidGrid,
                            const CellGrid& hazardGrid,
                            std::vector<int>& candidates) {
        const int direction = (nextButtons & 2) ? -1 : ((nextButtons & 4) ? 1 : 0);
        const bool jumpPressed = (nextButtons & 1) && !(s.buttons & 1);
        const bool wasGrounded = s.grounded;
        const bool continueGroundSlope = wasGrounded && !jumpPressed;

        if (direction != 0) {
            const double accel = s.grounded
                ? world.groundAcceleration : world.airAcceleration;
            s.vx += static_cast<double>(direction) * accel;
            if (s.vx > world.maxRunSpeed) s.vx = world.maxRunSpeed;
            if (s.vx < -world.maxRunSpeed) s.vx = -world.maxRunSpeed;
        } else {
            s.vx *= s.grounded ? world.groundFriction : world.airFriction;
            if (std::fabs(s.vx) < 0.035) s.vx = 0.0;
        }

        if (jumpPressed && s.grounded) {
            s.vy = world.jumpVelocity;
            s.grounded = false;
        }

        // Holding jump slightly extends the rising portion, while the
        // released jump uses the full gravity. This is intentionally a
        // conservative approximation until live replay calibration.
        double gravity = world.gravity;
        if ((nextButtons & 1) && s.vy > 0.0)
            gravity *= 0.68;
        s.vy -= gravity;
        if (s.vy < -world.maxFallSpeed)
            s.vy = -world.maxFallSpeed;

        const double oldX = s.x;
        const double oldY = s.y;
        double nextX = oldX + s.vx;
        double nextY = oldY;

        // Horizontal collision first. Passable blocks can be crossed from
        // the side; the vertical phase still permits landing on their top.
        solidGrid.collect(world.solids,
            std::min(oldX, nextX) - world.halfWidth,
            std::max(oldX, nextX) + world.halfWidth,
            oldY - world.halfHeight,
            oldY + world.halfHeight,
            candidates);
        for (int index : candidates) {
            if (index < 0 || static_cast<std::size_t>(index) >= world.solids.size())
                continue;
            const auto& r = world.solids[static_cast<std::size_t>(index)];
            if (r.slope || r.passable ||
                !overlaps(nextX, oldY, world.halfWidth, world.halfHeight, r))
                continue;
            if (s.vx > 0.0)
                nextX = std::min(nextX, r.left - world.halfWidth);
            else if (s.vx < 0.0)
                nextX = std::max(nextX, r.right + world.halfWidth);
            s.vx = 0.0;
        }
        s.x = nextX;

        nextY = oldY + s.vy;
        s.grounded = false;
        solidGrid.collect(world.solids,
            s.x - world.halfWidth, s.x + world.halfWidth,
            std::min(oldY, nextY) - world.halfHeight,
            std::max(oldY, nextY) + world.halfHeight,
            candidates);
        for (int index : candidates) {
            if (index < 0 || static_cast<std::size_t>(index) >= world.solids.size())
                continue;
            const auto& r = world.solids[static_cast<std::size_t>(index)];

            if (r.slope) {
                if (s.x + world.halfWidth <= r.left ||
                    s.x - world.halfWidth >= r.right)
                    continue;

                const double surfaceBefore = slopeHeightAt(r, oldX);
                const double surfaceAfter = slopeHeightAt(r, s.x);
                if (r.slopeFloorTop && s.vy <= 0.0 &&
                    continueGroundSlope &&
                    std::fabs((oldY - world.halfHeight) - surfaceBefore) <= 5.0) {
                    // Follow a downhill/uphill surface while the player is
                    // already standing on it. Crossing-only collision would
                    // make the player float off every descending slope.
                    nextY = surfaceAfter + world.halfHeight;
                    s.vy = 0.0;
                    s.grounded = true;
                } else if (r.slopeFloorTop && s.vy <= 0.0 &&
                           oldY - world.halfHeight >= surfaceBefore - 2.0 &&
                           nextY - world.halfHeight <= surfaceAfter + 2.0) {
                    nextY = std::max(nextY, surfaceAfter + world.halfHeight);
                    s.vy = 0.0;
                    s.grounded = true;
                } else if (!r.slopeFloorTop && s.vy > 0.0 &&
                           oldY + world.halfHeight <= surfaceBefore + 2.0 &&
                           nextY + world.halfHeight >= surfaceAfter - 2.0) {
                    nextY = std::min(nextY, surfaceAfter - world.halfHeight);
                    s.vy = 0.0;
                }
                continue;
            }

            if (!overlaps(s.x, nextY, world.halfWidth, world.halfHeight, r))
                continue;

            if (s.vy <= 0.0 && oldY - world.halfHeight >= r.top - 1.5) {
                nextY = std::max(nextY, r.top + world.halfHeight);
                s.vy = 0.0;
                s.grounded = true;
            } else if (s.vy > 0.0 && !r.passable &&
                       oldY + world.halfHeight <= r.bottom + 1.5) {
                nextY = std::min(nextY, r.bottom - world.halfHeight);
                s.vy = 0.0;
            } else if (!r.passable) {
                // Starting overlapped with a block is not considered a safe
                // route state; discard this branch rather than clipping through.
                return StepFailure::Collision;
            }
        }
        s.y = nextY;
        s.buttons = nextButtons & 7;

        if (s.y < world.minY || s.y > world.maxY)
            return StepFailure::Bounds;
        if (intersectsHazard(s, world, hazardGrid, candidates))
            return StepFailure::Hazard;
        return StepFailure::None;
    }

    static double heuristic(const State& s, const PlatformerWorldData& world) {
        const double gx = (world.goal.left + world.goal.right) * 0.5;
        const double gy = (world.goal.bottom + world.goal.top) * 0.5;
        const double dx = std::fabs(gx - s.x);
        const double dy = std::fabs(gy - s.y);
        return std::sqrt(dx * dx + dy * dy) /
            std::max(1.0, world.maxRunSpeed + 2.0);
    }

    void publishProgress(double x, long long tick, std::size_t alive) {
        {
            std::lock_guard<std::mutex> guard(m_progressMutex);
            m_progress.x = x;
            m_progress.tick = tick;
            m_progress.from = 0;
            m_progress.alive = alive;
            m_progress.running = true;
        }
        {
            std::lock_guard<std::mutex> guard(m_progressMutex);
            m_lastProgressAt = std::chrono::steady_clock::now();
        }
    }

    void runSearch(PlatformerWorldData world) {
        try {
            CellGrid solidGrid;
            CellGrid hazardGrid;
            solidGrid.build(world.solids);
            hazardGrid.build(world.hazards);

            std::vector<State> nodes;
            nodes.reserve(std::min<std::size_t>(world.maxExpanded, 500000));
            std::priority_queue<OpenEntry, std::vector<OpenEntry>, OpenCompare> open;
            std::unordered_map<StateKey, int, StateKeyHash> best;
            best.reserve(std::min<std::size_t>(world.maxExpanded, 500000));
            std::vector<int> candidates;
            candidates.reserve(96);

            State start;
            start.x = world.startX;
            start.y = world.startY;
            start.vx = world.startVX;
            start.vy = world.startVY;
            start.grounded = world.grounded;
            nodes.push_back(start);
            open.push({heuristic(start, world), 0});
            best.emplace(makeKey(start), 0);

            int goalIndex = -1;
            std::size_t expanded = 0;
            std::size_t collisionRejected = 0;
            std::size_t hazardRejected = 0;
            std::size_t boundsRejected = 0;
            double farthestX = start.x;
            double farthestY = start.y;
            double bestGoalDistance = std::numeric_limits<double>::infinity();
            constexpr int actionMasks[] = {0, 2, 4, 1, 3, 5};

            while (!open.empty() && expanded < world.maxExpanded &&
                   !m_cancel.load(std::memory_order_acquire)) {
                const auto entry = open.top();
                open.pop();
                if (entry.node < 0 || static_cast<std::size_t>(entry.node) >= nodes.size())
                    continue;

                const State current = nodes[static_cast<std::size_t>(entry.node)];
                const auto itBest = best.find(makeKey(current));
                if (itBest == best.end() || itBest->second != entry.node)
                    continue;

                ++expanded;
                farthestX = std::max(farthestX, current.x);
                farthestY = std::max(farthestY, current.y);
                const double gx = (world.goal.left + world.goal.right) * 0.5;
                const double gy = (world.goal.bottom + world.goal.top) * 0.5;
                bestGoalDistance = std::min(bestGoalDistance,
                    std::hypot(gx - current.x, gy - current.y));
                if (overlapsGoal(current, world)) {
                    goalIndex = entry.node;
                    break;
                }
                if (current.tick >= world.maxTicks)
                    continue;

                for (int action : actionMasks) {
                    State next = current;
                    const auto failure = step(next, action, world,
                        solidGrid, hazardGrid, candidates);
                    if (failure != StepFailure::None) {
                        if (failure == StepFailure::Collision) ++collisionRejected;
                        else if (failure == StepFailure::Hazard) ++hazardRejected;
                        else if (failure == StepFailure::Bounds) ++boundsRejected;
                        continue;
                    }
                    next.parent = entry.node;
                    next.tick = current.tick + 1;

                    const auto key = makeKey(next);
                    const auto found = best.find(key);
                    if (found != best.end()) {
                        const int oldIndex = found->second;
                        if (oldIndex >= 0 && static_cast<std::size_t>(oldIndex) < nodes.size() &&
                            nodes[static_cast<std::size_t>(oldIndex)].tick <= next.tick)
                            continue;
                    }

                    const int nextIndex = static_cast<int>(nodes.size());
                    nodes.push_back(next);
                    best[key] = nextIndex;
                    open.push({
                        static_cast<double>(next.tick) + heuristic(next, world),
                        nextIndex
                    });
                }

                if ((expanded & 0x3ff) == 0) {
                    publishProgress(farthestX, current.tick, open.size());
                }
            }

            if (m_cancel.load(std::memory_order_acquire)) {
                m_error = m_watchdogTriggered.load(std::memory_order_acquire)
                    ? m_watchdogReason : "Platformer search was cancelled";
                setFinished(Status::Failed);
                return;
            }

            if (goalIndex < 0) {
                m_error = fmt::format(
                    "Platformer search found no route (expanded {} states, frontier {}, "
                    "max ticks {}; start=({:.0f},{:.0f}) v=({:.2f},{:.2f}) grounded={}, "
                    "goal=({:.0f},{:.0f}), farthest=({:.0f},{:.0f}), nearest goal distance={:.0f}; "
                    "speed={:.2f}, gravity={:.2f}, jump={:.2f}, solids={}, hazards={}, "
                    "rejected collision/hazard/bounds={}/{}/{})",
                    expanded, open.size(), world.maxTicks,
                    world.startX, world.startY, world.startVX, world.startVY, world.grounded,
                    (world.goal.left + world.goal.right) * 0.5,
                    (world.goal.bottom + world.goal.top) * 0.5,
                    farthestX, farthestY, bestGoalDistance,
                    world.maxRunSpeed, world.gravity, world.jumpVelocity,
                    world.solids.size(), world.hazards.size(),
                    collisionRejected, hazardRejected, boundsRejected
                );
                setFinished(Status::Failed);
                return;
            }

            std::vector<int> masks;
            for (int index = goalIndex; index > 0; ) {
                if (static_cast<std::size_t>(index) >= nodes.size())
                    break;
                masks.push_back(nodes[static_cast<std::size_t>(index)].buttons);
                index = nodes[static_cast<std::size_t>(index)].parent;
            }
            std::reverse(masks.begin(), masks.end());

            std::vector<DPInputEdge> edges;
            int previous = 0;
            for (std::size_t tick = 0; tick < masks.size(); ++tick) {
                const int current = masks[tick] & 7;
                for (int button = 1; button <= 3; ++button) {
                    const int bit = 1 << (button - 1);
                    if ((previous ^ current) & bit)
                        edges.push_back({
                            static_cast<long long>(tick),
                            (current & bit) != 0,
                            false,
                            button
                        });
                }
                previous = current;
            }

            m_edges = std::move(edges);
            {
                std::lock_guard<std::mutex> guard(m_progressMutex);
                m_progress.x = (world.goal.left + world.goal.right) * 0.5;
                m_progress.tick = static_cast<long long>(masks.size());
                m_progress.horizon = world.maxTicks;
                m_progress.alive = 0;
                m_progress.running = false;
            }
            setFinished(Status::Ready);
        } catch (const std::exception& e) {
            m_error = e.what();
            setFinished(Status::Failed);
        } catch (...) {
            m_error = "Unknown platformer search error";
            setFinished(Status::Failed);
        }
    }

    void setFinished(Status status) {
        {
            std::lock_guard<std::mutex> guard(m_progressMutex);
            m_progress.running = false;
        }
        m_status.store(status, std::memory_order_release);
    }

    mutable std::mutex m_mutex;
    mutable std::mutex m_progressMutex;
    std::thread m_worker;
    std::atomic<Status> m_status{Status::Idle};
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_watchdogTriggered{false};
    std::vector<DPInputEdge> m_edges;
    std::string m_error;
    std::string m_watchdogReason;
    std::chrono::steady_clock::time_point m_startedAt{};
    std::chrono::steady_clock::time_point m_lastProgressAt{};
    PlatformerSearchProgress m_progress{};
};

} // namespace autogd
