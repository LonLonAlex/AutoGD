#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/modify/OptionsLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/ui/Popup.hpp>

#include "NeuralPolicy.hpp"
#include "GDsolverRoute.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace autogd {

NeuroEvolutionPolicy g_policy;
TimingOptimizer g_timing;
GDsolverRoute g_dpRoute;
bool g_policyLoaded = false;

// GDsolver replays its plan at the game's own 240 Hz processCommands boundary,
// not from render-frame callbacks. This preserves edge timing at 60/120/240 FPS.
bool g_dpReplayActive = false;
bool g_dpButtonHeld = false;
std::size_t g_dpInputIndex = 0;
long long g_dpTick = 0;

constexpr float DetectionDistance = 420.0f;
constexpr float ObservationDistance = 1800.0f;
constexpr float FallbackJumpDistance = 68.0f;
constexpr int ObservationIntervalFrames = 2;

void ensurePolicyLoaded() {
    if (g_policyLoaded) return;
    const bool dpEnabled = Mod::get()->getSavedValue<bool>("learn-from-attempts", true);
    const bool policyLoaded = dpEnabled ? false : g_policy.load();
    const bool timingRestored = g_timing.load();
    g_policyLoaded = true;
    log::info(
        "AutoGD: GDsolver DP {} ; NEAT fallback {} ; timing calibration {} ({} patterns)",
        dpEnabled ? "selected" : "disabled",
        policyLoaded ? "ready" : "not loaded",
        timingRestored ? "restored" : "new",
        g_timing.patternCount()
    );
}

bool autoPlayEnabled() {
    return Mod::get()->getSavedValue<bool>("auto-play", true);
}

bool learningEnabled() {
    return Mod::get()->getSavedValue<bool>("learn-from-attempts", true);
}

bool dpRouteEnabled() { return Mod::get()->getSavedValue<bool>("learn-from-attempts", true); }

bool showStatusEnabled() {
    return Mod::get()->getSavedValue<bool>("show-status", true);
}

bool isHazard(GameObjectType type) {
    return type == GameObjectType::Hazard ||
        type == GameObjectType::AnimatedHazard;
}

// The observation is built from gameplay objects, not a short list of object IDs.
// It includes collision geometry and interactive objects that can change movement.
bool isVisibleGameplayObject(GameObjectType type) {
    switch (type) {
        case GameObjectType::Solid:
        case GameObjectType::Hazard:
        case GameObjectType::AnimatedHazard:
        case GameObjectType::Slope:
        case GameObjectType::YellowJumpPad:
        case GameObjectType::PinkJumpPad:
        case GameObjectType::GravityPad:
        case GameObjectType::RedJumpPad:
        case GameObjectType::SpiderPad:
        case GameObjectType::YellowJumpRing:
        case GameObjectType::PinkJumpRing:
        case GameObjectType::GravityRing:
        case GameObjectType::GreenRing:
        case GameObjectType::DropRing:
        case GameObjectType::RedJumpRing:
        case GameObjectType::DashRing:
        case GameObjectType::GravityDashRing:
        case GameObjectType::SpiderOrb:
        case GameObjectType::InverseGravityPortal:
        case GameObjectType::NormalGravityPortal:
        case GameObjectType::GravityTogglePortal:
        case GameObjectType::CubePortal:
        case GameObjectType::ShipPortal:
        case GameObjectType::BallPortal:
        case GameObjectType::UfoPortal:
        case GameObjectType::WavePortal:
        case GameObjectType::RobotPortal:
        case GameObjectType::SpiderPortal:
        case GameObjectType::SwingPortal:
        case GameObjectType::DualPortal:
        case GameObjectType::SoloPortal:
        case GameObjectType::RegularSizePortal:
        case GameObjectType::MiniSizePortal:
        case GameObjectType::TeleportPortal:
        case GameObjectType::TeleportOrb:
            return true;
        default:
            return false;
    }
}

struct ObservedObject {
    GameObject* object = nullptr;
    CCRect rect{};
    float distance = 0.0f;
};

