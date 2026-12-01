#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/GJGroundLayer.hpp>
#include <Geode/ObjectIDs.hpp>
#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/LocalLevelManager.hpp>
#include <Geode/binding/SpawnTriggerGameObject.hpp>
#include <Geode/binding/CountTriggerGameObject.hpp>
#include <Geode/binding/ItemTriggerGameObject.hpp>
#include <Geode/binding/EnterEffectObject.hpp>
#include <Geode/binding/TriggerControlGameObject.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/EventLinkTrigger.hpp>
#include <Geode/binding/ForceBlockGameObject.hpp>
#include <Geode/binding/RotateGameplayGameObject.hpp>
#include <Geode/binding/GameOptionsTrigger.hpp>
#include <Geode/binding/CameraTriggerGameObject.hpp>
#include <Geode/modify/OptionsLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/ui/Popup.hpp>

#include "GDsolverRoute.hpp"
#include "GDsolverExport.hpp"
#include "PlatformerSearch.hpp"

// Original GDsolver in-game search and repair runtime; AutoGD keeps its own UI.
#include "mod/fxcensus.hpp"
#include "mod/repair.hpp"
#include "mod/level_slice.hpp" // Core level-slice runtime; this is not GDsolver UI.

#include <algorithm>
#include <cmath>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

using namespace geode::prelude;

