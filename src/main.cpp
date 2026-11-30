#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/FLAlertLayer.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/modify/OptionsLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/ui/Popup.hpp>

#include "GDsolverRoute.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

using namespace geode::prelude;

namespace autogd {

constexpr char const* kVersion = "0.9.20-test";

GDsolverRoute g_route;

bool g_replayActive = false;
bool g_replayInjecting = false;
bool g_replayButtonHeld = false;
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
PlayLayer* g_searchFreezeLayer = nullptr;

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

    g_route.cancelAndReset();
    g_replayActive = false;
    g_replayInjecting = false;
    g_replayButtonHeld = false;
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

bool isHazard(GameObjectType type) {
    return type == GameObjectType::Hazard ||
        type == GameObjectType::AnimatedHazard;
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

bool buildStaticCubeLevelCsv(
    CCArray* objects,
    std::string& csv,
    std::string& triggerCsv,
    std::string& objectGroups,
    std::string& reason
) {
    if (!objects) {
        reason = "Level object list is unavailable";
        return false;
    }

    auto* activeLayer = PlayLayer::get();
    GameObject* antiCheatSpike = activeLayer ? activeLayer->m_anticheatSpike : nullptr;

    std::ostringstream out;
    std::ostringstream triggers;
    std::ostringstream groups;
    out << std::setprecision(9);
    triggers << std::setprecision(9);
    groups << "uid,groups\n";
    out << "id,type,cx,cy,w,h,groups,uid,radius,rot,sy0,sy1,shz,sdir,sup,w0,h0\n";
    triggers
        << "uid,id,cx,cy,w,h,target,center,touch,spawn,dur,ox,oy,ease,erate,lockx,locky,"
           "grav,gravmod,deg,ord,chan,sord,sordd,t360,lockrot\n";

    std::size_t written = 0;
    std::size_t groupedObjects = 0;
    std::size_t moveTriggers = 0;
    std::size_t ignoredSmallToBigEnterEffects = 0;
    std::size_t ignoredOtherEnterEffects = 0;
    for (auto* object : CCArrayExt<GameObject*>(objects)) {
        if (!object || object == antiCheatSpike) continue;

        const int type = static_cast<int>(object->m_objectType);
        const int objectId = object->m_objectID;

        // GDsolver reads group membership from objgroups.txt, not from the
        // geometry CSV's legacy "groups" column. Keep every membership (up to
        // the engine's ten-group limit) so Move (901) can place its targets.
        if (object->m_groupCount > 0 && object->m_groups) {
            groups << object->m_uniqueID;
            const int count = std::min(static_cast<int>(object->m_groupCount), 10);
            for (int i = 0; i < count; ++i)
                groups << " " << static_cast<int>((*object->m_groups)[i]);
            groups << "\n";
            ++groupedObjects;
        }

        // Export ordinary Move triggers to GDsolver's native trigger model.
        // Move-To, camera-locked and Spawn-triggered Moves need extra semantics
        // or metadata not included in this adapter, so reject them explicitly
        // rather than silently treating their targets as stationary.
        if (type == 20 && objectId == 901) {
            auto* move = geode::cast::typeinfo_cast<EffectGameObject*>(object);
            if (!move) {
                reason = "Move Trigger ID 901 has no EffectGameObject data";
                return false;
            }
            if (move->m_targetGroupID <= 0) continue;
            if (move->m_isSpawnTriggered) {
                reason = fmt::format(
                    "Spawn-triggered Move ID 901 (uid {}) is not supported yet",
                    object->m_uniqueID
                );
                return false;
            }
            if (move->m_useMoveTarget) {
                reason = fmt::format(
                    "Move-To ID 901 (uid {}) needs target-position metadata",
                    object->m_uniqueID
                );
                return false;
            }
            if (move->m_lockToCameraX || move->m_lockToCameraY) {
                reason = fmt::format(
                    "Camera-locked Move ID 901 (uid {}) is not supported yet",
                    object->m_uniqueID
                );
                return false;
            }
            if (std::fabs(move->m_moveModX - 1.0f) > 0.0001f ||
                std::fabs(move->m_moveModY - 1.0f) > 0.0001f) {
                reason = fmt::format(
                    "Move ID 901 (uid {}) has custom player/camera step multipliers",
                    object->m_uniqueID
                );
                return false;
            }
            const auto triggerRect = object->getObjectRect();
            triggers
                << object->m_uniqueID << ','
                << objectId << ','
                << (triggerRect.origin.x + triggerRect.size.width * 0.5f) << ','
                << (triggerRect.origin.y + triggerRect.size.height * 0.5f) << ','
                << triggerRect.size.width << ','
                << triggerRect.size.height << ','
                << move->m_targetGroupID << ','
                << move->m_centerGroupID << ','
                << (move->m_isTouchTriggered ? 1 : 0) << ','
                << (move->m_isSpawnTriggered ? 1 : 0) << ','
                << move->m_duration << ','
                << move->m_moveOffset.x << ','
                << move->m_moveOffset.y << ','
                << static_cast<int>(move->m_easingType) << ','
                << move->m_easingRate << ','
                << (move->m_lockToPlayerX ? 1 : 0) << ','
                << (move->m_lockToPlayerY ? 1 : 0) << ','
                << move->m_gravityValue << ','
                << move->m_gravityMod << ','
                << move->m_rotationDegrees << ','
                << move->m_ordValue << ','
                << move->m_channelValue << ','
                << move->m_spawnOrder << ','
                << (move->m_spawnOrdered ? 1 : 0) << ','
                << move->m_times360 << ','
                << (move->m_lockObjectRotation ? 1 : 0) << '\n';
            ++moveTriggers;
            continue;
        }

        // Explicitly ignore ID 27: GD names it SmallToBigEnterEffect. It
        // selects a visual enter/exit transition and has no collision/physics
        // effect, so it must not make an otherwise solvable level unavailable.
        if (type == 20 && objectId == 27) {
            ++ignoredSmallToBigEnterEffects;
            continue;
        }

        // The remaining enter-effect variants (IDs 22-28 and 55-59) are also
        // visual-only channel settings, not gameplay modifiers.
        if (type == 20 && isEnterEffectTriggerId(objectId)) {
            ++ignoredOtherEnterEffects;
            continue;
        }

        // Color-only triggers and harmless decorative objects do not affect
        // route reachability.
        if (type == 7 || type == 22 || type == 31 ||
            (type == 20 && isVisualOnlyTriggerId(objectId))) {
            continue;
        }

        const bool solid = type == 0;
        const bool hazard = type == 2 || type == 47;
        const bool oneWayPlatform = type == 21;
        const bool slope = type == 25;
        const bool speedPortal = type == 20 && isSpeedModifierId(objectId);

        const bool supportedPortal =
            type == 3 || type == 4 || type == 5 || type == 6 ||
            type == 16 || type == 17 || type == 18 || type == 19 ||
            type == 23 || type == 24 || type == 26 || type == 27 ||
            type == 33 || type == 41;
        const bool supportedPad =
            type == 8 || type == 9 || type == 10 || type == 34 || type == 44;
        const bool supportedOrb =
            type == 11 || type == 12 || type == 13 || type == 29 ||
            type == 32 || type == 35 || type == 37 || type == 38 || type == 43;

        if (!solid && !hazard && !oneWayPlatform && !slope &&
            !supportedPortal && !supportedPad && !supportedOrb && !speedPortal) {
            if (type == 20) {
                reason = fmt::format(
                    "AutoGD {}: Unsupported trigger/modifier ID {} (object type {})",
                    kVersion, objectId, type
                );
            } else if ((type == 14 || type == 15) &&
                       (objectId == 45 || objectId == 46)) {
                reason = fmt::format(
                    "Mirror portal ID {} (object type {}) is not modelled by the pinned GDsolver core",
                    objectId, type
                );
            } else if (type == 28 || type == 46) {
                reason = fmt::format(
                    "Teleport object ID {} needs extra destination data",
                    objectId
                );
            } else if (type == 42) {
                reason = fmt::format(
                    "Gravity-toggle portal ID {} is not enabled in this build",
                    objectId
                );
            } else {
                reason = fmt::format(
                    "Unsupported object type {} (ID {})",
                    type, objectId
                );
            }
            return false;
        }

        if (object->m_isDisabled) {
            reason = fmt::format(
                "Initially disabled object type {} (ID {}) needs toggle data",
                type, objectId
            );
            return false;
        }

        const auto rect = object->getObjectRect();
        double sy0 = 0.0;
        double sy1 = 0.0;
        int slopeHazard = 0;
        int slopeDirection = 0;
        int slopeUphill = 0;
        if (slope) {
            sy0 = object->slopeYPos(rect.origin.x);
            sy1 = object->slopeYPos(rect.origin.x + rect.size.width);
            slopeHazard = object->m_slopeIsHazard ? 1 : 0;
            slopeDirection = object->m_slopeDirection;
            slopeUphill = object->m_slopeUphill ? 1 : 0;
        }

        // Keep Geometry Dash's original type; the native parser maps portals,
        // pads, orbs, one-way platforms, slopes and hazards from these values.
        out << objectId << ','
            << type << ','
            << (rect.origin.x + rect.size.width * 0.5f) << ','
            << (rect.origin.y + rect.size.height * 0.5f) << ','
            << std::fabs(rect.size.width) << ','
            << std::fabs(rect.size.height) << ','
            << 0 << ','
            << object->m_uniqueID << ','
            << object->m_objectRadius << ','
            << object->getRotation() << ','
            << sy0 << ','
            << sy1 << ','
            << slopeHazard << ','
            << slopeDirection << ','
            << slopeUphill << ','
            << object->m_width << ','
            << object->m_height << '\n';
        ++written;
    }

    if (moveTriggers > 0 || groupedObjects > 0) {
        log::info(
            "AutoGD {}: exported {} ordinary Move trigger(s) and {} grouped object(s)",
            kVersion, moveTriggers, groupedObjects
        );
    }
    if (ignoredSmallToBigEnterEffects > 0) {
        log::info(
            "AutoGD {}: skipped {} SmallToBig enter-effect trigger(s) (type 20, ID 27)",
            kVersion,
            ignoredSmallToBigEnterEffects
        );
    }
    if (ignoredOtherEnterEffects > 0) {
        log::info(
            "AutoGD {}: skipped {} other visual enter-effect trigger(s)",
            kVersion,
            ignoredOtherEnterEffects
        );
    }

    if (written == 0) {
        reason = "No supported level geometry was found";
        return false;
    }

    csv = out.str();
    triggerCsv = triggers.str();
    objectGroups = groups.str();
    const auto stats = dpcore::statsFromCsv(csv);
    if (!stats.ok || !stats.unsupported.empty()) {
        reason = stats.unsupported.empty()
            ? "The level data could not be parsed"
            : stats.unsupported;
        return false;
    }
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

            const auto solverStatus = autogd::g_route.status();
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
                autogd::g_replayActive = false;
                if (autogd::g_replayButtonHeld) {
                    this->handleButton(false, 1, true);
                    autogd::g_replayButtonHeld = false;
                }
            } else {
                const auto& edges = autogd::g_route.edges();
                while (autogd::g_replayInputIndex < edges.size() &&
                       edges[autogd::g_replayInputIndex].tick <= autogd::g_replayTick) {
                    const bool down = edges[autogd::g_replayInputIndex].down;
                    // Mark only our own button calls so the input guard below does not
                    // discard the solver's planned edges.
                    autogd::g_replayInjecting = true;
                    this->handleButton(down, 1, true);
                    autogd::g_replayInjecting = false;
                    autogd::g_replayButtonHeld = down;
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
            "AutoGD 0.9.20 TEST | Official-level diagnostics",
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

        const auto status = autogd::g_route.status();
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
            autogd::g_route.edges().size(),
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
    struct Fields {
        Ref<CCLabelBMFont> status;
        Ref<CCLayerColor> loadingScreen;
        Ref<CCLabelBMFont> loadingHeading;
        Ref<CCLabelBMFont> loadingMessage;
        Ref<CCLabelBMFont> loadingTimer;
        Ref<CCLabelBMFont> loadingProgress;
        bool loadingScreenVisible = false;
        std::chrono::steady_clock::time_point searchStartedAt{};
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

        autogd::g_route.joinIfFinished();
        auto status = autogd::g_route.status();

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

            if (m_isPlatformer || m_player1->m_isShip || m_player1->m_isBird ||
                m_player1->m_isBall || m_player1->m_isDart ||
                m_player1->m_isRobot || m_player1->m_isSpider ||
                m_player1->m_isSwing) {
                fields->failureReason = "This mode is not supported yet";
                autogd::g_lastFailureReason = fields->failureReason;
                fields->failureReported = true;
                this->hideLoadingScreen();
                this->updateStatusText();
                return;
            }

            std::string csv;
            std::string triggerCsv;
            std::string objectGroups;
            std::string reason;
            if (!autogd::buildStaticCubeLevelCsv(
                    m_objects, csv, triggerCsv, objectGroups, reason)) {
                fields->failureReason = reason;
                autogd::g_lastFailureReason = reason;
                fields->failureReported = true;
                log::warn("AutoGD: level route unavailable: {}", reason);
                this->hideLoadingScreen();
                this->updateStatusText();
                return;
            }

            autogd::g_lastFailureReason.clear();
            const std::string startArg =
                "0,-1.29825,105,0,0,1,0,0,0,0,0,0,0,0,0.9";
            const auto outputPath = (Mod::get()->getPersistentDir() /
                "autogd-route-plan.txt").string();
            const auto triggersPath = (Mod::get()->getPersistentDir() /
                "autogd-triggers.txt").string();
            const auto groupsPath = (Mod::get()->getPersistentDir() /
                "autogd-objgroups.txt").string();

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

            if (!autogd::g_route.start(
                    csv, triggerCsv, objectGroups,
                    outputPath, triggersPath, groupsPath, startArg)) {
                autogd::releaseSearchFreeze(this);
                fields->failureReason = fmt::format(
                    "Could not start route search (solver status {})",
                    static_cast<int>(autogd::g_route.status())
                );
                autogd::g_lastFailureReason = fields->failureReason;
                fields->failureReported = true;
                this->hideLoadingScreen();
                this->updateStatusText();
                return;
            }

            fields->searchStarted = true;
            autogd::g_searchFreezeRequested = true;
            log::info("AutoGD: {} GDsolver worker started",
                      autogd::g_batchScan.active
                          ? autogd::currentBatchLevelLabel()
                          : "single-level run");
            this->updateStatusText();
            return;
        }

        if (status == autogd::GDsolverRoute::Status::Searching) {
            autogd::g_searchFreezeRequested = true;
            this->updateLoadingTimer();
            this->updateStatusText();
            return;
        }

        if (status == autogd::GDsolverRoute::Status::Failed) {
            if (!autogd::g_batchScan.active)
                autogd::releaseSearchFreeze(this);
            fields->failureReason = autogd::g_route.error();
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
            autogd::g_replayActive = false;
            this->handleButton(false, 1, true);
            autogd::g_replayButtonHeld = false;
            m_queuedButtons.clear();

            autogd::g_replayInputIndex = 0;
            autogd::g_replayTick = 0;
            PlayLayer::resetLevel();
            this->handleButton(false, 1, true);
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
            autogd::g_replayActive = false;
            if (autogd::g_replayButtonHeld) {
                this->handleButton(false, 1, true);
                autogd::g_replayButtonHeld = false;
            }
            fields->replayCompleted = true;
            this->updateStatusText();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        // Geometry Dash calls destroyPlayer with its own anti-cheat spike as a
        // liveness check. It is not a real collision/death. Keep forwarding that
        // call to the original game function below, but do not fail the replay.
        if (player == m_player1 && fields->replayStarted &&
            object != m_anticheatSpike) {
            fields->planFailedInGame = true;
            fields->replayStarted = false;
            autogd::g_replayActive = false;

            if (autogd::g_replayButtonHeld) {
                this->handleButton(false, 1, true);
                autogd::g_replayButtonHeld = false;
            }

            const auto& edges = autogd::g_route.edges();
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
            autogd::g_route.status() == autogd::GDsolverRoute::Status::Ready &&
            autogd::autoPlayEnabled() &&
            !fields->planFailedInGame;

        autogd::g_replayActive = false;
        if (autogd::g_replayButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_replayButtonHeld = false;
        }
        autogd::g_replayTick = 0;
        autogd::g_replayInputIndex = 0;

        PlayLayer::resetLevel();
        // Keep retry deterministic even when GD carried a queued press over reset.
        this->handleButton(false, 1, true);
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

        autogd::g_replayActive = false;
        if (autogd::g_replayButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_replayButtonHeld = false;
        }

        // A scene-driven transition must never cancel the next level's solver:
        // the new PlayLayer may already have reached its first postUpdate.
        if (!expectedBatchTransition) {
            autogd::g_route.cancelAndReset();
        } else {
            log::info("AutoGD official scan: preserving next-level solver state");
        }
        autogd::g_replayTick = 0;
        autogd::g_replayInputIndex = 0;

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

        autogd::g_replayActive = false;
        if (autogd::g_replayButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_replayButtonHeld = false;
        }

        log::info("AutoGD official scan: queued update-loop advance for {}",
                  autogd::currentBatchLevelLabel());
    }

    void advanceBatchScan() {
        if (!autogd::g_batchScan.active || !autogd::g_batchScan.advancePending) return;

        autogd::g_batchScan.advancePending = false;
        ++autogd::g_batchScan.index;

        autogd::g_route.cancelAndReset();
        autogd::g_replayActive = false;
        autogd::g_replayInjecting = false;
        autogd::g_replayButtonHeld = false;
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
        autogd::releaseSearchFreeze(this);
        this->hideLoadingScreen();
        autogd::g_replayActive = false;
        if (autogd::g_replayButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_replayButtonHeld = false;
        }

        const auto status = autogd::g_route.status();
        if (fields->searchStarted || fields->replayStarted ||
            status != autogd::GDsolverRoute::Status::Idle) {
            autogd::g_route.cancelAndReset();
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

        auto* label = CCLabelBMFont::create("AutoGD 0.9.20-test: ON", "chatFont.fnt");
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
            const auto winSize = CCDirector::sharedDirector()->getWinSize();
            auto* background = CCLayerColor::create(
                ccColor4B{0, 0, 0, 255},
                winSize.width,
                winSize.height
            );
            if (!background) return;

            background->setPosition(CCPointZero);
            this->addChild(background, 100000);
            fields->loadingScreen = background;

            auto* heading = CCLabelBMFont::create("AUTOGD", "bigFont.fnt");
            auto* message = CCLabelBMFont::create("", "bigFont.fnt");
            auto* timer = CCLabelBMFont::create("SEARCH TIME: 0 SEC", "chatFont.fnt");
            auto* progress = CCLabelBMFont::create("TICKS: 0 | ACTIVE STATES: 0", "chatFont.fnt");
            if (heading) {
                heading->setAnchorPoint({0.5f, 0.5f});
                heading->setScale(0.95f);
                heading->setPosition({winSize.width * 0.5f, winSize.height * 0.62f});
                background->addChild(heading, 1);
                fields->loadingHeading = heading;
            }
            if (message) {
                message->setAnchorPoint({0.5f, 0.5f});
                message->setScale(0.62f);
                message->setPosition({winSize.width * 0.5f, winSize.height * 0.49f});
                background->addChild(message, 1);
                fields->loadingMessage = message;
            }
            if (timer) {
                timer->setAnchorPoint({0.5f, 0.5f});
                timer->setScale(0.72f);
                timer->setPosition({winSize.width * 0.5f, winSize.height * 0.40f});
                background->addChild(timer, 1);
                fields->loadingTimer = timer;
            }
            if (progress) {
                progress->setAnchorPoint({0.5f, 0.5f});
                progress->setScale(0.52f);
                progress->setPosition({winSize.width * 0.5f, winSize.height * 0.31f});
                background->addChild(progress, 1);
                fields->loadingProgress = progress;
            }
        }

        fields->loadingScreenVisible = true;
        if (fields->loadingScreen) fields->loadingScreen->setVisible(true);
        if (fields->loadingHeading)
            fields->loadingHeading->setString(headingText);
        if (fields->loadingMessage)
            fields->loadingMessage->setString(messageText);
        if (fields->loadingTimer)
            fields->loadingTimer->setString("SEARCH TIME: 0 SEC");
        if (fields->status) fields->status->setVisible(false);
    }

    void hideLoadingScreen() {
        auto* fields = m_fields.self();
        fields->loadingScreenVisible = false;
        if (fields->loadingScreen) fields->loadingScreen->setVisible(false);
        if (fields->status)
            fields->status->setVisible(autogd::showStatusEnabled());
    }

    void updateLoadingTimer() {
        auto* fields = m_fields.self();
        if (!fields->loadingScreenVisible || !fields->loadingTimer) return;

        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - fields->searchStartedAt
        ).count();
        if (elapsed == fields->lastLoadingSecond) return;

        fields->lastLoadingSecond = elapsed;
        fields->loadingTimer->setString(
            fmt::format("SEARCH TIME: {} SEC", elapsed).c_str()
        );

        const auto progress = autogd::g_route.progress();
        if (fields->loadingProgress) {
            if (progress.running) {
                const auto ticksDone = std::max<long long>(0, progress.tick - progress.from);
                const auto ticksTotal = std::max<long long>(0, progress.horizon - progress.from);
                fields->loadingProgress->setString(
                    ticksTotal > 0
                        ? fmt::format("TICKS: {} / {} | ACTIVE STATES: {}",
                                      ticksDone, ticksTotal, progress.alive).c_str()
                        : fmt::format("TICK: {} | ACTIVE STATES: {}",
                                      progress.tick, progress.alive).c_str()
                );
            } else {
                fields->loadingProgress->setString("STARTING SOLVER...");
            }
        }
    }

    void updateStatusText() {
        auto* fields = m_fields.self();
        if (!fields->status) return;

        const bool enabled = autogd::autoPlayEnabled();
        const bool show = autogd::showStatusEnabled();
        fields->status->setVisible(show && !fields->loadingScreenVisible);
        if (!show || (++fields->statusCounter % 12) != 0) return;

        const auto solverStatus = autogd::g_route.status();
        const char* state = "IDLE";
        if (!enabled) state = "OFF";
        else if (fields->replayCompleted) state = "COMPLETE";
        else if (fields->planFailedInGame) state = "FAILED";
        else if (fields->failureReported) state = "UNAVAILABLE";
        else if (autogd::g_batchScan.active && autogd::g_batchScan.advancePending)
            state = "SWITCHING";
        else if (!m_player1) state = "WAIT_PLAYER";
        else if (!m_objects) state = "WAIT_OBJECTS";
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
            "{}AutoGD {}: {} | {}{}",
            batchPrefix,
            autogd::kVersion,
            enabled ? "ON" : "OFF",
            state,
            detail.empty() ? "" : fmt::format("\n{}", detail)
        ).c_str());
    }
};