State observeLevel(
    PlayerObject* player,
    const std::vector<GameObject*>& objects,
    float nearestHazardDistance,
    const std::array<float, ActionHistoryFeatureCount>& history
) {
    State state{};

    // Player context: position, movement, contact/gravity state and gamemode.
    state[0] = std::clamp(player->getPositionY() / 360.0f, -2.0f, 2.0f);
    state[1] = std::clamp(static_cast<float>(player->m_yVelocity) / 30.0f, -2.0f, 2.0f);
    state[2] = std::clamp(static_cast<float>(player->m_playerSpeed) / 2.0f, 0.0f, 2.0f);
    state[3] = player->m_isOnGround ? 1.0f : 0.0f;
    state[4] = player->m_isUpsideDown ? 1.0f : 0.0f;
    state[5] = player->m_isDashing ? 1.0f : 0.0f;
    state[6] = player->m_isOnSlope ? 1.0f : 0.0f;
    state[7] = nearestHazardDistance < DetectionDistance
        ? std::clamp(nearestHazardDistance / DetectionDistance, 0.0f, 2.0f)
        : 2.0f;

    const bool nonCubeMode = player->m_isShip || player->m_isBird ||
        player->m_isBall || player->m_isDart || player->m_isRobot ||
        player->m_isSpider || player->m_isSwing;
    state[8] = nonCubeMode ? 0.0f : 1.0f;
    state[9] = player->m_isShip ? 1.0f : 0.0f;
    state[10] = player->m_isBird ? 1.0f : 0.0f;
    state[11] = player->m_isBall ? 1.0f : 0.0f;
    state[12] = player->m_isDart ? 1.0f : 0.0f;
    state[13] = player->m_isRobot ? 1.0f : 0.0f;
    state[14] = player->m_isSpider ? 1.0f : 0.0f;
    state[15] = player->m_isSwing ? 1.0f : 0.0f;

    // Recent actions are an explicit temporal context, not a replacement for
    // the unlimited saved experience archive.
    std::copy(
        history.begin(),
        history.end(),
        state.begin() + GlobalFeatureCount
    );

    if (objects.empty()) return state;

    const auto playerRect = player->getObjectRect();
    std::array<ObservedObject, ObservationObjectCount> visible{};
    std::size_t count = 0;

    // The object cache is already sorted by X. Binary-search the first
    // object near the player, then inspect only the next 24 visible objects.
    const float firstVisibleX = playerRect.getMaxX() - 24.0f;
    auto first = std::lower_bound(
        objects.begin(), objects.end(), firstVisibleX,
        [](GameObject* object, float x) {
            return object->getObjectRect().getMinX() < x;
        }
    );
    for (auto it = first; it != objects.end(); ++it) {
        auto* object = *it;
        if (!object) continue;
        const auto rect = object->getObjectRect();
        const float distance = rect.getMinX() - playerRect.getMaxX();
        if (distance > ObservationDistance) break;
        if (count == ObservationObjectCount) break;
        visible[count++] = {object, rect, distance};
    }
    constexpr float DegreesToRadians = 0.01745329251994329577f;

    for (std::size_t i = 0; i < count; ++i) {
        const auto& item = visible[i];
        const auto base =
            GlobalFeatureCount + ActionHistoryFeatureCount + i * FeaturesPerObject;
        const float rotation = item.object->getRotation() * DegreesToRadians;
        const float objectCenterY = item.rect.origin.y + item.rect.size.height * 0.5f;
        const auto type = item.object->m_objectType;
        const float objectId = static_cast<float>(std::max(item.object->m_objectID, 0));

        const bool isPadOrRing =
            type == GameObjectType::YellowJumpPad ||
            type == GameObjectType::PinkJumpPad ||
            type == GameObjectType::GravityPad ||
            type == GameObjectType::RedJumpPad ||
            type == GameObjectType::SpiderPad ||
            type == GameObjectType::YellowJumpRing ||
            type == GameObjectType::PinkJumpRing ||
            type == GameObjectType::GravityRing ||
            type == GameObjectType::GreenRing ||
            type == GameObjectType::DropRing ||
            type == GameObjectType::RedJumpRing ||
            type == GameObjectType::DashRing ||
            type == GameObjectType::GravityDashRing ||
            type == GameObjectType::SpiderOrb ||
            type == GameObjectType::TeleportOrb;
        const bool isPortal =
            type == GameObjectType::InverseGravityPortal ||
            type == GameObjectType::NormalGravityPortal ||
            type == GameObjectType::GravityTogglePortal ||
            type == GameObjectType::CubePortal ||
            type == GameObjectType::ShipPortal ||
            type == GameObjectType::BallPortal ||
            type == GameObjectType::UfoPortal ||
            type == GameObjectType::WavePortal ||
            type == GameObjectType::RobotPortal ||
            type == GameObjectType::SpiderPortal ||
            type == GameObjectType::SwingPortal ||
            type == GameObjectType::DualPortal ||
            type == GameObjectType::SoloPortal ||
            type == GameObjectType::RegularSizePortal ||
            type == GameObjectType::MiniSizePortal ||
            type == GameObjectType::TeleportPortal;

        state[base + 0] = std::clamp(item.distance / ObservationDistance, -1.0f, 2.0f);
        state[base + 1] = std::clamp(
            (objectCenterY - player->getPositionY()) / 240.0f,
            -2.0f,
            2.0f
        );
        state[base + 2] = std::clamp(std::abs(item.rect.size.width) / 100.0f, 0.0f, 3.0f);
        state[base + 3] = std::clamp(std::abs(item.rect.size.height) / 100.0f, 0.0f, 3.0f);
        state[base + 4] = std::sin(rotation);
        state[base + 5] = std::cos(rotation);
        state[base + 6] = std::clamp(objectId / 5000.0f, 0.0f, 3.0f);
        state[base + 7] = isHazard(type) ? 1.0f : 0.0f;
        state[base + 8] = type == GameObjectType::Solid ? 1.0f : 0.0f;
        state[base + 9] = type == GameObjectType::Slope ? 1.0f : 0.0f;
        state[base + 10] = isPadOrRing ? 1.0f : 0.0f;
        state[base + 11] = isPortal ? 1.0f : 0.0f;
    }

    return state;
}