namespace autogd {

constexpr char const* kVersion = "AutoGD1.0_release";

GDsolverRoute g_route;
PlatformerRoute g_platformerRoute;
bool g_usePlatformerRoute = false;
bool g_isPlatformerLevel = false;

GDsolverRoute::Status activeRouteStatus() {
    return g_usePlatformerRoute ? g_platformerRoute.status() : g_route.status();
}

const std::vector<DPInputEdge>& activeRouteEdges() {
    return g_usePlatformerRoute ? g_platformerRoute.edges() : g_route.edges();
}

const std::string& activeRouteError() {
    return g_usePlatformerRoute ? g_platformerRoute.error() : g_route.error();
}

void joinActiveRouteIfFinished() {
    if (g_usePlatformerRoute) g_platformerRoute.joinIfFinished();
    else g_route.joinIfFinished();
}

void cancelActiveRouteAndReset() {
    if (g_usePlatformerRoute) g_platformerRoute.cancelAndReset();
    else g_route.cancelAndReset();
}

bool checkActiveRouteWatchdog(std::chrono::seconds noProgress,
                              std::chrono::seconds startup) {
    return g_usePlatformerRoute
        ? g_platformerRoute.checkWatchdog(noProgress, startup)
        : g_route.checkWatchdog(noProgress, startup);
}

bool activeRouteWatchdogTriggered() {
    return g_usePlatformerRoute
        ? g_platformerRoute.watchdogTriggered()
        : g_route.watchdogTriggered();
}

bool g_replayActive = false;
bool g_replayInjecting = false;
bool g_replayButtonHeld = false;
bool g_replayButtonHeld2 = false;
bool g_replayLeftHeld = false;
bool g_replayRightHeld = false;
std::size_t g_replayInputIndex = 0;
long long g_replayTick = 0;
std::string g_lastFailureReason;

struct OfficialLevelEntry {
    int id;
    char const* name;
};

// Base Geometry Dash's 22 main levels, The Challenge, and the four official Tower levels.
constexpr OfficialLevelEntry kOfficialLevels[] = {
    {1, "Stereo Madness"},
    {2, "Back On Track"},
    {3, "Polargeist"},
    {4, "Dry Out"},
    {5, "Base After Base"},
    {6, "Cant Let Go"},
    {7, "Jumper"},
    {8, "Time Machine"},
    {9, "Cycles"},
    {10, "xStep"},
    {11, "Clutterfunk"},
    {12, "Theory of Everything"},
    {13, "Electroman Adventures"},
    {15, "Electrodynamix"},
    {16, "Hexagon Force"},
    {17, "Blast Processing"},
    {19, "Geometrical Dominator"},
    {21, "Fingerdash"},
    {22, "Dash"},
    {3001, "The Challenge"},
    {5001, "The Tower"},
    {5002, "The Sewers"},
    {5003, "The Cellar"},
    {5004, "The Secret Hollow"}
};

constexpr std::size_t kOfficialLevelCount =
    sizeof(kOfficialLevels) / sizeof(kOfficialLevels[0]);

struct OfficialBatchScan {
    bool active = false;
    bool advancePending = false;
    // Exact outgoing PlayLayer for the next automatic scene transition.
    // The pointer is cleared by that layer's onQuit, not by the incoming layer's first update.
    PlayLayer* transitionFrom = nullptr;
    std::size_t index = 0;
    std::size_t passed = 0;
    std::size_t noRoute = 0;
    std::size_t unavailable = 0;
    std::size_t replayFailed = 0;
    std::size_t timedOut = 0;
    std::size_t loadFailed = 0;
    std::ofstream report;
    std::string reportPath;
    std::chrono::steady_clock::time_point levelStartedAt{};
    std::chrono::steady_clock::time_point advanceAt{};
};

OfficialBatchScan g_batchScan;

// Freeze only the active PlayLayer simulation while GDsolver searches.
// Keep the original update path running so postUpdate can poll the worker.
bool g_searchFreezeRequested = false;
bool g_searchFreezeActive = false;
bool g_searchFreezeOriginalGameStarted = false;
// Keep AutoGD's search screen pending from scene creation until GDsolver starts.
bool g_nativeOverlayPending = false;
PlayLayer* g_searchFreezeLayer = nullptr;

void releaseReplayButtons(GJBaseGameLayer* layer) {
    g_replayActive = false;
    if (!layer) return;
    g_replayInjecting = true;
    for (int button = 1; button <= 3; ++button) {
        layer->handleButton(false, button, true);
        layer->handleButton(false, button, false);
    }
    g_replayInjecting = false;
    g_replayButtonHeld = false;
    g_replayButtonHeld2 = false;
    g_replayLeftHeld = false;
    g_replayRightHeld = false;
}

void releaseSearchFreeze(PlayLayer* layer, bool clearRequest = true) {
    if (layer && g_searchFreezeActive && g_searchFreezeLayer == layer) {
        layer->m_started = g_searchFreezeOriginalGameStarted;
        g_searchFreezeActive = false;
        g_searchFreezeLayer = nullptr;
        log::info("AutoGD: restored PlayLayer start state after route search");
    }
    if (clearRequest) g_searchFreezeRequested = false;
}

std::string csvEscape(const std::string& value) {
    std::string result = "\"";
    for (char c : value) {
        if (c == '\"') result += "\"\"";
        else result += c;
    }
    result += "\"";
    return result;
}

void writeBatchRow(const char* result, const std::string& details,
                   float percent = 0.0f, long long tick = 0) {
    if (!g_batchScan.report.is_open() ||
        g_batchScan.index >= kOfficialLevelCount) return;

    const auto& level = kOfficialLevels[g_batchScan.index];
    g_batchScan.report << level.id << ','
        << csvEscape(level.name) << ','
        << result << ','
        << std::fixed << std::setprecision(1) << percent << ','
        << tick << ','
        << csvEscape(details) << '\n';
    g_batchScan.report.flush();

    const std::string outcome = result;
    if (outcome == "PASSED") ++g_batchScan.passed;
    else if (outcome == "NO_ROUTE") ++g_batchScan.noRoute;
    else if (outcome == "UNAVAILABLE") ++g_batchScan.unavailable;
    else if (outcome == "REPLAY_FAILED") ++g_batchScan.replayFailed;
    else if (outcome == "TIMEOUT") ++g_batchScan.timedOut;
    else if (outcome == "LOAD_ERROR") ++g_batchScan.loadFailed;
}

std::string currentBatchLevelLabel() {
    if (!g_batchScan.active || g_batchScan.index >= kOfficialLevelCount)
        return {};
    const auto& level = kOfficialLevels[g_batchScan.index];
    return fmt::format("LEVEL {}/{}: {}", g_batchScan.index + 1,
                       kOfficialLevelCount, level.name);
}

void finishBatchScan() {
    releaseSearchFreeze(PlayLayer::get());
    if (g_batchScan.report.is_open()) {
        g_batchScan.report.flush();
        g_batchScan.report.close();
    }

    const auto reportPath = g_batchScan.reportPath;
    const auto passed = g_batchScan.passed;
    const auto noRoute = g_batchScan.noRoute;
    const auto unavailable = g_batchScan.unavailable;
    const auto replayFailed = g_batchScan.replayFailed;
    const auto timedOut = g_batchScan.timedOut;
    const auto loadFailed = g_batchScan.loadFailed;
    g_batchScan.active = false;
    g_batchScan.advancePending = false;

    const auto message = fmt::format(
        "Official-level scan finished.\n\n"
        "Passed: {}\nNo route: {}\nUnavailable: {}\n"
        "Replay failed: {}\nTimed out: {}\nLoad errors: {}\n\n"
        "Report: {}",
        passed, noRoute, unavailable, replayFailed, timedOut, loadFailed,
        reportPath
    );
    log::info("AutoGD official scan complete: {}", message);
    FLAlertLayer::create("AutoGD diagnostic scan", message.c_str(), "OK")->show();
}

void launchBatchLevel() {
    if (!g_batchScan.active) return;

    if (g_batchScan.index >= kOfficialLevelCount) {
        finishBatchScan();
        return;
    }

    const auto& entry = kOfficialLevels[g_batchScan.index];
    auto* manager = GameLevelManager::sharedState();
    auto* level = manager ? manager->getMainLevel(entry.id, false) : nullptr;
    if (!level) {
        writeBatchRow("LOAD_ERROR", "GameLevelManager returned no official level");
        ++g_batchScan.index;
        launchBatchLevel();
        return;
    }

    auto* scene = PlayLayer::scene(level, false);
    if (!scene) {
        writeBatchRow("LOAD_ERROR", "PlayLayer::scene returned null");
        ++g_batchScan.index;
        launchBatchLevel();
        return;
    }

    g_batchScan.levelStartedAt = std::chrono::steady_clock::now();
    GameManager::sharedState()->m_sceneEnum = 3;
    CCDirector::sharedDirector()->replaceScene(scene);
}

bool startOfficialBatchScan() {
    if (g_batchScan.active) return false;

    g_usePlatformerRoute = false;
    g_platformerRoute.cancelAndReset();
    g_route.cancelAndReset();
    g_replayActive = false;
    g_replayInjecting = false;
    g_replayButtonHeld = false;
    g_replayButtonHeld2 = false;
    g_replayLeftHeld = false;
    g_replayRightHeld = false;
    g_replayInputIndex = 0;
    g_replayTick = 0;
    g_lastFailureReason.clear();

    g_batchScan = OfficialBatchScan{};
    g_batchScan.reportPath =
        (Mod::get()->getPersistentDir() / "autogd-official-level-scan.csv").string();
    g_batchScan.report.open(g_batchScan.reportPath, std::ios::out | std::ios::trunc);
    if (!g_batchScan.report.is_open()) {
        FLAlertLayer::create("AutoGD", "Could not create the diagnostic report file.", "OK")->show();
        return false;
    }

    g_batchScan.report << "level_id,level_name,result,percent,tick,details\n";
    g_batchScan.report.flush();
    g_batchScan.active = true;
    g_searchFreezeRequested = true;
    Mod::get()->setSavedValue<bool>("auto-play", true);
    launchBatchLevel();
    return true;
}

std::string wrapStatusText(const std::string& source, std::size_t lineWidth) {
    std::istringstream words(source);
    std::string word;
    std::string line;
    std::string result;

    while (words >> word) {
        if (line.empty()) {
            line = word;
        } else if (line.size() + 1 + word.size() <= lineWidth) {
            line += " " + word;
        } else {
            if (!result.empty()) result += '\n';
            result += line;
            line = word;
        }
    }

    if (!line.empty()) {
        if (!result.empty()) result += '\n';
        result += line;
    }
    return result;
}

bool autoPlayEnabled() {
    return Mod::get()->getSavedValue<bool>("auto-play", true);
}

bool showStatusEnabled() {
    return Mod::get()->getSavedValue<bool>("show-status", true);
}

// Arm GDsolver's original session before PlayLayer::init runs. This calls the
// native repair/search loop directly without adding GDsolver's menu or HUD.
void armNativeGDsolverSolve(GJGameLevel* level) {
    g_nativeOverlayPending = false;
    g_usePlatformerRoute = false;
    g_isPlatformerLevel = false;
    if (!level) return;

    // Detect platformer levels regardless of the Auto Play toggle, then
    // skip all solver setup for them in this release.
    const auto rawLevel = rawLevelStringForSolver(level);
    const int platformerFlag = readLevelHeaderIntForSolver(rawLevel, "kA22", 0);
    if (platformerFlag == 1) {
        g_isPlatformerLevel = true;
        g_platformerRoute.cancelAndReset();
        g_replayActive = false;
        g_replayInjecting = false;
        g_replayInputIndex = 0;
        g_replayTick = 0;
        g_searchFreezeRequested = false;
        p1::g_uiArmedLevel = nullptr;
        p1::g_uiMode = 0;
        log::info("AutoGD: platformer detected; search is disabled in this release");
        return;
    }

    if (!autoPlayEnabled() || g_batchScan.active) return;

    // Keep the original GDsolver search and repair path for classic levels.
    g_nativeOverlayPending = true;
    p1::g_uiMode = p1::UI_MODE_SOLVE;
    p1::g_uiCoins = false;
    p1::g_uiGlitch = false;
    p1::g_uiGlitchMode = p1::UI_GLITCH_OFF;
    p1::g_uiSecSolve = true;
    p1::g_uiSearch = p1::UI_SEARCH_DP;
    p1::g_uiArmedLevel = level;
    log::info("AutoGD: armed original GDsolver repair session for level {}", level->m_levelID.value());
}

bool nativeGDsolverSessionActive() {
    return p1::g_started && p1::g_cfg.dpSolve && !p1::g_sessionOver;
}

bool isHazard(GameObjectType type) {
    return type == GameObjectType::Hazard ||
        type == GameObjectType::AnimatedHazard;
}

bool isPlatformerSolid(GameObjectType type) {
    return type == GameObjectType::Solid ||
        type == GameObjectType::Breakable ||
        type == GameObjectType::Slope;
}

bool buildPlatformerWorld(PlayLayer* layer, PlatformerWorldData& world,
                          std::string& reason) {
    if (!layer || !layer->m_player1 || !layer->m_objects) {
        reason = "Platformer world is not ready (player/object list missing)";
        return false;
    }
    if (!layer->m_isPlatformer) {
        reason = "Platformer flag kA22 was set, but the live PlayLayer is not platformer";
        return false;
    }

    auto* player = layer->m_player1;
    const auto playerRect = player->getObjectRect();
    world.startX = player->getPositionX();
    world.startY = player->getPositionY();
    world.startVX = player->m_platformerXVelocity;
    world.startVY = player->m_yVelocity;
    world.halfWidth = std::max(5.0, static_cast<double>(playerRect.size.width) * 0.5);
    world.halfHeight = std::max(5.0, static_cast<double>(playerRect.size.height) * 0.5);
    world.grounded = player->m_isOnGround || player->m_touchingGround ||
        player->m_isOnSlope;

    const double speedScale = std::max(0.65, static_cast<double>(player->m_playerSpeed));
    world.maxRunSpeed = std::clamp(4.8 * speedScale, 3.2, 7.2);
    const double gravity = std::abs(
        static_cast<double>(player->m_gravity) *
        static_cast<double>(player->m_gravityMod)
    );
    if (std::isfinite(gravity) && gravity > 0.05)
        world.gravity = std::clamp(gravity, 0.15, 1.5);

    // In current 2.2091 bindings this field is the platformer's horizontal
    // release-friction ramp: actual friction is min(1, ramp + 0.2).
    const double releaseFriction =
        static_cast<double>(player->m_decelerationRamp) + 0.2;
    if (std::isfinite(releaseFriction))
        world.groundFriction = std::clamp(releaseFriction, 0.2, 1.0);
    if (player->m_isOnIce)
        world.groundFriction = std::max(world.groundFriction, 0.97);

    world.minY = std::min(-160.0, world.startY - 500.0);
    world.maxY = std::max(1800.0, world.startY + 1600.0);

    // The ground layers are not GameObjects in m_objects, but they are real
    // platformer collision surfaces. Model their top edges explicitly or a
    // route would fall through the base floor in the synthetic world.
    const auto addGroundSurface = [&](GJGroundLayer* ground) {
        if (!ground) return;
        const double groundY = static_cast<double>(ground->getGroundY());
        if (!std::isfinite(groundY)) return;
        // Visibility is purely visual: a hidden ground sprite can still
        // be an active platformer collision surface.
        const double groundRight = std::max(
            world.startX + 1000.0,
            static_cast<double>(layer->m_levelLength) + 1000.0
        );
        PlatformerRect floor{
            world.startX - 1000.0,
            groundRight,
            groundY - 64.0,
            groundY,
            false
        };
        floor.ground = true;
        world.solids.push_back(floor);
    };
    addGroundSurface(layer->m_groundLayer);
    addGroundSurface(layer->m_groundLayer2);

    auto* anticheat = layer->m_anticheatSpike;
    bool foundPlatformerEnd = false;
    for (auto* object : geode::cocos::CCArrayExt<GameObject*>(layer->m_objects)) {
        if (object && object->m_objectID == ObjectID::EndTrigger) {
            const auto endRect = object->getObjectRect();
            if (endRect.size.width > 1.0f && endRect.size.height > 1.0f) {
                world.goal = {
                    static_cast<double>(endRect.getMinX()),
                    static_cast<double>(endRect.getMaxX()),
                    static_cast<double>(endRect.getMinY()),
                    static_cast<double>(endRect.getMaxY()),
                    true
                };
                foundPlatformerEnd = true;
            }
        }
        if (!object || object == anticheat) continue;
        const auto rect = object->getObjectRect();
        if (rect.size.width <= 1.0f || rect.size.height <= 1.0f) continue;

        PlatformerRect box{
            static_cast<double>(rect.getMinX()),
            static_cast<double>(rect.getMaxX()),
            static_cast<double>(rect.getMinY()),
            static_cast<double>(rect.getMaxY()),
            object->m_isPassable || object->m_objectType == GameObjectType::Breakable
        };

        if (object->m_objectType == GameObjectType::Slope) {
            // Do not turn the whole slope AABB into a vertical wall. Geometry
            // Dash exposes the actual surface height at any X coordinate.
            box.slope = true;
            box.slopeFloorTop = object->slopeFloorTop();
            box.slopeYLeft = object->slopeYPos(static_cast<float>(box.left));
            box.slopeYRight = object->slopeYPos(static_cast<float>(box.right));
        }

        if (isHazard(object->m_objectType) ||
            (object->m_objectType == GameObjectType::Slope && object->m_slopeIsHazard)) {
            world.hazards.push_back(box);
            world.maxY = std::max(world.maxY, box.top + 300.0);
        } else if (isPlatformerSolid(object->m_objectType)) {
            world.solids.push_back(box);
            world.maxY = std::max(world.maxY, box.top + 300.0);
            world.minY = std::min(world.minY, box.bottom - 300.0);
        }
    }

    if (!foundPlatformerEnd) {
        auto* endPortal = layer->m_endPortal;
        if (!endPortal) {
            reason = "Platformer end trigger and fallback end portal are not available";
            return false;
        }
        const auto goalRect = endPortal->getObjectRect();
        if (goalRect.size.width > 1.0f && goalRect.size.height > 1.0f) {
            world.goal = {
                static_cast<double>(goalRect.getMinX()),
                static_cast<double>(goalRect.getMaxX()),
                static_cast<double>(goalRect.getMinY()),
                static_cast<double>(goalRect.getMaxY()),
                true
            };
        } else {
            const auto goalPos = endPortal->getPosition();
            world.goal = {
                static_cast<double>(goalPos.x - 24.0f),
                static_cast<double>(goalPos.x + 24.0f),
                static_cast<double>(goalPos.y - 24.0f),
                static_cast<double>(goalPos.y + 24.0f),
                true
            };
        }
    }

    world.minY = std::min(world.minY, world.goal.bottom - 300.0);
    world.maxY = std::max(world.maxY, world.goal.top + 300.0);

    // In platformer mode m_levelLength can describe a camera/progress span
    // rather than the actual last object coordinate. Ensure the synthetic
    // floor reaches the located EndTrigger even when that value is short.
    for (auto& solid : world.solids) {
        if (!solid.ground) continue;
        solid.left = std::min(solid.left, world.goal.left - 1000.0);
        solid.right = std::max(solid.right, world.goal.right + 1000.0);
    }

    const double goalDistance = std::hypot(
        (world.goal.left + world.goal.right) * 0.5 - world.startX,
        (world.goal.bottom + world.goal.top) * 0.5 - world.startY
    );
    world.maxTicks = static_cast<int>(std::clamp(
        1600.0 + goalDistance * 2.8, 3500.0, 10000.0
    ));

    if (world.solids.empty()) {
        reason = "Platformer map contains no static solid geometry";
        return false;
    }
    if (world.goal.right <= world.goal.left || world.goal.top <= world.goal.bottom) {
        reason = "Platformer end-portal hitbox is invalid";
        return false;
    }

    log::info(
        "AutoGD platformer map: {} solids, {} hazards, start=({:.1f},{:.1f}) "
        "v=({:.2f},{:.2f}), goal=({:.1f},{:.1f}), maxTicks={}",
        world.solids.size(), world.hazards.size(),
        world.startX, world.startY, world.startVX, world.startVY,
        (world.goal.left + world.goal.right) * 0.5,
        (world.goal.bottom + world.goal.top) * 0.5,
        world.maxTicks
    );
    return true;
}

// Export the static gameplay objects understood by the route planner.
// Harmless decorations and coins are omitted. Moving/grouped geometry, unknown
// triggers and mechanics requiring extra teleport/trigger data are rejected.
bool isSpeedModifierId(int id) {
    return id == 200 || id == 201 || id == 202 || id == 203 || id == 1334;
}

// Enter-effect modifiers only select the visual effect used when entering/exiting
// a section. In GD 2.2091, updateActiveEnterEffect stores these in the enter/exit
// channel maps; they do not alter collision geometry or player movement.
// IDs 22-28 are the basic effects (27 = SmallToBig), 55-59 are variants.
bool isEnterEffectTriggerId(int id) {
    switch (id) {
        case 22: case 23: case 24: case 25:
        case 26: case 27: case 28:
        case 55: case 56: case 57: case 58: case 59:
            return true;
        default:
            return false;
    }
}

// These triggers alter only appearance, never collision geometry or player
// physics. This list matches GDsolver's visualOnly/actLookOnlyId tables.
bool isVisualOnlyTriggerId(int id) {
    switch (id) {
        case 29:   // Legacy BG color
        case 30:   // Legacy Ground color
        case 32:   // Enable Ghost Trail
        case 33:   // Disable Ghost Trail
        case 104:  // Legacy Line color
        case 105:  // Legacy Object color
        case 221:  // Legacy Color-1
        case 717:  // Legacy Color-2
        case 718:  // Legacy Color-3
        case 743:  // Legacy Color-4
        case 744:  // Legacy 3DL color
        case 899:  // Current Color Trigger
        case 900:  // Legacy Ground-2 color
        case 915:  // Legacy Line color
        case 1006: // Pulse visual effect
        case 1007: // Alpha Trigger
            return true;
        default:
            return false;
    }
}

int readLevelHeaderInt(const std::string& raw, const std::string& wanted, int fallback = -1) {
    const auto end = raw.find(';');
    if (end == std::string::npos) return fallback;
    std::istringstream input(raw.substr(0, end));
    std::string key, value;
    while (std::getline(input, key, ',')) {
        if (!std::getline(input, value, ',')) break;
        if (key == wanted) {
            try { return std::stoi(value); }
            catch (...) { return fallback; }
        }
    }
    return fallback;
}

bool buildStaticCubeLevelCsv(
    CCArray* objects,
    std::string& csv,
    GDsolverFiles& files,
    std::string& reason
) {
    auto* layer = PlayLayer::get();
    if (!layer || !objects || layer->m_objects != objects) {
        reason = "The active PlayLayer does not own this level object list";
        return false;
    }

    // The pinned GDsolver core does not model mirror portal object types 14/15.
    // Keep this explicit rather than letting an unknown portal disappear from
    // the physics model and produce an unsafe route.
    for (auto* object : CCArrayExt<GameObject*>(objects)) {
        if (object && (static_cast<int>(object->m_objectType) == 14 ||
                       static_cast<int>(object->m_objectType) == 15)) {
            reason = fmt::format(
                "Pinned GDsolver core does not model mirror portal ID {} (object type {})",
                object->m_objectID, static_cast<int>(object->m_objectType)
            );
            return false;
        }
    }

    if (!exportGDsolverLevel(layer, csv, files, reason))
        return false;

    const auto stats = dpcore::statsFromCsv(csv);
    if (!stats.ok || !stats.unsupported.empty()) {
        reason = stats.unsupported.empty()
            ? "GDsolver could not parse the exported level data"
            : stats.unsupported;
        return false;
    }
    // Match the original mod's safe whole-level default: one tick per level
    // pixel plus a 2,000-tick margin, with a minimum of 3,000 ticks.
    files.horizon = std::max<long long>(
        3000LL,
        static_cast<long long>(std::ceil(std::max(0.0, stats.maxX))) + 2000LL
    );
    // The pinned GDsolver cap ladder can execute up to 8 whole search attempts,
    // each resetting its progress bar. On long levels use one full-cap search
    // instead, while keeping the fast 125->2000 ladder for short levels.
    constexpr double kCapLadderMaxLevelX = 20000.0;
    files.useCapLadder = stats.maxX < kCapLadderMaxLevelX;
    return true;
}

} // namespace autogd

