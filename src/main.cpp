#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/modify/OptionsLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Popup.hpp>

#include "NeuralPolicy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace autogd {

NeuralPolicy g_policy;
TimingOptimizer g_timing;
bool g_policyLoaded = false;

constexpr float DetectionDistance = 420.0f;
constexpr float ObservationDistance = 1800.0f;
constexpr float FallbackJumpDistance = 68.0f;
constexpr int ObservationIntervalFrames = 4;
constexpr std::size_t SaveAfterExamples = 24;

void ensurePolicyLoaded() {
    if (g_policyLoaded) return;

    const bool restored = g_policy.load();
    const bool timingRestored = g_timing.load();
    g_policyLoaded = true;
    log::info("AutoGD: timing calibration {} ({} patterns)", timingRestored ? "restored" : "new", g_timing.patternCount());
    log::info(
        "AutoGD: {} persistent brain ({} examples, {} passed, {} deaths)",
        restored ? "restored" : "new",
        g_policy.sampleCount(),
        g_policy.successCount(),
        g_policy.failureCount()
    );
}

bool autoPlayEnabled() {
    return Mod::get()->getSavedValue<bool>("auto-play", true);
}

bool learningEnabled() {
    return Mod::get()->getSavedValue<bool>("learn-from-attempts", true);
}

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
    CCArray* objects,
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

    if (!objects) return state;

    const auto playerRect = player->getObjectRect();
    std::vector<ObservedObject> visible;
    visible.reserve(64);

    for (unsigned int i = 0; i < objects->count(); ++i) {
        auto* object = static_cast<GameObject*>(objects->objectAtIndex(i));
        if (!object || !isVisibleGameplayObject(object->m_objectType)) continue;

        const auto rect = object->getObjectRect();
        const float distance = rect.getMinX() - playerRect.getMaxX();
        if (distance < -24.0f || distance > ObservationDistance) continue;

        visible.push_back({object, rect, distance});
    }

    std::stable_sort(
        visible.begin(),
        visible.end(),
        [](const ObservedObject& a, const ObservedObject& b) {
            return a.distance < b.distance;
        }
    );

    const auto count = std::min<std::size_t>(
        visible.size(),
        ObservationObjectCount
    );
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