std::uint64_t levelFingerprint(const std::vector<GameObject*>& objects) {
    // m_objects is the game's already-decoded object map from the selected
    // level data. Fingerprint all gameplay objects once, so saved experience
    // cannot leak between unrelated levels with similar individual spikes.
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            hash ^= static_cast<std::uint8_t>(value & 0xffu);
            hash *= 1099511628211ull;
            value >>= 8;
        }
    };

    mix(static_cast<std::uint64_t>(objects.size()));
    for (auto* object : objects) {
        if (!object) continue;
        const auto rect = object->getObjectRect();
        mix(static_cast<std::uint64_t>(std::max(object->m_objectID, 0)));
        mix(static_cast<std::uint64_t>(object->m_objectType));
        mix(static_cast<std::uint64_t>(std::llround(rect.origin.x / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(rect.origin.y / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(rect.size.width) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(rect.size.height) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(object->getRotation())));
    }
    return hash;
}

std::uint64_t patternSignature(
    GameObject* target,
    PlayerObject* player,
    const std::vector<GameObject*>& objects,
    std::uint64_t mapSignature
) {
    // A decision is keyed by the complete level map, exact section position,
    // player mode/physics context, and the next sequence of interactable
    // objects. Repeated spikes elsewhere in the level no longer collide into
    // one generic memory entry.
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            hash ^= static_cast<std::uint8_t>(value & 0xffu);
            hash *= 1099511628211ull;
            value >>= 8;
        }
    };

    if (!target || !player) return 0;
    mix(mapSignature);

    const auto targetRect = target->getObjectRect();
    mix(static_cast<std::uint64_t>(std::max(target->m_objectID, 0)));
    mix(static_cast<std::uint64_t>(target->m_objectType));
    mix(static_cast<std::uint64_t>(std::llround(targetRect.origin.x / 4.0f)));
    mix(static_cast<std::uint64_t>(std::llround(targetRect.origin.y / 4.0f)));
    mix(static_cast<std::uint64_t>(std::llround(std::abs(targetRect.size.width) / 4.0f)));
    mix(static_cast<std::uint64_t>(std::llround(std::abs(targetRect.size.height) / 4.0f)));
    mix(static_cast<std::uint64_t>(std::llround(target->getRotation() / 2.0f)));
    mix(player->m_isUpsideDown ? 1u : 0u);
    mix(static_cast<std::uint64_t>(std::llround(player->m_playerSpeed * 100.0f)));
    mix(player->m_isRobot ? 1u : 0u);

    std::array<ObservedObject, 16> future{};
    std::size_t count = 0;
    // Search directly to the target's right edge, then inspect only its
    // upcoming neighborhood.
    const float targetRight = targetRect.getMaxX();
    auto first = std::lower_bound(
        objects.begin(), objects.end(), targetRight,
        [](GameObject* object, float x) {
            return object->getObjectRect().getMinX() < x;
        }
    );
    for (auto it = first; it != objects.end(); ++it) {
        auto* object = *it;
        if (!object || object->m_uniqueID == target->m_uniqueID) continue;
        const auto rect = object->getObjectRect();
        const float dx = rect.getMinX() - targetRight;
        if (dx <= 0.0f) continue;
        if (dx > 1600.0f) break;
        if (count == future.size()) break;
        future[count++] = {object, rect, dx};
    }

    mix(static_cast<std::uint64_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const auto& item = future[i];
        mix(static_cast<std::uint64_t>(std::max(item.object->m_objectID, 0)));
        mix(static_cast<std::uint64_t>(item.object->m_objectType));
        mix(static_cast<std::uint64_t>(std::llround(item.distance / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(item.rect.origin.y / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(item.rect.size.width) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(item.rect.size.height) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(item.object->getRotation() / 2.0f)));
    }
    return hash;
}

struct LevelObjectIndex {
    CCArray* source = nullptr;
    unsigned int sourceCount = 0;
    std::vector<GameObject*> visibleObjects;
    std::vector<GameObject*> hazards;
    std::uint64_t signature = 0;
};

void buildLevelObjectIndex(CCArray* objects, LevelObjectIndex& index) {
    index.source = objects;
    index.sourceCount = objects ? objects->count() : 0;
    index.visibleObjects.clear();
    index.hazards.clear();
    index.signature = 0;
    if (!objects) return;

    index.visibleObjects.reserve(objects->count());
    for (unsigned int i = 0; i < objects->count(); ++i) {
        auto* object = static_cast<GameObject*>(objects->objectAtIndex(i));
        if (object && isVisibleGameplayObject(object->m_objectType)) {
            index.visibleObjects.push_back(object);
        }
    }

    std::stable_sort(
        index.visibleObjects.begin(), index.visibleObjects.end(),
        [](GameObject* a, GameObject* b) {
            return a->getObjectRect().getMinX() < b->getObjectRect().getMinX();
        }
    );

    index.hazards.reserve(index.visibleObjects.size() / 4 + 1);
    for (auto* object : index.visibleObjects) {
        if (isHazard(object->m_objectType)) {
            index.hazards.push_back(object);
        }
    }

    index.signature = levelFingerprint(index.visibleObjects);
}

GameObject* findNearestHazard(
    PlayerObject* player,
    const std::vector<GameObject*>& hazards,
    float& nearestDistance
) {
    nearestDistance = std::numeric_limits<float>::max();
    if (!player || hazards.empty()) return nullptr;

    const auto playerRect = player->getObjectRect();
    const float playerRight = playerRect.getMaxX();
    const float minimumLeft = playerRight - 24.0f;
    auto it = std::lower_bound(
        hazards.begin(), hazards.end(), minimumLeft,
        [](GameObject* object, float x) {
            return object->getObjectRect().getMinX() < x;
        }
    );

    // Hazards are cached in X order. Usually only the next one needs checking.
    for (; it != hazards.end(); ++it) {
        const auto rect = (*it)->getObjectRect();
        const float distance = rect.getMinX() - playerRight;
        if (distance <= -24.0f) continue;
        if (distance > DetectionDistance) break;
        nearestDistance = distance;
        return *it;
    }
    return nullptr;
}


// AutoGD exports only static cube geometry for the first DP integration step.
// Triggers, moving groups and non-cube mechanics are refused instead of being
// approximated and presented as a verified solution.
bool buildStaticCubeLevelCsv(CCArray* objects, std::string& csv, std::string& reason) {
    if (!objects) {
        reason = "Level object list is unavailable";
        return false;
    }

    std::ostringstream out;
    out << std::setprecision(9);
    out << "id,type,cx,cy,w,h,groups,uid,radius,rot,sy0,sy1,shz,sdir,sup,w0,h0\n";

    std::size_t written = 0;
    auto* activeLayer = PlayLayer::get();
    GameObject* antiCheatSpike = activeLayer ? activeLayer->m_anticheatSpike : nullptr;
    for (auto* object : CCArrayExt<GameObject*>(objects)) {
        // GD creates this bookkeeping spike at the spawn point. It is never a
        // real collision object and GDsolver explicitly leaves it out.
        if (!object || object == antiCheatSpike) continue;

        const bool solid = object->m_objectType == GameObjectType::Solid;
        const bool hazard = isHazard(object->m_objectType);
        const int rawType = static_cast<int>(object->m_objectType);
        const bool decoration = rawType == 7;
        if (!solid && !hazard && !decoration) {
            reason = fmt::format(
                "Level contains unsupported gameplay object type {} (ID {})",
                rawType, object->m_objectID
            );
            return false;
        }
        if ((solid || hazard) && object->m_groupCount > 0) {
            reason = "Level contains moving/group-controlled collision geometry";
            return false;
        }

        const auto rect = object->getObjectRect();
        const int solverType = solid ? 0 : (hazard ? 2 : 7);
        out << object->m_objectID << ','
            << solverType << ','
            << (rect.origin.x + rect.size.width * 0.5f) << ','
            << (rect.origin.y + rect.size.height * 0.5f) << ','
            << std::fabs(rect.size.width) << ','
            << std::fabs(rect.size.height) << ','
            << 0 << ',' // static CSV: grouped decoration transforms are not simulated
            << object->m_uniqueID << ','
            << object->m_objectRadius << ','
            << object->getRotation()
            << ",0,0,0,0,0,"
            << object->m_width << ','
            << object->m_height << '\n';
        ++written;
    }

    if (written == 0) {
        reason = "No supported level geometry was found";
        return false;
    }

    csv = out.str();
    const auto stats = dpcore::statsFromCsv(csv);
    if (!stats.ok || !stats.unsupported.empty()) {
        reason = stats.unsupported.empty() ? "GDsolver rejected the level data" : stats.unsupported;
        return false;
    }
    return true;
}

std::string makeDPStartArg(
    PlayerObject* player,
    float& startX,
    float& dxPerTick
) {
    const float speed = std::clamp(static_cast<float>(player->m_playerSpeed), 0.45f, 2.0f);
    dxPerTick = 1.29825f * (speed / 0.9f);
    // GDsolver's initial state is the state immediately before tick 1.
    startX = player->getPositionX() - dxPerTick;
    const float y = player->getPositionY();
    const float vy = static_cast<float>(player->m_yVelocity);
    const int flip = player->m_isUpsideDown ? 1 : 0;
    const int mini = player->getScaleX() < 0.9f ? 1 : 0;
    return fmt::format(
        "0,{:.9f},{:.9f},{:.9f},0,1,0,{},{},0,0,0,0,0,{:.9f}",
        startX, y, vy, flip, mini, speed
    );
}

} // namespace autogd