// Apply planned edges at the game's physics-step boundary, not per render frame.
class $modify(AutoGDPlanInputLayer, GJBaseGameLayer) {
    void update(float dt) {
        auto* activeLayer = PlayLayer::get();
        const bool isActivePlayLayer =
            activeLayer && static_cast<GJBaseGameLayer*>(activeLayer) == this;

        if (isActivePlayLayer) {
            // Carry the freeze request across automatic scene replacement.
            if (autogd::g_searchFreezeActive &&
                autogd::g_searchFreezeLayer != activeLayer) {
                autogd::g_searchFreezeActive = false;
                autogd::g_searchFreezeLayer = nullptr;
            }

            const auto solverStatus = autogd::activeRouteStatus();
            const bool keepGameplayFrozen =
                autogd::g_searchFreezeRequested &&
                autogd::autoPlayEnabled() &&
                !autogd::g_replayActive &&
                (solverStatus != autogd::GDsolverRoute::Status::Failed ||
                 autogd::g_batchScan.active);

            if (keepGameplayFrozen) {
                if (!autogd::g_searchFreezeActive) {
                    autogd::g_searchFreezeOriginalGameStarted = activeLayer->m_started;
                    autogd::g_searchFreezeLayer = activeLayer;
                    autogd::g_searchFreezeActive = true;
                    log::info("AutoGD: freezing level simulation during GDsolver search");
                }
                activeLayer->m_started = false;
            } else {
                autogd::releaseSearchFreeze(activeLayer);
            }
        }

        GJBaseGameLayer::update(dt);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto* activeLayer = PlayLayer::get();
        const bool isActivePlayLayer =
            activeLayer && static_cast<GJBaseGameLayer*>(activeLayer) == this;

        if (autogd::g_replayActive && isActivePlayLayer) {
            if (!autogd::autoPlayEnabled()) {
                autogd::releaseReplayButtons(this);
            } else {
                const auto& edges = autogd::activeRouteEdges();
                while (autogd::g_replayInputIndex < edges.size() &&
                       edges[autogd::g_replayInputIndex].tick <= autogd::g_replayTick) {
                    const auto& edge = edges[autogd::g_replayInputIndex];
                    // Classic routes use button 1; the platformer planner emits
                    // button 1=jump, 2=left, 3=right at this same physics boundary.
                    autogd::g_replayInjecting = true;
                    this->handleButton(edge.down, edge.button, !edge.player2);
                    autogd::g_replayInjecting = false;
                    if (edge.player2) {
                        if (edge.button == 1) autogd::g_replayButtonHeld2 = edge.down;
                    } else if (edge.button == 1) {
                        autogd::g_replayButtonHeld = edge.down;
                    } else if (edge.button == 2) {
                        autogd::g_replayLeftHeld = edge.down;
                    } else if (edge.button == 3) {
                        autogd::g_replayRightHeld = edge.down;
                    }
                    ++autogd::g_replayInputIndex;
                }
            }
        }

        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (autogd::g_replayActive && isActivePlayLayer)
            ++autogd::g_replayTick;
    }