std::uint64_t levelFingerprint(CCArray* objects) {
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

    if (!objects) return 0;
    std::vector<ObservedObject> map;
    map.reserve(objects->count());

    for (unsigned int i = 0; i < objects->count(); ++i) {
        auto* object = static_cast<GameObject*>(objects->objectAtIndex(i));
        if (!object || !isVisibleGameplayObject(object->m_objectType)) continue;
        const auto rect = object->getObjectRect();
        map.push_back({object, rect, rect.getMinX()});
    }

    std::stable_sort(map.begin(), map.end(),
        [](const ObservedObject& a, const ObservedObject& b) {
            return a.distance < b.distance;
        });

    mix(static_cast<std::uint64_t>(map.size()));
    for (const auto& item : map) {
        mix(static_cast<std::uint64_t>(std::max(item.object->m_objectID, 0)));
        mix(static_cast<std::uint64_t>(item.object->m_objectType));
        mix(static_cast<std::uint64_t>(std::llround(item.rect.origin.x / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(item.rect.origin.y / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(item.rect.size.width) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(std::abs(item.rect.size.height) / 4.0f)));
        mix(static_cast<std::uint64_t>(std::llround(item.object->getRotation())));
    }
    return hash;
}

std::uint64_t patternSignature(
    GameObject* target,
    PlayerObject* player,
    CCArray* objects,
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

    std::vector<ObservedObject> future;
    if (objects) {
        for (unsigned int i = 0; i < objects->count(); ++i) {
            auto* object = static_cast<GameObject*>(objects->objectAtIndex(i));
            if (!object || object->m_uniqueID == target->m_uniqueID ||
                !isVisibleGameplayObject(object->m_objectType)) continue;
            const auto rect = object->getObjectRect();
            const float dx = rect.getMinX() - targetRect.getMaxX();
            if (dx > 0.0f && dx <= 1600.0f) {
                future.push_back({object, rect, dx});
            }
        }
    }

    std::stable_sort(future.begin(), future.end(),
        [](const ObservedObject& a, const ObservedObject& b) {
            return a.distance < b.distance;
        });

    const auto count = std::min<std::size_t>(future.size(), 16);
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

GameObject* findNearestHazard(
    PlayerObject* player,
    CCArray* objects,
    float& nearestDistance
) {
    nearestDistance = std::numeric_limits<float>::max();
    if (!player || !objects) return nullptr;

    const auto playerRect = player->getObjectRect();
    GameObject* nearest = nullptr;

    for (unsigned int i = 0; i < objects->count(); ++i) {
        auto* object = static_cast<GameObject*>(objects->objectAtIndex(i));
        if (!object || !isHazard(object->m_objectType)) continue;

        const auto rect = object->getObjectRect();
        const float distance = rect.getMinX() - playerRect.getMaxX();
        if (distance <= -24.0f || distance > DetectionDistance) continue;

        if (distance < nearestDistance) {
            nearestDistance = distance;
            nearest = object;
        }
    }

    return nearest;
}

} // namespace autogd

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
            "AI scans upcoming level objects",
            "chatFont.fnt"
        );
        description->setScale(0.55f);
        description->setPosition({175.0f, 184.0f});
        m_mainLayer->addChild(description);

        this->addToggle("Autopilot", "auto-play", true, 145.0f);
        this->addToggle("Learn from attempts", "learn-from-attempts", true, 108.0f);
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

        m_statsLabel->setString(fmt::format(
            "Cleared: {}   Failed: {}   Samples: {}",
            autogd::g_policy.successCount(),
            autogd::g_policy.failureCount(),
            autogd::g_policy.sampleCount()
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
        std::vector<autogd::State> waitStates;
        float lastProbability = 0.0f;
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

        if (!m_player1 || m_player1->m_isDead || !m_objects) return;
        this->ensureLevelMapSignature();

        // Finish the previous obstacle before observing the next one.
        this->confirmPassedTarget();

        if (!autogd::autoPlayEnabled()) return;

        // Cube uses a one-tick click; Robot can use learned variable press
        // lengths. Continuous flight modes still need a separate flight
        // controller, so do not feed them cube-style taps.
        if (m_isPlatformer || m_player1->m_isShip || m_player1->m_isBird ||
            m_player1->m_isBall || m_player1->m_isDart ||
            m_player1->m_isSpider || m_player1->m_isSwing) {
            return;
        }

        float nearestDistance = std::numeric_limits<float>::max();
        auto* nearest = autogd::findNearestHazard(
            m_player1,
            m_objects,
            nearestDistance
        );
        if (!nearest) return;

        if (fields->targetObjectId < 0) {
            fields->targetObjectId = nearest->m_uniqueID;
            fields->targetSignature = autogd::patternSignature(
                nearest, m_player1, m_objects, fields->levelMapSignature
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
            fields->waitStates.clear();
        }

        // If a target is active, keep learning about that exact target instead
        // of silently switching to a second object in the same jump sequence.
        if (fields->targetObjectId != nearest->m_uniqueID) {
            GameObject* activeTarget = this->findTarget(fields->targetObjectId);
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
            m_player1,
            m_objects,
            nearestDistance,
            autogd::g_policy.historyFeatures()
        );
        const float probability = autogd::g_policy.predict(state);
        fields->lastProbability = probability;

        if (autogd::learningEnabled()) {
            if (fields->observationCooldown <= 0) {
                fields->waitStates.push_back(state);
                fields->observationCooldown = autogd::ObservationIntervalFrames;
            } else {
                --fields->observationCooldown;
            }
        }

        // Before enough real outcomes exist, a conservative distance rule
        // gathers the first examples. After warm-up, the learned network can
        // request an earlier jump; the close-range fallback prevents a blank
        // or poorly trained model from suppressing every action.
        if (fields->targetJumpDistance < 0.0f) return;

        // A repeated failure on the same obstacle pattern changes the selected
        // timing on the next attempt (earlier/later sweep). The neural network
        // can nudge this per-pattern distance after it has enough experience.
        const float neuralNudge =
            autogd::g_policy.ready() && fields->targetUseNeuralNudge
                ? std::clamp((probability - 0.5f) * 100.0f, -36.0f, 36.0f)
                : 0.0f;
        const float decisionDistance = std::clamp(
            fields->targetJumpDistance + neuralNudge,
            8.0f,
            320.0f
        );

        if (m_player1->m_isRobot && autogd::g_policy.ready() &&
            fields->targetUseNeuralNudge) {
            const int learnedHoldAdjustment = probability > 0.68f ? 1 :
                (probability < 0.32f ? -1 : 0);
            fields->targetHoldFrames = std::clamp(
                fields->targetHoldFrames + learnedHoldAdjustment,
                1,
                12
            );
        } else if (!m_player1->m_isRobot) {
            fields->targetHoldFrames = 1;
        }
        const bool learnedDecision = autogd::g_policy.ready();
        if (nearestDistance > decisionDistance) return;

        fields->jumpState = state;
        fields->jumpDistance = nearestDistance;
        fields->hasJumpState = true;
        fields->hasJumpedForTarget = true;

        this->handleButton(true, 1, true);
        fields->buttonHeldByAuto = true;
        fields->releaseFramesRemaining = std::max(1, fields->targetHoldFrames);

        log::info(
            "AutoGDLevels: {} jump p={:.3f}, objectType={}, distance={:.1f}, worldExamples={}",
            learnedDecision ? "neural" : "fallback",
            probability,
            static_cast<unsigned int>(nearest->m_objectType),
            nearestDistance,
            autogd::g_policy.sampleCount()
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
                    object, m_player1, m_objects, fields->levelMapSignature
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
                fields->targetRightX = object->getObjectRect().getMaxX();
                fields->waitStates.clear();
                fields->hasJumpState = false;
                fields->jumpDistance = 0.0f;
            }
            this->finishTarget(false);
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        auto* fields = m_fields.self();
        autogd::g_policy.save();
        autogd::g_timing.save();
        if (fields->buttonHeldByAuto) {
            this->handleButton(false, 1, true);
            fields->buttonHeldByAuto = false;
        }
        fields->releaseFramesRemaining = 0;
        this->clearTarget();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        auto* fields = m_fields.self();
        if (fields->buttonHeldByAuto) {
            this->handleButton(false, 1, true);
            fields->buttonHeldByAuto = false;
        }
        fields->releaseFramesRemaining = 0;
        autogd::g_policy.save();
        autogd::g_timing.save();
        PlayLayer::onQuit();
    }

private:
    void ensureLevelMapSignature() {
        auto* fields = m_fields.self();
        if (fields->levelMapSignature != 0 || !m_objects) return;
        fields->levelMapSignature = autogd::levelFingerprint(m_objects);
        log::info(
            "AutoGD: indexed {} gameplay objects in the loaded level map",
            m_objects->count()
        );
    }

    GameObject* findTarget(int uniqueId) {
        if (!m_objects || uniqueId < 0) return nullptr;
        for (unsigned int i = 0; i < m_objects->count(); ++i) {
            auto* object = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (object && object->m_uniqueID == uniqueId) return object;
        }
        return nullptr;
    }

    void confirmPassedTarget() {
        auto* fields = m_fields.self();
        if (fields->targetObjectId < 0) return;

        auto* target = this->findTarget(fields->targetObjectId);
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

        if (autogd::learningEnabled() && !fields->waitStates.empty()) {
            if (survived) {
                // A safe wait is a "do not jump yet" example. If the eventual
                // jump also cleared the target, that timing is rewarded.
                for (const auto& state : fields->waitStates) {
                    autogd::g_policy.learn(state, 0.0f);
                }
                if (fields->hasJumpState) {
                    autogd::g_policy.learn(fields->jumpState, 1.0f);
                }
            } else if (fields->hasJumpState) {
                // A failed press must not be taught as a good jump. The
                // timing search records the failure and chooses a new schedule
                // next attempt; the network learns that this action was bad.
                for (const auto& state : fields->waitStates) {
                    autogd::g_policy.learn(state, 0.0f);
                }
                autogd::g_policy.learn(fields->jumpState, 0.0f);
            } else {
                // No input occurred before death. Only the final sampled
                // grounded state is a candidate for an earlier press.
                for (std::size_t i = 0; i < fields->waitStates.size(); ++i) {
                    autogd::g_policy.learn(
                        fields->waitStates[i],
                        i + 1 == fields->waitStates.size() ? 1.0f : 0.0f
                    );
                }
            }
        }

        autogd::g_policy.recordOutcome(survived);
        if (autogd::g_policy.unsavedCount() >= autogd::SaveAfterExamples) {
            if (!autogd::g_policy.save()) {
                log::warn("AutoGD: could not save the persistent brain archive");
            }
        }

        this->clearTarget();
        this->updateStatusText();
    }

    void clearTarget() {
        auto* fields = m_fields.self();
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
        fields->waitStates.clear();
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

        fields->status->setString(fmt::format(
            "AutoGD: {} | P {:.2f} | DATA {}",
            autogd::autoPlayEnabled() ? "ON" : "OFF",
            fields->lastProbability,
            autogd::g_policy.sampleCount()
        ).c_str());
    }
};