// Inject planned press/release edges at Geometry Dash's own physics-step
// boundary. GDsolver's plan uses 240 Hz tick indices, not render-frame indices.
class $modify(AutoGDPlanInputLayer, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto* activeLayer = PlayLayer::get();
        const bool isActivePlayLayer =
            activeLayer && static_cast<GJBaseGameLayer*>(activeLayer) == this;

        if (autogd::g_dpReplayActive && isActivePlayLayer) {
            if (!autogd::autoPlayEnabled() || !autogd::dpRouteEnabled()) {
                autogd::g_dpReplayActive = false;
                if (autogd::g_dpButtonHeld) {
                    this->handleButton(false, 1, true);
                    autogd::g_dpButtonHeld = false;
                }
            } else {
                const auto& edges = autogd::g_dpRoute.edges();
                while (autogd::g_dpInputIndex < edges.size() &&
                       edges[autogd::g_dpInputIndex].tick <= autogd::g_dpTick) {
                    const bool down = edges[autogd::g_dpInputIndex].down;
                    this->handleButton(down, 1, true);
                    autogd::g_dpButtonHeld = down;
                    ++autogd::g_dpInputIndex;
                }
            }
        }

        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (autogd::g_dpReplayActive && isActivePlayLayer)
            ++autogd::g_dpTick;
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
        if (!Popup::init(350.0f, 235.0f)) return false;

        autogd::ensurePolicyLoaded();
        this->setTitle("AutoGDLevels");
        this->setKeypadEnabled(true);

        auto description = CCLabelBMFont::create(
            "Searches a route and verifies it in the game",
            "chatFont.fnt"
        );
        description->setScale(0.55f);
        description->setPosition({175.0f, 184.0f});
        m_mainLayer->addChild(description);

        this->addToggle("Autopilot", "auto-play", true, 145.0f);
        this->addToggle("GDsolver DP route", "learn-from-attempts", true, 108.0f);
        this->addToggle("Show in-game stats", "show-status", true, 71.0f);

        m_statsLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statsLabel->setScale(0.55f);
        m_statsLabel->setPosition({175.0f, 30.0f});
        m_mainLayer->addChild(m_statsLabel);
        this->refreshStats();
        return true;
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

        const auto status = autogd::g_dpRoute.status();
        const char* statusText =
            status == autogd::GDsolverRoute::Status::Searching ? "SEARCHING" :
            status == autogd::GDsolverRoute::Status::Ready ? "PLAN READY" :
            status == autogd::GDsolverRoute::Status::Failed ? "NO ROUTE" : "IDLE";
        m_statsLabel->setString(fmt::format(
            "GDsolver DP: {} | Inputs: {}\\nTiming patterns: {}",
            statusText,
            autogd::g_dpRoute.edges().size(),
            autogd::g_timing.patternCount()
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

// Add exactly one AutoGD entry to Geometry Dash's own OptionsLayer.
class $modify(AutoGDOptionsLayer, OptionsLayer) {
    static void onModify(auto& self) {
        std::ignore = self.setHookPriority("OptionsLayer::customSetup", Priority::LatePost);
    }

    void customSetup() {
        OptionsLayer::customSetup();

        // Do not rely on NodeIDs' optional "options-menu" IDs.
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

        if (!optionsMenu || largestMenu < 4) {
            log::warn("AutoGDLevels: could not locate the Geometry Dash options button row");
            return;
        }

        if (m_mainLayer->getChildByID("autogd-levels-menu")) return;

        auto* sprite = ButtonSprite::create(
            "AutoGDLevels",
            145,
            true,
            "goldFont.fnt",
            "GJ_button_01.png",
            28,
            0.55f
        );
        if (!sprite) return;

        auto* button = CCMenuItemSpriteExtra::create(
            sprite,
            this,
            menu_selector(AutoGDOptionsLayer::onAutoGDLevels)
        );
        if (!button) return;
        button->setID("autogd-levels-button");
        button->setPosition(CCPointZero);

        auto* autoGDMenu = CCMenu::create();
        if (!autoGDMenu) return;
        autoGDMenu->setID("autogd-levels-menu");
        autoGDMenu->addChild(button);

        // A separate centered row below the original buttons. The vanilla
        // options row is never modified, so the new button cannot cover it.
        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        autoGDMenu->setPosition({winSize.width * 0.5f, winSize.height * 0.5f - 42.0f});
        m_mainLayer->addChild(autoGDMenu, 100);
        log::info("AutoGDLevels: added in a separate row below vanilla options");
    }

    void onAutoGDLevels(CCObject*) {
        AutoGDLevelsPopup::create()->show();
    }
};

class $modify(AutoGDPlayLayer, PlayLayer) {
    struct Fields {
        Ref<CCLabelBMFont> status;
        autogd::LevelObjectIndex levelIndex;
        GameObject* targetObject = nullptr;
        bool buttonHeldByAuto = false;
        int releaseFramesRemaining = 0;
        int targetObjectId = -1;
        std::uint64_t targetSignature = 0;
        std::uint64_t levelMapSignature = 0;
        float targetJumpDistance = 68.0f;
        float targetRightX = 0.0f;
        int targetHoldFrames = 1;
        bool targetUseNeuralNudge = false;
        bool targetExploring = false;
        int observationCooldown = 0;
        int statusCounter = 0;
        bool hasJumpedForTarget = false;
        bool hasJumpState = false;
        float jumpDistance = 0.0f;
        autogd::State jumpState{};
        float lastProbability = 0.0f;
        bool dpSearchStarted = false;
        bool dpReplayStarted = false;
        bool dpReplayCompleted = false;
        bool dpPlanFailedInGame = false;
        bool dpFailureReported = false;
        std::string dpFailureText;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto* fields = m_fields.self();

        autogd::ensurePolicyLoaded();
        this->ensureStatusLabel();
        this->updateStatusText();

        if (fields->releaseFramesRemaining > 0) {
            --fields->releaseFramesRemaining;
            if (fields->releaseFramesRemaining == 0 && fields->buttonHeldByAuto) {
                this->handleButton(false, 1, true);
                fields->buttonHeldByAuto = false;
            }
        }

        if (!m_player1 || !m_objects) return;

        if (!autogd::autoPlayEnabled()) {
            autogd::g_dpReplayActive = false;
            if (autogd::g_dpButtonHeld) {
                this->handleButton(false, 1, true);
                autogd::g_dpButtonHeld = false;
            }
            if (fields->dpSearchStarted &&
                autogd::g_dpRoute.status() == autogd::GDsolverRoute::Status::Searching) {
                autogd::g_dpRoute.cancelAndReset();
                fields->dpSearchStarted = false;
                fields->dpFailureReported = false;
            }
            if (fields->dpReplayStarted && !fields->dpReplayCompleted) {
                fields->dpReplayStarted = false;
                autogd::g_dpTick = 0;
                autogd::g_dpInputIndex = 0;
            }
            if (fields->buttonHeldByAuto) {
                this->handleButton(false, 1, true);
                fields->buttonHeldByAuto = false;
            }
            return;
        }

        // GDsolver's reachability route is the primary controller. The
        // existing NEAT/timing controller remains available as a fallback.
        if (autogd::dpRouteEnabled()) {
            this->updateGDsolverRoute();
            return;
        }

        // Switching to the old AutoGD controller stops a DP replay and frees
        // the worker if it was still searching. Switching DP back on starts a
        // fresh search or visibly replays the ready plan from the beginning.
        autogd::g_dpReplayActive = false;
        if (autogd::g_dpButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_dpButtonHeld = false;
        }
        if (fields->dpReplayStarted && !fields->dpReplayCompleted) {
            fields->dpReplayStarted = false;
            autogd::g_dpTick = 0;
            autogd::g_dpInputIndex = 0;
        }
        if (fields->dpSearchStarted &&
            autogd::g_dpRoute.status() == autogd::GDsolverRoute::Status::Searching) {
            autogd::g_dpRoute.cancelAndReset();
            fields->dpSearchStarted = false;
            fields->dpFailureReported = false;
        }

        if (m_player1->m_isDead) return;
        this->ensureLevelMapSignature();

        // Finish the previous obstacle before observing the next one.
        this->confirmPassedTarget();

        // Cube uses a one-tick click; Robot can use learned variable press
        // lengths. Continuous flight modes still need a separate flight
        // controller, so do not start or score a training attempt for them.
        if (m_isPlatformer || m_player1->m_isShip || m_player1->m_isBird ||
            m_player1->m_isBall || m_player1->m_isDart ||
            m_player1->m_isSpider || m_player1->m_isSwing) {
            return;
        }

        autogd::g_policy.beginAttempt(autogd::learningEnabled());
        autogd::g_policy.recordProgress(getCurrentPercent());

        float nearestDistance = std::numeric_limits<float>::max();
        auto* nearest = autogd::findNearestHazard(
            m_player1,
            fields->levelIndex.hazards,
            nearestDistance
        );
        if (!nearest) return;

        if (fields->targetObjectId < 0) {
            fields->targetObjectId = nearest->m_uniqueID;
            fields->targetObject = nearest;
            fields->targetSignature = autogd::patternSignature(
                nearest, m_player1, fields->levelIndex.visibleObjects,
                fields->levelMapSignature
            );
            const auto planned = autogd::g_timing.suggestedAction(
                fields->targetSignature,
                autogd::FallbackJumpDistance,
                m_player1->m_isRobot
            );
            fields->targetJumpDistance = planned.distance;
            fields->targetHoldFrames = m_player1->m_isRobot ? planned.holdFrames : 1;
            fields->targetUseNeuralNudge = planned.useNeuralNudge;
            fields->targetExploring = planned.exploring;
            fields->targetRightX = nearest->getObjectRect().getMaxX();
            fields->observationCooldown = 0;
            fields->hasJumpedForTarget = false;
            fields->hasJumpState = false;
        }

        // If a target is active, keep learning about that exact target instead
        // of silently switching to a second object in the same jump sequence.
        if (fields->targetObjectId != nearest->m_uniqueID) {
            GameObject* activeTarget = fields->targetObject;
            if (!activeTarget) {
                this->finishTarget(true);
                return;
            }
            nearest = activeTarget;
            const auto playerRect = m_player1->getObjectRect();
            nearestDistance = nearest->getObjectRect().getMinX() - playerRect.getMaxX();
        }

        if (!m_player1->m_isOnGround || fields->hasJumpedForTarget) {
            return;
        }

        const auto state = autogd::observeLevel(
            m_player1, fields->levelIndex.visibleObjects, nearestDistance,
            autogd::g_policy.historyFeatures()
        );
        if (fields->targetJumpDistance < 0.0f) return;

        // Original MultiNEAT ActorCritic chooses wait/jump in a bounded window.
        // AutoGD's known-good timing remains the safety fallback.
        const float decisionDistance = std::clamp(
            fields->targetJumpDistance, 8.0f, 320.0f
        );
        bool policySelectedJump = false;
        if (nearestDistance > decisionDistance &&
            nearestDistance <= decisionDistance + 64.0f) {
            if (fields->observationCooldown <= 0) {
                const float jumpSignal = autogd::g_policy.predict(
                    state, autogd::learningEnabled()
                );
                fields->lastProbability = jumpSignal;
                fields->observationCooldown = autogd::ObservationIntervalFrames;
                policySelectedJump = jumpSignal >= 0.5f;
            } else {
                --fields->observationCooldown;
            }
        } else if (fields->observationCooldown > 0) {
            --fields->observationCooldown;
        }

        if (!policySelectedJump && nearestDistance > decisionDistance) return;
        fields->jumpState = state;
        fields->jumpDistance = nearestDistance;
        fields->hasJumpState = true;
        fields->hasJumpedForTarget = true;
        this->handleButton(true, 1, true);
        fields->buttonHeldByAuto = true;
        fields->releaseFramesRemaining = std::max(1, fields->targetHoldFrames);

        log::info(
            "AutoGDLevels: {} jump p={:.3f}, objectType={}, distance={:.1f}, "
            "MultiNEAT decisions={}, updates={}",
            policySelectedJump ? "MultiNEAT NEAT" : "timing fallback",
            fields->lastProbability,
            static_cast<unsigned int>(nearest->m_objectType),
            nearestDistance,
            autogd::g_policy.sampleCount(),
            autogd::g_policy.updateCount()
        );
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        if (player == m_player1 && fields->targetObjectId >= 0) {
            // GD may report a collision with the NEXT hazard while the
            // previous target has not quite cleared the player's hitbox.
            // Attribute the failed timing to the actual colliding hazard,
            // not the stale target from the previous jump.
            if (object && autogd::isHazard(object->m_objectType) &&
                object->m_uniqueID != fields->targetObjectId) {
                this->ensureLevelMapSignature();
                fields->targetSignature = autogd::patternSignature(
                    object, m_player1, fields->levelIndex.visibleObjects,
                    fields->levelMapSignature
                );
                fields->targetObject = object;
                const auto planned = autogd::g_timing.suggestedAction(
                    fields->targetSignature,
                    autogd::FallbackJumpDistance,
                    m_player1->m_isRobot
                );
                fields->targetJumpDistance = planned.distance;
                fields->targetHoldFrames = m_player1->m_isRobot ? planned.holdFrames : 1;
                fields->targetUseNeuralNudge = planned.useNeuralNudge;
                fields->targetExploring = planned.exploring;
                fields->targetRightX = object->getObjectRect().getMaxX();
                fields->hasJumpState = false;
                fields->jumpDistance = 0.0f;
            }
            this->finishTarget(false);
        }
        if (player == m_player1) {
            if (autogd::dpRouteEnabled() && fields->dpReplayStarted) {
                fields->dpPlanFailedInGame = true;
                fields->dpReplayStarted = false;
                autogd::g_dpReplayActive = false;
                if (autogd::g_dpButtonHeld) {
                    this->handleButton(false, 1, true);
                    autogd::g_dpButtonHeld = false;
                }
                log::warn(
                    "AutoGD: GDsolver plan did not survive live replay ({:.2f}%); it will not be marked as a clear",
                    getCurrentPercent()
                );
            }
            autogd::g_policy.endAttempt(getCurrentPercent(), false);
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        auto* fields = m_fields.self();
        const float progress = getCurrentPercent();
        autogd::g_policy.endAttempt(progress, progress >= 100.0f);
        autogd::g_policy.save();
        autogd::g_timing.save();
        if (fields->buttonHeldByAuto) {
            this->handleButton(false, 1, true);
            fields->buttonHeldByAuto = false;
        }
        fields->releaseFramesRemaining = 0;
        this->clearTarget();
        const bool restartDpPlan =
            autogd::dpRouteEnabled() && fields->dpReplayStarted &&
            autogd::g_dpRoute.status() == autogd::GDsolverRoute::Status::Ready;
        autogd::g_dpReplayActive = false;
        if (autogd::g_dpButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_dpButtonHeld = false;
        }
        autogd::g_dpTick = 0;
        autogd::g_dpInputIndex = 0;
        PlayLayer::resetLevel();
        if (restartDpPlan) autogd::g_dpReplayActive = true;
    }

    void onQuit() {
        auto* fields = m_fields.self();
        autogd::g_dpReplayActive = false;
        if (autogd::g_dpButtonHeld) {
            this->handleButton(false, 1, true);
            autogd::g_dpButtonHeld = false;
        }
        // A level change must not leave a previous level's worker or route
        // attached to the next PlayLayer instance.
        autogd::g_dpRoute.cancelAndReset();
        autogd::g_dpTick = 0;
        autogd::g_dpInputIndex = 0;
        if (fields->buttonHeldByAuto) {
            this->handleButton(false, 1, true);
            fields->buttonHeldByAuto = false;
        }
        fields->releaseFramesRemaining = 0;
        const float progress = getCurrentPercent();
        autogd::g_policy.endAttempt(progress, progress >= 100.0f);
        autogd::g_policy.save();
        autogd::g_timing.save();
        PlayLayer::onQuit();
    }

private:
    void updateGDsolverRoute() {
        auto* fields = m_fields.self();
        using RouteStatus = autogd::GDsolverRoute::Status;

        autogd::g_dpRoute.joinIfFinished();
        const auto status = autogd::g_dpRoute.status();

        if (fields->dpPlanFailedInGame || fields->dpReplayCompleted ||
            fields->dpFailureReported) return;

        if (status == RouteStatus::Idle && !fields->dpSearchStarted) {
            if (m_player1->m_isShip || m_player1->m_isBird ||
                m_player1->m_isBall || m_player1->m_isDart ||
                m_player1->m_isRobot || m_player1->m_isSpider ||
                m_player1->m_isSwing || m_isPlatformer) {
                fields->dpFailureText = "This first DP build supports classic cube levels only";
                fields->dpFailureReported = true;
                log::warn("AutoGD: {}", fields->dpFailureText);
                return;
            }

            std::string csv;
            std::string reason;
            if (!autogd::buildStaticCubeLevelCsv(m_objects, csv, reason)) {
                fields->dpFailureText = reason;
                fields->dpFailureReported = true;
                log::warn("AutoGD: GDsolver route unavailable: {}", reason);
                return;
            }

            // Solve the level from GDsolver's measured default cube state.
            // Static-only geometry is required: portals, triggers and moving
            // groups are rejected by the exporter above.
            const std::string startArg =
                "0,-1.29825,105,0,0,1,0,0,0,0,0,0,0,0,0.9";
            const auto outputPath = (Mod::get()->getPersistentDir() /
                "autogd-gdsolver-plan.txt").string();

            if (!autogd::g_dpRoute.start(csv, outputPath, startArg)) {
                fields->dpFailureText = "Could not start the GDsolver worker";
                fields->dpFailureReported = true;
                log::warn("AutoGD: {}", fields->dpFailureText);
                return;
            }

            fields->dpSearchStarted = true;
            log::info(
                "AutoGD: GDsolver DP started for a static cube level ({} level objects)",
                m_objects->count()
            );
            return;
        }

        if (status == RouteStatus::Searching) return;

        if (status == RouteStatus::Failed) {
            fields->dpFailureText = autogd::g_dpRoute.error();
            fields->dpFailureReported = true;
            log::warn("AutoGD: GDsolver did not produce a route: {}",
                fields->dpFailureText);
            return;
        }

        if (status != RouteStatus::Ready) return;

        if (!fields->dpReplayStarted) {
            if (autogd::g_dpButtonHeld) {
                this->handleButton(false, 1, true);
                autogd::g_dpButtonHeld = false;
            }

            // Reset the real level and inject the exact edge schedule from
            // processCommands, once before each 240 Hz physics tick.
            autogd::g_dpReplayActive = false;
            autogd::g_dpInputIndex = 0;
            autogd::g_dpTick = 0;
            PlayLayer::resetLevel();
            fields->releaseFramesRemaining = 0;
            fields->dpReplayStarted = true;
            autogd::g_dpReplayActive = true;
            log::info(
                "AutoGD: visibly replaying GDsolver plan ({} input edges)",
                autogd::g_dpRoute.edges().size()
            );
            return;
        }

        if (m_player1->m_isDead) return;

        if (getCurrentPercent() >= 100.0f) {
            autogd::g_dpReplayActive = false;
            if (autogd::g_dpButtonHeld) {
                this->handleButton(false, 1, true);
                autogd::g_dpButtonHeld = false;
            }
            fields->dpReplayCompleted = true;
            log::info("AutoGD: GDsolver plan reached 100% in the live game");
        }
    }

    void ensureLevelMapSignature() {
        auto* fields = m_fields.self();
        if (!m_objects) return;

        const auto objectCount = m_objects->count();
        if (fields->levelIndex.source == m_objects &&
            fields->levelIndex.sourceCount == objectCount) {
            return;
        }

        autogd::buildLevelObjectIndex(m_objects, fields->levelIndex);
        fields->levelMapSignature = fields->levelIndex.signature;
        log::info(
            "AutoGD: cached {} gameplay objects and {} hazards",
            fields->levelIndex.visibleObjects.size(),
            fields->levelIndex.hazards.size()
        );
    }

    void confirmPassedTarget() {
        auto* fields = m_fields.self();
        if (fields->targetObjectId < 0) return;

        auto* target = fields->targetObject;
        float rightX = fields->targetRightX;
        if (target) {
            rightX = target->getObjectRect().getMaxX();
            fields->targetRightX = rightX;
        }

        const float playerLeft = m_player1->getObjectRect().getMinX();
        if (playerLeft > rightX + 10.0f) {
            this->finishTarget(true);
        }
    }

    void finishTarget(bool survived) {
        auto* fields = m_fields.self();

        autogd::g_timing.record(
            fields->targetSignature,
            survived,
            fields->hasJumpState ? fields->jumpDistance : -1.0f,
            fields->targetHoldFrames
        );

        autogd::g_policy.rememberAction(
            fields->hasJumpState ? fields->jumpDistance : 0.0f,
            fields->targetHoldFrames,
            fields->hasJumpState,
            survived
        );

        autogd::g_policy.recordObstacle(survived);

        this->clearTarget();
        this->updateStatusText();
    }

    void clearTarget() {
        auto* fields = m_fields.self();
        fields->targetObject = nullptr;
        fields->targetObjectId = -1;
        fields->targetSignature = 0;
        fields->targetJumpDistance = autogd::FallbackJumpDistance;
        fields->targetRightX = 0.0f;
        fields->targetHoldFrames = 1;
        fields->targetUseNeuralNudge = false;
        fields->targetExploring = false;
        fields->observationCooldown = 0;
        fields->hasJumpedForTarget = false;
        fields->hasJumpState = false;
        fields->jumpDistance = 0.0f;
    }

    void ensureStatusLabel() {
        auto* fields = m_fields.self();
        if (fields->status) return;

        auto* label = CCLabelBMFont::create("AutoGDLevels: ON", "chatFont.fnt");
        if (!label) return;

        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        label->setAnchorPoint({0.0f, 1.0f});
        label->setScale(0.48f);
        label->setPosition({12.0f, winSize.height - 12.0f});
        label->setZOrder(10000);
        this->addChild(label);
        fields->status = label;
    }

    void updateStatusText() {
        auto* fields = m_fields.self();
        if (!fields->status) return;

        const bool show = autogd::showStatusEnabled();
        fields->status->setVisible(show);
        if (!show || (++fields->statusCounter % 12) != 0) return;

        const auto dpStatus = autogd::g_dpRoute.status();
        const char* engine =
            fields->dpReplayCompleted ? "DP CLEARED" :
            fields->dpPlanFailedInGame ? "DP FAILED LIVE" :
            dpStatus == autogd::GDsolverRoute::Status::Searching ? "DP SEARCH" :
            dpStatus == autogd::GDsolverRoute::Status::Ready ? "DP REPLAY" :
            dpStatus == autogd::GDsolverRoute::Status::Failed ? "DP FAILED" : "DP IDLE";
        fields->status->setString(fmt::format(
            "AutoGD: {} | {} | inputs {}",
            autogd::autoPlayEnabled() ? "ON" : "OFF",
            autogd::dpRouteEnabled() ? engine : "NEAT",
            autogd::g_dpRoute.edges().size()
        ).c_str());
    }
};