    // Ignore keyboard/controller input during autonomous playback. Without this,
    // a stray manual press is mixed into a deterministic solver plan.
    void handleButton(bool down, int button, bool isPlayer1) {
        if (autogd::g_replayActive && autogd::autoPlayEnabled() &&
            !autogd::g_replayInjecting) {
            return;
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

class AutoGDLevelsPopup : public Popup {
protected:
    CCLabelBMFont* m_statsLabel = nullptr;

    CCMenuItemToggler* addToggle(
        char const* label,
        char const* key,
        bool defaultValue,
        float y
    ) {
        auto toggle = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(AutoGDLevelsPopup::onToggle), 0.7f
        );
        if (!toggle) return nullptr;

        toggle->setUserObject(CCString::create(key));
        toggle->toggle(Mod::get()->getSavedValue<bool>(key, defaultValue));
        toggle->setPosition({62.0f, y});
        m_buttonMenu->addChild(toggle);

        auto text = CCLabelBMFont::create(label, "bigFont.fnt");
        text->setAnchorPoint({0.0f, 0.5f});
        text->setScale(0.52f);
        text->setPosition({84.0f, y});
        m_mainLayer->addChild(text);
        return toggle;
    }

    bool init() {
        if (!Popup::init(370.0f, 245.0f)) return false;

        this->setTitle("AutoGDLevels");
        this->setKeypadEnabled(true);

        auto description = CCLabelBMFont::create(
            "AutoGD 0.9.24 TEST | Long-level search",
            "chatFont.fnt"
        );
        description->setScale(0.55f);
        description->setPosition({185.0f, 195.0f});
        m_mainLayer->addChild(description);

        this->addToggle("Autopilot", "auto-play", true, 150.0f);
        this->addToggle("Show in-game stats", "show-status", true, 108.0f);

        auto* scanSprite = ButtonSprite::create(
            "SCAN ALL OFFICIAL LEVELS", 190, true, "goldFont.fnt", "GJ_button_01.png", 28, 0.55f
        );
        if (scanSprite) {
            auto* scanButton = CCMenuItemSpriteExtra::create(
                scanSprite, this, menu_selector(AutoGDLevelsPopup::onStartOfficialScan)
            );
            if (scanButton) {
                scanButton->setPosition({185.0f, 55.0f});
                m_buttonMenu->addChild(scanButton);
            }
        }

        m_statsLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLabel->setScale(0.36f);
        m_statsLabel->setAnchorPoint({0.0f, 0.5f});
        m_statsLabel->setPosition({18.0f, 20.0f});
        m_mainLayer->addChild(m_statsLabel);
        this->refreshStats();
        return true;
    }

    void onStartOfficialScan(CCObject*) {
        if (autogd::g_batchScan.active) return;
        autogd::startOfficialBatchScan();
    }

    void onToggle(CCObject* sender) {
        auto* toggle = static_cast<CCMenuItemToggler*>(sender);
        auto* keyObject = static_cast<CCString*>(toggle->getUserObject());
        if (!keyObject) return;

        const std::string key = keyObject->getCString();
        const bool current = Mod::get()->getSavedValue<bool>(key, true);
        Mod::get()->setSavedValue<bool>(key, !current);
        this->refreshStats();
    }

    void refreshStats() {
        if (!m_statsLabel) return;

        const auto status = autogd::activeRouteStatus();
        const char* statusText =
            status == autogd::GDsolverRoute::Status::Searching ? "SEARCHING" :
            status == autogd::GDsolverRoute::Status::Ready ? "READY" :
            status == autogd::GDsolverRoute::Status::Failed ? "NO ROUTE" :
            autogd::g_lastFailureReason.empty() ? "IDLE" : "UNAVAILABLE";

        const std::string detail =
            autogd::wrapStatusText(autogd::g_lastFailureReason, 42);
        m_statsLabel->setString(fmt::format(
            "Status: {} | Inputs: {}{}",
            statusText,
            autogd::activeRouteEdges().size(),
            detail.empty() ? "" : fmt::format("\n{}", detail)
        ).c_str());
    }

public:
    static AutoGDLevelsPopup* create() {
        auto ret = new AutoGDLevelsPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// Add exactly one AutoGD entry to Geometry Dash's OptionsLayer.
class $modify(AutoGDOptionsLayer, OptionsLayer) {
    static void onModify(auto& self) {
        std::ignore = self.setHookPriority("OptionsLayer::customSetup", Priority::LatePost);
    }

    void customSetup() {
        OptionsLayer::customSetup();

        CCMenu* optionsMenu = nullptr;
        unsigned int largestMenu = 0;
        for (auto* child : CCArrayExt<CCNode*>(m_mainLayer->getChildren())) {
            auto* candidate = typeinfo_cast<CCMenu*>(child);
            if (!candidate) continue;
            const auto count = candidate->getChildrenCount();
            if (count > largestMenu) {
                largestMenu = count;
                optionsMenu = candidate;
            }
        }

        if (!optionsMenu || largestMenu < 4) return;
        if (m_mainLayer->getChildByID("autogd-levels-menu")) return;

        auto* sprite = ButtonSprite::create(
            "AutoGDLevels", 145, true, "goldFont.fnt", "GJ_button_01.png", 28, 0.55f
        );
        if (!sprite) return;

        auto* button = CCMenuItemSpriteExtra::create(
            sprite, this, menu_selector(AutoGDOptionsLayer::onAutoGDLevels)
        );
        if (!button) return;
        button->setID("autogd-levels-button");
        button->setPosition(CCPointZero);

        auto* autoGDMenu = CCMenu::create();
        if (!autoGDMenu) return;
        autoGDMenu->setID("autogd-levels-menu");
        autoGDMenu->addChild(button);

        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        autoGDMenu->setPosition({winSize.width * 0.5f, winSize.height * 0.5f - 42.0f});
        m_mainLayer->addChild(autoGDMenu, 100);
    }

    void onAutoGDLevels(CCObject*) {
        AutoGDLevelsPopup::create()->show();
    }
};

class $modify(AutoGDPlayLayer, PlayLayer) {
    // Arm the native session before the game's factory builds and initializes the layer.
    static CCScene* scene(GJGameLevel* level, bool useReplay) {
        autogd::armNativeGDsolverSolve(level);
        return PlayLayer::scene(level, useReplay);
    }

    struct Fields {
        Ref<CCLabelBMFont> status;
        Ref<CCLayerColor> loadingScreen;
        Ref<CCLayerColor> loadingPanel;
        Ref<CCLayerColor> loadingAccent;
        Ref<CCLayerColor> loadingLevelTrack;
        Ref<CCLayerColor> loadingLevelFill;
        Ref<CCLayerColor> loadingSearchTrack;
        Ref<CCLayerColor> loadingSearchFill;
        Ref<geode::Label> loadingHeading;
        Ref<geode::Label> loadingMessage;
        Ref<geode::Label> loadingSubtitle;
        Ref<geode::Label> loadingTimer;
        Ref<geode::Label> loadingPhase;
        Ref<geode::Label> loadingLevelLabel;
        Ref<geode::Label> loadingSearchLabel;
        Ref<geode::Label> loadingProgress;
        bool loadingScreenVisible = false;
        std::chrono::steady_clock::time_point searchStartedAt{};
        std::chrono::steady_clock::time_point lastLoadingRefresh{};
        long long lastLoadingSecond = -1;
        bool searchStarted = false;
        bool replayStarted = false;
        bool replayCompleted = false;
        bool planFailedInGame = false;
        bool failureReported = false;
        bool batchPracticeEnabled = false;
        bool waitingDiagnosticLogged = false;
        int idleRecoveryCount = 0;
        std::string failureReason;
        int statusCounter = 0;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto* fields = m_fields.self();
        this->ensureStatusLabel();

        // Platformer route search is intentionally disabled for AutoGD 1.0.
        // Return before any search, replay, or repair adapter can be entered.
        if (autogd::g_isPlatformerLevel) {
            this->hideLoadingScreen();
            this->updateStatusText();
            if (autogd::g_batchScan.active) {
                this->finishBatchTest(
                    fields, "UNAVAILABLE",
                    "Platformer is being developed"
                );
            }
            return;
        }

        if (autogd::g_batchScan.active) {
            log::debug("AutoGD official scan active at {}", autogd::currentBatchLevelLabel());
        }

        if (autogd::g_batchScan.active && m_player1 && !fields->batchPracticeEnabled) {
            // Keep the scan from changing official completion records.
            if (!m_isPracticeMode) this->togglePracticeMode(true);
            fields->batchPracticeEnabled = true;
        }

        if (autogd::g_batchScan.active && !autogd::g_batchScan.advancePending) {
            const auto elapsed = std::chrono::steady_clock::now() -
                autogd::g_batchScan.levelStartedAt;
            if (elapsed > std::chrono::seconds(120)) {
                this->finishBatchTest(
                    fields, "TIMEOUT",
                    "Per-level safety timeout after 120 seconds"
                );
                return;
            }
        }

        this->updateStatusText();

        // Do not silently leave the batch tester displaying IDLE when the new
        // PlayLayer has not finished creating its player/object array.
        if (!m_player1 || !m_objects) {
            if (autogd::g_batchScan.active && !fields->waitingDiagnosticLogged) {
                log::warn(
                    "AutoGD {} is waiting for level initialization: player={}, objects={}, advancePending={}",
                    autogd::currentBatchLevelLabel(),
                    m_player1 != nullptr,
                    m_objects != nullptr,
                    autogd::g_batchScan.advancePending
                );
                fields->waitingDiagnosticLogged = true;
            }
            return;
        }
        fields->waitingDiagnosticLogged = false;

        if (!autogd::autoPlayEnabled()) {
            autogd::g_nativeOverlayPending = false;
            if (autogd::g_batchScan.active) {
                autogd::writeBatchRow("ABORTED", "Autopilot was disabled during scan");
                autogd::g_batchScan.active = false;
                if (autogd::g_batchScan.report.is_open())
                    autogd::g_batchScan.report.close();
            }
            this->stopAutomation(fields);
            return;
        }

        if (autogd::g_batchScan.active && autogd::g_batchScan.advancePending) {
            // Advance from the live PlayLayer update loop. Cocos actions can be
            // paused/stopped during level-completion transitions, leaving the
            // old CCSequence callback pending forever.
            if (std::chrono::steady_clock::now() >= autogd::g_batchScan.advanceAt) {
                log::info("AutoGD official scan: update-loop advance fired for {}",
                          autogd::currentBatchLevelLabel());
                this->advanceBatchScan();
            }
            return;
        }

        if (fields->replayCompleted) {
            if (autogd::g_batchScan.active)
                this->finishBatchTest(fields, "PASSED", "Route replay reached 100 percent");
            return;
        }
        if (fields->planFailedInGame) {
            if (autogd::g_batchScan.active)
                this->finishBatchTest(fields, "REPLAY_FAILED", fields->failureReason);
            return;
        }
        if (fields->failureReported) {
            if (autogd::g_batchScan.active)
                this->finishBatchTest(fields, "UNAVAILABLE", fields->failureReason);
            return;
        }

        // Normal Auto Play runs through GDsolver's complete repair loop:
        // search -> replay verification -> fixups/re-anchoring -> another search.
        // Keep the legacy one-shot adapter only for AutoGD's diagnostic batch scan.
        if (!autogd::g_batchScan.active && !autogd::g_usePlatformerRoute) {
            if (autogd::nativeGDsolverSessionActive()) {
                autogd::g_nativeOverlayPending = false;
                // Native search HUD is driven by GJBaseGameLayer::update in the
                // same frame loop as GDsolver, not by this postUpdate hook.
                this->hideLoadingScreen();
                return;
            }
            if (autogd::g_nativeOverlayPending) {
                this->hideLoadingScreen();
                return;
            }
            this->hideLoadingScreen();
            return;
        }

        autogd::joinActiveRouteIfFinished();
        auto status = autogd::activeRouteStatus();

        // If a scene transition cancelled the shared worker after this
        // PlayLayer marked its search as started, recover instead of displaying
        // IDLE forever. A bounded retry avoids an endless restart loop.
        if (status == autogd::GDsolverRoute::Status::Idle &&
            fields->searchStarted && !fields->replayStarted &&
            fields->idleRecoveryCount < 2) {
            ++fields->idleRecoveryCount;
            fields->searchStarted = false;
            log::warn(
                "AutoGD {} detected an unexpected Idle solver; restarting search (recovery {}/2)",
                autogd::g_batchScan.active
                    ? autogd::currentBatchLevelLabel()
                    : "single-level run",
                fields->idleRecoveryCount
            );
        }

        if (status == autogd::GDsolverRoute::Status::Idle && !fields->searchStarted) {
            const auto batchLabel = autogd::currentBatchLevelLabel();
            this->showLoadingScreen(
                autogd::g_batchScan.active ? "OFFICIAL LEVEL SCAN" : "PREPARING LEVEL",
                autogd::g_batchScan.active
                    ? batchLabel.c_str()
                    : "CHECKING GAME MODE AND READING LEVEL OBJECTS"
            );

            bool searchStarted = false;

            if (autogd::g_usePlatformerRoute) {
                autogd::PlatformerWorldData world;
                std::string reason;
                if (!autogd::buildPlatformerWorld(this, world, reason)) {
                    fields->failureReason = reason;
                    autogd::g_lastFailureReason = reason;
                    fields->failureReported = true;
                    log::warn("AutoGD platformer: map unavailable: {}", reason);
                    this->hideLoadingScreen();
                    this->updateStatusText();
                    return;
                }

                autogd::g_lastFailureReason.clear();
                this->showLoadingScreen(
                    "SEARCHING PLATFORMER ROUTE",
                    "2D SEARCH: LEFT / RIGHT / JUMP"
                );
                fields->searchStartedAt = std::chrono::steady_clock::now();
                fields->lastLoadingSecond = -1;
                log::info("AutoGD: starting independent platformer 2D search; objects={}",
                          m_objects->count());
                searchStarted = autogd::g_platformerRoute.start(std::move(world));
            } else {
                if (m_isPlatformer || m_player1->m_isShip || m_player1->m_isBird ||
                    m_player1->m_isBall || m_player1->m_isDart ||
                    m_player1->m_isRobot || m_player1->m_isSpider ||
                    m_player1->m_isSwing) {
                    fields->failureReason = "This non-platformer game mode is not supported by the route adapter";
                    autogd::g_lastFailureReason = fields->failureReason;
                    fields->failureReported = true;
                    this->hideLoadingScreen();
                    this->updateStatusText();
                    return;
                }

                std::string csv;
                autogd::GDsolverFiles solverFiles;
                solverFiles.dataDir = (Mod::get()->getPersistentDir() / "gdsolver-data").string();
                std::string reason;
                if (!autogd::buildStaticCubeLevelCsv(m_objects, csv, solverFiles, reason)) {
                    fields->failureReason = reason;
                    autogd::g_lastFailureReason = reason;
                    fields->failureReported = true;
                    log::warn("AutoGD: level route unavailable: {}", reason);
                    this->hideLoadingScreen();
                    this->updateStatusText();
                    return;
                }

                autogd::g_lastFailureReason.clear();
                if (!solverFiles.useCapLadder) {
                    log::info(
                        "AutoGD: long level (maxX {:.0f}) - using one full-cap 2000-state search; cap ladder disabled",
                        dpcore::statsFromCsv(csv).maxX
                    );
                }
                const std::string startArg =
                    "0,-1.29825,105,0,0,1,0,0,0,0,0,0,0,0,0.9";
                const auto outputPath = (Mod::get()->getPersistentDir() /
                    "autogd-route-plan.txt").string();

                this->showLoadingScreen(
                    "SEARCHING FOR A COMPLETE ROUTE",
                    "THE LEVEL WILL START WHEN A ROUTE IS READY"
                );
                fields->searchStartedAt = std::chrono::steady_clock::now();
                fields->lastLoadingSecond = -1;

                log::info("AutoGD: {} starting GDsolver; objects={}",
                          autogd::g_batchScan.active
                              ? autogd::currentBatchLevelLabel()
                              : "single-level run",
                          m_objects->count());
                searchStarted = autogd::g_route.start(
                    csv, std::move(solverFiles), outputPath, startArg);
            }

            if (!searchStarted) {
                autogd::releaseSearchFreeze(this);
                fields->failureReason = fmt::format(
                    "Could not start route search (solver status {})",
                    static_cast<int>(autogd::activeRouteStatus())
                );
                autogd::g_lastFailureReason = fields->failureReason;
                fields->failureReported = true;
                this->hideLoadingScreen();
                this->updateStatusText();
                return;
            }

            fields->searchStarted = true;
            autogd::g_searchFreezeRequested = true;
            log::info("AutoGD: {} route-search worker started",
                      autogd::g_usePlatformerRoute
                          ? "platformer 2D"
                          : (autogd::g_batchScan.active
                              ? autogd::currentBatchLevelLabel()
                              : "single-level GDsolver"));
            this->updateStatusText();
            return;
        }

        if (status == autogd::GDsolverRoute::Status::Searching) {
            // GDsolver publishes its current tick every search layer. Cancel a
            // worker only after it has truly stopped advancing.
            if (autogd::checkActiveRouteWatchdog(
                    std::chrono::seconds(180), std::chrono::seconds(300))) {
                log::warn("AutoGD: solver watchdog requested cancellation");
            }
            autogd::g_searchFreezeRequested = true;
            this->updateLoadingTimer();
            this->updateStatusText();
            return;
        }

        if (status == autogd::GDsolverRoute::Status::Failed) {
            if (!autogd::g_batchScan.active)
                autogd::releaseSearchFreeze(this);
            fields->failureReason = autogd::activeRouteError();
            autogd::g_lastFailureReason = fields->failureReason;
            fields->failureReported = true;
            log::warn("AutoGD: no usable route was produced: {}", fields->failureReason);
            this->hideLoadingScreen();
            if (autogd::g_batchScan.active) {
                const bool solverRejectedFormat =
                    fields->failureReason.rfind("Unsupported level:", 0) == 0;
                this->finishBatchTest(
                    fields,
                    solverRejectedFormat ? "UNAVAILABLE" : "NO_ROUTE",
                    fields->failureReason
                );
            }
            this->updateStatusText();
            return;
        }

        if (status != autogd::GDsolverRoute::Status::Ready) return;

        if (!fields->replayStarted) {
            // Restore the saved layer state, then reset. The original state
            // can be "not started" because AutoGD launches before the first
            // player click, so explicitly start gameplay after the reset.
            autogd::releaseSearchFreeze(this);
            this->hideLoadingScreen();
            // A previous attempt or the play-button click can leave a stale
            // queued/held jump. Start every replay from a neutral input state.
            autogd::releaseReplayButtons(this);
            m_queuedButtons.clear();

            autogd::g_replayInputIndex = 0;
            autogd::g_replayTick = 0;
            PlayLayer::resetLevel();
            autogd::releaseReplayButtons(this);
            m_queuedButtons.clear();
            m_started = true;
            autogd::g_searchFreezeRequested = false;
            log::info("AutoGD: started gameplay for route playback");

            fields->replayStarted = true;
            autogd::g_replayActive = true;
            this->updateStatusText();
            return;
        }

        if (!m_player1->m_isDead && getCurrentPercent() >= 100.0f) {
            autogd::releaseReplayButtons(this);
            fields->replayCompleted = true;
            this->updateStatusText();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        // Geometry Dash calls destroyPlayer with its own anti-cheat spike as a
        // liveness check. It is not a real collision/death. Keep forwarding that
        // call to the original game function below, but do not fail the replay.
        if ((player == m_player1 || player == m_player2) && fields->replayStarted &&
            object != m_anticheatSpike) {
            fields->planFailedInGame = true;
            fields->replayStarted = false;
            autogd::releaseReplayButtons(this);

            const auto& edges = autogd::activeRouteEdges();
            const long long nextInputTick =
                autogd::g_replayInputIndex < edges.size()
                    ? edges[autogd::g_replayInputIndex].tick : -1;
            const auto position = player->getPosition();
            const std::string killer = object
                ? fmt::format(
                    "object id={} type={} uid={} at=({:.1f},{:.1f})",
                    object->m_objectID,
                    static_cast<int>(object->m_objectType),
                    object->m_uniqueID,
                    object->getPositionX(),
                    object->getPositionY()
                  )
                : "killer object unavailable";
            fields->failureReason = fmt::format(
                "Playback died at {:.1f}% tick={} player=({:.1f},{:.1f}) vy={:.2f} "
                "inputs={}/{} nextInput={} {}",
                getCurrentPercent(),
                autogd::g_replayTick,
                position.x,
                position.y,
                player->m_yVelocity,
                autogd::g_replayInputIndex,
                edges.size(),
                nextInputTick,
                killer
            );
            autogd::g_lastFailureReason = fields->failureReason;
            log::warn("AutoGD: {}", fields->failureReason);
        }

        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        auto* fields = m_fields.self();
        const bool restartPlan =
            fields->replayStarted &&
            autogd::activeRouteStatus() == autogd::GDsolverRoute::Status::Ready &&
            autogd::autoPlayEnabled() &&
            !fields->planFailedInGame;

        autogd::releaseReplayButtons(this);
        autogd::g_replayTick = 0;
        autogd::g_replayInputIndex = 0;

        PlayLayer::resetLevel();
        // Keep retry deterministic even when GD carried a queued press over reset.
        autogd::releaseReplayButtons(this);
        m_queuedButtons.clear();
        if (restartPlan) autogd::g_replayActive = true;
    }

    void onQuit() {
        auto* fields = m_fields.self();
        const bool expectedBatchTransition =
            autogd::g_batchScan.active && autogd::g_batchScan.transitionFrom == this;
        // Keep the freeze request across an automatic batch scene transition.
        autogd::releaseSearchFreeze(this, !expectedBatchTransition);
        this->hideLoadingScreen();

        if (autogd::g_batchScan.active && !expectedBatchTransition) {
            autogd::writeBatchRow("ABORTED", "User exited the level during the official scan",
                                  getCurrentPercent(), autogd::g_replayTick);
            autogd::g_batchScan.active = false;
            autogd::g_batchScan.advancePending = false;
            autogd::g_batchScan.transitionFrom = nullptr;
            if (autogd::g_batchScan.report.is_open())
                autogd::g_batchScan.report.close();
        }

        if (expectedBatchTransition) {
            log::info("AutoGD official scan: leaving current PlayLayer for {}",
                      autogd::currentBatchLevelLabel());
            autogd::g_batchScan.transitionFrom = nullptr;
        }

        autogd::releaseReplayButtons(this);

        // A scene-driven transition must never cancel the next level's solver:
        // the new PlayLayer may already have reached its first postUpdate.
        if (!expectedBatchTransition) {
            autogd::cancelActiveRouteAndReset();
        } else {
            log::info("AutoGD official scan: preserving next-level solver state");
        }
        autogd::g_replayTick = 0;
        autogd::g_replayInputIndex = 0;

        autogd::g_nativeOverlayPending = false;
        fields->searchStarted = false;
        fields->replayStarted = false;
        fields->replayCompleted = false;
        fields->planFailedInGame = false;
        fields->failureReported = false;
        PlayLayer::onQuit();
    }

private:
    void finishBatchTest(Fields* fields, const char* result, const std::string& details) {
        if (!autogd::g_batchScan.active || autogd::g_batchScan.advancePending) return;

        if (!fields) return;
        const float batchPercent = m_player1 ? getCurrentPercent() : 0.0f;
        autogd::writeBatchRow(result, details, batchPercent, autogd::g_replayTick);
        autogd::g_batchScan.advancePending = true;
        autogd::g_batchScan.advanceAt =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        this->hideLoadingScreen();

        autogd::releaseReplayButtons(this);

        log::info("AutoGD official scan: queued update-loop advance for {}",
                  autogd::currentBatchLevelLabel());
    }

    void advanceBatchScan() {
        if (!autogd::g_batchScan.active || !autogd::g_batchScan.advancePending) return;

        autogd::g_batchScan.advancePending = false;
        ++autogd::g_batchScan.index;

        autogd::cancelActiveRouteAndReset();
        autogd::g_replayActive = false;
        autogd::g_replayInjecting = false;
        autogd::g_replayButtonHeld = false;
        autogd::g_replayButtonHeld2 = false;
        autogd::g_replayInputIndex = 0;
        autogd::g_replayTick = 0;
        autogd::g_lastFailureReason.clear();

        // Tie the transition to this exact outgoing PlayLayer. The incoming scene
        // must not clear this marker before the old layer receives onQuit().
        autogd::g_batchScan.transitionFrom = this;
        log::info("AutoGD official scan: switching to {}",
                  autogd::currentBatchLevelLabel());
        autogd::launchBatchLevel();
    }

    void stopAutomation(Fields* fields) {
        if (p1::g_started && !p1::g_sessionOver && p1::g_cfg.dpSolve)
            p1::endSession("autoplay_disabled");
        autogd::releaseSearchFreeze(this);
        this->hideLoadingScreen();
        autogd::releaseReplayButtons(this);

        const auto status = autogd::activeRouteStatus();
        if (fields->searchStarted || fields->replayStarted ||
            status != autogd::GDsolverRoute::Status::Idle) {
            autogd::cancelActiveRouteAndReset();
        }

        autogd::g_replayTick = 0;
        autogd::g_replayInputIndex = 0;
        fields->searchStarted = false;
        fields->replayStarted = false;
        fields->replayCompleted = false;
        fields->planFailedInGame = false;
        fields->failureReported = false;
        fields->failureReason.clear();
        autogd::g_lastFailureReason.clear();
        this->updateStatusText();
    }

    void ensureStatusLabel() {
        auto* fields = m_fields.self();
        if (fields->status) return;

        auto* label = CCLabelBMFont::create(autogd::kVersion, "chatFont.fnt");
        if (!label) return;

        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        label->setAnchorPoint({0.0f, 1.0f});
        label->setScale(0.40f);
        label->setPosition({12.0f, winSize.height - 12.0f});
        label->setZOrder(10000);
        this->addChild(label);
        fields->status = label;
    }

    void showLoadingScreen(const char* headingText, const char* messageText) {
        auto* fields = m_fields.self();

        if (!fields->loadingScreen) {
            // Match GDsolver's working HUD placement: attach the overlay to the
            // PlayLayer's direct parent, not to PlayLayer and not to a guessed scene.
            // That parent is still visited when GDsolver suppresses PlayLayer::visit().
            auto* overlayParent = this->getParent();
            if (!overlayParent)
                overlayParent = CCDirector::sharedDirector()->getRunningScene();
            if (!overlayParent) {
                log::warn("AutoGD: cannot create search overlay (no scene parent)");
                return;
            }

            const auto winSize = CCDirector::sharedDirector()->getWinSize();
            constexpr int overlayBaseZ = 1 << 20;

            auto* background = CCLayerColor::create(
                ccColor4B{0, 0, 0, 255},
                winSize.width,
                winSize.height
            );
            if (!background) return;
            background->setPosition(CCPointZero);
            overlayParent->addChild(background, overlayBaseZ);
            fields->loadingScreen = background;

            auto makeLabel = [overlayParent](const char* text, const char* font,
                                float scale, CCPoint position, ccColor3B color,
                                const char* id) -> geode::Label* {
                auto* label = geode::Label::create(
                    std::string(text), geode::ZStringView(font)
                );
                if (!label) return nullptr;
                label->setAnchorPoint({0.5f, 0.5f});
                label->setScale(scale);
                label->setPosition(position);
                label->setColor(color);
                label->setID(id);
                // Like GDSolver's HUD, text is a direct child of the scene parent.
                overlayParent->addChild(label, (1 << 20) + 10);
                return label;
            };

            fields->loadingHeading = makeLabel(
                "AUTOGD", "bigFont.fnt", 0.82f,
                {winSize.width * 0.5f, winSize.height * 0.70f},
                ccColor3B{235, 242, 255}, "autogd-search-title"
            );
            fields->loadingMessage = makeLabel(
                "", "bigFont.fnt", 0.62f,
                {winSize.width * 0.5f, winSize.height * 0.60f},
                ccColor3B{255, 255, 255}, "autogd-search-heading"
            );
            fields->loadingSubtitle = makeLabel(
                "", "chatFont.fnt", 0.48f,
                {winSize.width * 0.5f, winSize.height * 0.535f},
                ccColor3B{155, 170, 192}, "autogd-search-subtitle"
            );

            // Keep each visual as a direct scene-parent child. This mirrors GDsolver's
            // overlay path and avoids a nested CCLayerColor visit chain during render skip.
            const float panelWidth = std::min(560.0f, std::max(220.0f, winSize.width - 48.0f));
            const float panelHeight = std::max(170.0f, std::min(220.0f, winSize.height * 0.30f));
            const float panelX = (winSize.width - panelWidth) * 0.5f;
            const float panelY = winSize.height * 0.13f;
            auto* panel = CCLayerColor::create(
                ccColor4B{12, 17, 27, 238}, panelWidth, panelHeight
            );
            if (!panel) return;
            panel->setPosition({panelX, panelY});
            panel->setID("autogd-search-panel");
            overlayParent->addChild(panel, overlayBaseZ + 1);
            fields->loadingPanel = panel;

            auto* accent = CCLayerColor::create(
                ccColor4B{64, 148, 255, 255}, panelWidth, 3.0f
            );
            if (accent) {
                accent->setPosition({panelX, panelY + panelHeight - 3.0f});
                overlayParent->addChild(accent, overlayBaseZ + 2);
                fields->loadingAccent = accent;
            }

            const float centerX = panelX + panelWidth * 0.5f;
            fields->loadingTimer = makeLabel(
                "SEARCH TIME: 0 SEC", "chatFont.fnt", 0.54f,
                {centerX, panelY + panelHeight - 23.0f},
                ccColor3B{205, 218, 238}, "autogd-search-time"
            );
            fields->loadingPhase = makeLabel(
                "ITERATION 0  |  STARTING", "chatFont.fnt", 0.48f,
                {centerX, panelY + panelHeight - 49.0f},
                ccColor3B{245, 248, 255}, "autogd-search-phase"
            );
            fields->loadingLevelLabel = makeLabel(
                "LEVEL VERIFIED 0.0%  |  X 0 / 0", "chatFont.fnt", 0.43f,
                {centerX, panelY + panelHeight - 77.0f},
                ccColor3B{150, 218, 180}, "autogd-level-progress-label"
            );
            fields->loadingSearchLabel = makeLabel(
                "SEARCH 0.0%  |  TICK 0 / 0", "chatFont.fnt", 0.43f,
                {centerX, panelY + panelHeight - 119.0f},
                ccColor3B{145, 190, 255}, "autogd-search-progress-label"
            );

            const float barWidth = panelWidth - 56.0f;
            const float barX = panelX + (panelWidth - barWidth) * 0.5f;
            auto* levelTrack = CCLayerColor::create(
                ccColor4B{38, 51, 65, 255}, barWidth, 7.0f
            );
            auto* levelFill = CCLayerColor::create(
                ccColor4B{75, 190, 132, 255}, 1.0f, 7.0f
            );
            auto* searchTrack = CCLayerColor::create(
                ccColor4B{38, 51, 65, 255}, barWidth, 7.0f
            );
            auto* searchFill = CCLayerColor::create(
                ccColor4B{75, 151, 255, 255}, 1.0f, 7.0f
            );
            if (levelTrack && levelFill && searchTrack && searchFill) {
                levelTrack->setPosition({barX, panelY + panelHeight - 95.0f});
                levelFill->setPosition({barX, panelY + panelHeight - 95.0f});
                searchTrack->setPosition({barX, panelY + panelHeight - 137.0f});
                searchFill->setPosition({barX, panelY + panelHeight - 137.0f});
                overlayParent->addChild(levelTrack, overlayBaseZ + 2);
                overlayParent->addChild(levelFill, overlayBaseZ + 3);
                overlayParent->addChild(searchTrack, overlayBaseZ + 2);
                overlayParent->addChild(searchFill, overlayBaseZ + 3);
                fields->loadingLevelTrack = levelTrack;
                fields->loadingLevelFill = levelFill;
                fields->loadingSearchTrack = searchTrack;
                fields->loadingSearchFill = searchFill;
            }

            fields->loadingProgress = makeLabel(
                "ACTIVE STATES: 0  |  ANCHOR: 0", "chatFont.fnt", 0.40f,
                {centerX, panelY + 15.0f},
                ccColor3B{150, 164, 184}, "autogd-search-details"
            );
        }

        fields->loadingScreenVisible = true;
        auto show = [](CCNode* node) {
            if (node) node->setVisible(true);
        };
        show(fields->loadingScreen);
        show(fields->loadingPanel);
        show(fields->loadingAccent);
        show(fields->loadingLevelTrack);
        show(fields->loadingLevelFill);
        show(fields->loadingSearchTrack);
        show(fields->loadingSearchFill);
        show(fields->loadingHeading);
        show(fields->loadingMessage);
        show(fields->loadingSubtitle);
        show(fields->loadingTimer);
        show(fields->loadingPhase);
        show(fields->loadingLevelLabel);
        show(fields->loadingSearchLabel);
        show(fields->loadingProgress);

        if (fields->loadingHeading) fields->loadingHeading->setString("AUTOGD");
        if (fields->loadingMessage) fields->loadingMessage->setString(headingText);
        if (fields->loadingSubtitle) fields->loadingSubtitle->setString(messageText);
        fields->lastLoadingRefresh = std::chrono::steady_clock::time_point{};
        fields->lastLoadingSecond = -1;
        if (fields->status) fields->status->setVisible(false);
    }

    void hideLoadingScreen() {
        auto* fields = m_fields.self();
        fields->loadingScreenVisible = false;
        auto hide = [](CCNode* node) {
            if (node) node->setVisible(false);
        };
        hide(fields->loadingScreen);
        hide(fields->loadingPanel);
        hide(fields->loadingAccent);
        hide(fields->loadingLevelTrack);
        hide(fields->loadingLevelFill);
        hide(fields->loadingSearchTrack);
        hide(fields->loadingSearchFill);
        hide(fields->loadingHeading);
        hide(fields->loadingMessage);
        hide(fields->loadingSubtitle);
        hide(fields->loadingTimer);
        hide(fields->loadingPhase);
        hide(fields->loadingLevelLabel);
        hide(fields->loadingSearchLabel);
        hide(fields->loadingProgress);
        if (fields->status)
            fields->status->setVisible(autogd::showStatusEnabled());
    }

    void updateSearchScreen(bool nativeSession) {
        auto* fields = m_fields.self();
        if (!fields->loadingScreenVisible || !fields->loadingTimer) return;

        const auto now = std::chrono::steady_clock::now();
        if (fields->lastLoadingRefresh.time_since_epoch().count() != 0 &&
            now - fields->lastLoadingRefresh < std::chrono::milliseconds(200))
            return;
        fields->lastLoadingRefresh = now;

        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - fields->searchStartedAt
        ).count();
        if (elapsed != fields->lastLoadingSecond) {
            fields->lastLoadingSecond = elapsed;
            fields->loadingTimer->setString(
                fmt::format("SEARCH TIME: {} SEC", elapsed).c_str()
            );
        }

        const bool useNative = nativeSession && p1::g_started && p1::g_cfg.dpSolve;
        const auto dpProgress = dpcore::progress();
        const float levelLength = PlayLayer::get() ? PlayLayer::get()->m_levelLength : 0.0f;

        double levelX = 0.0;
        double searchFraction = 0.0;
        long long tick = 0;
        long long tickFrom = 0;
        long long tickHorizon = 0;
        std::size_t activeStates = 0;
        int iteration = 0;
        long long anchorTick = 0;
        long long deepestTick = 0;
        std::string phase = "PREPARING SEARCH";

        if (useNative) {
            // These are the same two independent measures shown by GDSolver's own HUD:
            // verified progress along the level, and the current DP search's tick horizon.
            levelX = static_cast<double>(p1::g_hudVerifiedX);
            iteration = p1::g_hudIter;
            anchorTick = p1::g_hudAnchorT;
            deepestTick = p1::dpsolve::g_bestDeath;
            if (!p1::g_hudPhase.empty()) phase = p1::g_hudPhase;
            else if (dpProgress.running) phase = "SEARCHING";
            else if (p1::dpsolve::jobInFlight()) phase = "REPAIR / RE-ANCHOR";
            else phase = "VERIFYING ROUTE";

            if (dpProgress.running) {
                tick = dpProgress.tick;
                tickFrom = dpProgress.from;
                tickHorizon = dpProgress.horizon;
                activeStates = dpProgress.alive;
                const long long total = std::max<long long>(0, tickHorizon - tickFrom);
                if (total > 0) {
                    searchFraction = static_cast<double>(
                        std::max<long long>(0, tick - tickFrom)
                    ) / static_cast<double>(total);
                }
            }
        } else {
            if (autogd::g_usePlatformerRoute) {
            const auto routeProgress = autogd::g_platformerRoute.progress();
            levelX = routeProgress.x;
            tick = routeProgress.tick;
            tickFrom = routeProgress.from;
            tickHorizon = routeProgress.horizon;
            activeStates = routeProgress.alive;
            const long long total = std::max<long long>(0, tickHorizon - tickFrom);
            if (routeProgress.running && total > 0) {
                searchFraction = static_cast<double>(
                    std::max<long long>(0, tick - tickFrom)
                ) / static_cast<double>(total);
                phase = "PLATFORMER 2D SEARCH";
            } else if (autogd::activeRouteWatchdogTriggered()) {
                phase = "PLATFORMER WATCHDOG";
            } else {
                phase = "PREPARING / VERIFYING";
            }
        } else {
            const auto routeProgress = autogd::g_route.progress();
            levelX = routeProgress.x;
            tick = routeProgress.tick;
            tickFrom = routeProgress.from;
            tickHorizon = routeProgress.horizon;
            activeStates = routeProgress.alive;
            const long long total = std::max<long long>(0, tickHorizon - tickFrom);
            if (routeProgress.running && total > 0) {
                searchFraction = static_cast<double>(
                    std::max<long long>(0, tick - tickFrom)
                ) / static_cast<double>(total);
                phase = "SEARCHING";
            } else if (autogd::activeRouteWatchdogTriggered()) {
                phase = "SEARCH WATCHDOG";
            } else {
                phase = "PREPARING / VERIFYING";
            }
        }
        }

        const double safeLevelLength = std::max(0.0, static_cast<double>(levelLength));
        const double levelFraction = safeLevelLength > 1.0
            ? levelX / safeLevelLength : 0.0;
        const auto clampFraction = [](double value) {
            return std::max(0.0, std::min(1.0, value));
        };
        const double shownLevelFraction = clampFraction(levelFraction);
        const double shownSearchFraction = clampFraction(searchFraction);

        if (fields->loadingPhase) {
            fields->loadingPhase->setString(
                fmt::format("ITERATION {}  |  {}",
                            iteration, phase).c_str()
            );
        }
        if (fields->loadingLevelLabel) {
            fields->loadingLevelLabel->setString(
                fmt::format("{} {:5.1f}%  |  X {:.0f} / {:.0f}",
                            useNative ? "LEVEL VERIFIED" : "LEVEL REACHED",
                            shownLevelFraction * 100.0, levelX,
                            safeLevelLength).c_str()
            );
        }
        if (fields->loadingSearchLabel) {
            if (tickHorizon > tickFrom) {
                fields->loadingSearchLabel->setString(
                    fmt::format("SEARCH {:5.1f}%  |  TICK {} / {}",
                                shownSearchFraction * 100.0, tick, tickHorizon).c_str()
                );
            } else if (useNative && p1::dpsolve::jobInFlight()) {
                fields->loadingSearchLabel->setString(
                    fmt::format("REPAIR ROUND {}  |  ANCHOR {}",
                                p1::dpsolve::g_iter, anchorTick).c_str()
                );
            } else if (useNative) {
                fields->loadingSearchLabel->setString("VERIFYING ROUTE");
            } else {
                fields->loadingSearchLabel->setString("WAITING FOR SEARCH PROGRESS");
            }
        }
        if (fields->loadingProgress) {
            fields->loadingProgress->setString(
                fmt::format("ACTIVE STATES: {}  |  ANCHOR: {}  |  DEEPEST TICK: {}",
                            activeStates, anchorTick, deepestTick).c_str()
            );
        }

        if (fields->loadingLevelTrack && fields->loadingLevelFill) {
            fields->loadingLevelFill->setContentSize({
                fields->loadingLevelTrack->getContentSize().width *
                    static_cast<float>(shownLevelFraction),
                fields->loadingLevelTrack->getContentSize().height
            });
        }
        if (fields->loadingSearchTrack && fields->loadingSearchFill) {
            fields->loadingSearchFill->setContentSize({
                fields->loadingSearchTrack->getContentSize().width *
                    static_cast<float>(shownSearchFraction),
                fields->loadingSearchTrack->getContentSize().height
            });
        }
    }

    void updateNativeLoadingTimer() {
        this->updateSearchScreen(true);
    }

    void updateLoadingTimer() {
        this->updateSearchScreen(false);
    }

    void updateStatusText() {
        auto* fields = m_fields.self();
        if (!fields->status) return;

        if (autogd::g_isPlatformerLevel) {
            fields->status->setString("Platformer is being developed");
            fields->status->setVisible(true);
            return;
        }

        const bool enabled = autogd::autoPlayEnabled();
        const bool show = autogd::showStatusEnabled();
        fields->status->setVisible(show && !fields->loadingScreenVisible);
        if (!show || (++fields->statusCounter % 12) != 0) return;

        const auto solverStatus = autogd::activeRouteStatus();
        const char* state = "IDLE";
        if (!enabled) state = "OFF";
        else if (fields->replayCompleted) state = "COMPLETE";
        else if (fields->planFailedInGame) state = "FAILED";
        else if (fields->failureReported) state = "UNAVAILABLE";
        else if (autogd::g_batchScan.active && autogd::g_batchScan.advancePending)
            state = "SWITCHING";
        else if (!m_player1) state = "WAIT_PLAYER";
        else if (!m_objects) state = "WAIT_OBJECTS";
        else if (!autogd::g_batchScan.active && p1::g_started &&
                 p1::g_cfg.dpSolve && !p1::g_sessionOver) {
            if (p1::g_dpShowSolution) state = "PLAYING";
            else if (p1::dpsolve::jobInFlight()) state = "SEARCHING";
            else state = "VERIFYING";
        }
        else if (solverStatus == autogd::GDsolverRoute::Status::Searching)
            state = "SEARCHING";
        else if (solverStatus == autogd::GDsolverRoute::Status::Ready)
            state = fields->replayStarted ? "PLAYING" : "READY";
        else if (solverStatus == autogd::GDsolverRoute::Status::Idle &&
                 fields->searchStarted)
            state = "RECOVERING";

        std::string detail;
        if (fields->failureReported || fields->planFailedInGame)
            detail = autogd::wrapStatusText(fields->failureReason, 42);

        const auto batchPrefix = autogd::g_batchScan.active
            ? fmt::format("SCAN {}/{} {} | ",
                autogd::g_batchScan.index + 1,
                autogd::kOfficialLevelCount,
                autogd::kOfficialLevels[autogd::g_batchScan.index].name)
            : std::string{};
        fields->status->setString(fmt::format(
            "{}{}: {} | {}{}",
            batchPrefix,
            autogd::kVersion,
            enabled ? "ON" : "OFF",
            state,
            detail.empty() ? "" : fmt::format("\n{}", detail)
        ).c_str());
    }
};
