#include <Geode/Geode.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/modify/OptionsLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Popup.hpp>

#include "NeuralPolicy.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string>

using namespace geode::prelude;

namespace autogd {

NeuralPolicy g_policy;
bool g_policyLoaded = false;

constexpr float LearningRate = 0.015f;
constexpr float NeuralEarlyJumpThreshold = 0.72f;
constexpr float FallbackJumpDistance = 72.0f;
constexpr float DetectionDistance = 125.0f;

void ensurePolicyLoaded() {
    if (g_policyLoaded) {
        return;
    }
    const bool restored = g_policy.load();
    g_policyLoaded = true;
    log::info(
        "AutoGD: {} learning data ({} examples, {} passed, {} deaths)",
        restored ? "restored" : "new model",
        g_policy.sampleCount(),
        g_policy.successCount(),
        g_policy.failureCount()
    );
}

bool isSpikeLikeHazard(int id) {
    // v0.2.x currently recognizes a limited set of ground spike objects.
    // Other hazards and game modes need separate perception and control logic.
    switch (id) {
        case 8:
        case 9:
        case 39:
        case 103:
        case 144:
        case 145:
        case 363:
        case 364:
        case 365:
        case 392:
        case 421:
        case 422:
        case 446:
        case 447:
        case 458:
        case 459:
        case 1715:
        case 1716:
        case 1717:
        case 1718:
        case 1725:
        case 1726:
        case 1727:
        case 1728:
        case 1729:
        case 1730:
        case 1731:
        case 1732:
        case 1733:
            return true;
        default:
            return false;
    }
}

bool autoPlayEnabled() {
    // Auto-pilot is enabled by default so the mod works immediately after install.
    return Mod::get()->getSavedValue<bool>("auto-play", true);
}

bool learningEnabled() {
    return Mod::get()->getSavedValue<bool>("learn-from-attempts", true);
}

bool showStatusEnabled() {
    return Mod::get()->getSavedValue<bool>("show-status", true);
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
        if (!toggle) {
            return nullptr;
        }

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
        if (!Popup::init(350.0f, 235.0f)) {
            return false;
        }

        autogd::ensurePolicyLoaded();
        this->setTitle("AutoGDLevels");
        this->setKeypadEnabled(true);

        auto description = CCLabelBMFont::create(
            "Автопилот для поддерживаемых препятствий",
            "chatFont.fnt"
        );
        description->setScale(0.55f);
        description->setPosition({175.0f, 184.0f});
        m_mainLayer->addChild(description);

        this->addToggle("Автопилот (включён сразу)", "auto-play", true, 145.0f);
        this->addToggle("Учиться на попытках", "learn-from-attempts", true, 108.0f);
        this->addToggle("Показывать статистику в игре", "show-status", true, 71.0f);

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
        if (!keyObject) {
            return;
        }

        const std::string key = keyObject->getCString();
        const bool current = Mod::get()->getSavedValue<bool>(key, true);
        Mod::get()->setSavedValue<bool>(key, !current);
        this->refreshStats();
    }

    void refreshStats() {
        if (!m_statsLabel) {
            return;
        }

        m_statsLabel->setString(fmt::format(
            "Проходы: {}   Смерти: {}   Память: {}/{}",
            autogd::g_policy.successCount(),
            autogd::g_policy.failureCount(),
            autogd::g_policy.sampleCount(),
            autogd::NeuralPolicy::MemoryCapacity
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

        // Do not rely on NodeIDs' optional "options-menu" IDs: most players
        // do not have the NodeIDs developer mod installed.
        CCMenu* optionsMenu = nullptr;
        unsigned int largestMenu = 0;
        for (auto* child : CCArrayExt<CCNode*>(m_mainLayer->getChildren())) {
            auto* candidate = typeinfo_cast<CCMenu*>(child);
            if (!candidate) {
                continue;
            }

            const auto count = candidate->getChildrenCount();
            if (count > largestMenu) {
                largestMenu = count;
                optionsMenu = candidate;
            }
        }

        // The OptionsLayer has three direct menus: exit, main options, and
        // vault/music. The main options menu is the one with the most buttons.
        if (!optionsMenu || largestMenu < 4) {
            log::warn("AutoGDLevels: could not locate the Geometry Dash options button row");
            return;
        }

        if (optionsMenu->getChildByID("autogd-levels-button")) {
            return;
        }

        auto* sprite = ButtonSprite::create(
            "AutoGDLevels",
            105,
            true,
            "goldFont.fnt",
            "GJ_button_01.png",
            28,
            0.55f
        );
        if (!sprite) {
            return;
        }

        auto* button = CCMenuItemSpriteExtra::create(
            sprite,
            this,
            menu_selector(AutoGDOptionsLayer::onAutoGDLevels)
        );
        button->setID("autogd-levels-button");

        // Insert beside the standard options entry when possible; otherwise
        // append to the actual options menu. No extra Geode settings are used.
        auto* anchor = optionsMenu->getChildByType<CCMenuItemSpriteExtra>(2);
        if (anchor) {
            optionsMenu->insertAfter(button, anchor);
        } else {
            optionsMenu->addChild(button);
        }
        optionsMenu->updateLayout();
        log::info("AutoGDLevels: button added to the Geometry Dash Options menu");
    }

    void onAutoGDLevels(CCObject*) {
        AutoGDLevelsPopup::create()->show();
    }
};

class $modify(AutoGDPlayLayer, PlayLayer) {
    struct Fields {
        Ref<CCLabelBMFont> status;
        bool releaseNextFrame = false;
        bool hasPendingSample = false;
        bool pendingActionJump = false;
        int pendingObjectId = -1;
        int cooldown = 0;
        int uiCounter = 0;
        float pendingObjectX = 0.0f;
        autogd::State pendingState{};
        float lastProbability = 0.0f;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto* fields = m_fields.self();

        autogd::ensurePolicyLoaded();
        this->ensureStatusLabel();
        this->updateStatusText();

        if (fields->releaseNextFrame) {
            this->handleButton(false, 1, true);
            fields->releaseNextFrame = false;
        }

        if (!autogd::autoPlayEnabled()) {
            return;
        }
        if (m_isPlatformer || !m_player1 || m_player1->m_isDead || !m_objects) {
            return;
        }

        if (fields->cooldown > 0) {
            --fields->cooldown;
        }

        this->confirmPassedTarget();

        if (!m_player1->m_isOnGround || fields->cooldown > 0 || fields->hasPendingSample) {
            return;
        }

        GameObject* nearest = nullptr;
        float nearestDistance = std::numeric_limits<float>::max();
        float secondDistance = std::numeric_limits<float>::max();
        const float playerX = m_player1->getPositionX();

        for (unsigned int i = 0; i < m_objects->count(); ++i) {
            auto* object = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (!object || !autogd::isSpikeLikeHazard(object->m_objectID)) {
                continue;
            }

            const float dx = object->getPositionX() - playerX;
            if (dx <= 0.0f || dx > autogd::DetectionDistance) {
                continue;
            }

            if (dx < nearestDistance) {
                secondDistance = nearestDistance;
                nearestDistance = dx;
                nearest = object;
            } else if (dx < secondDistance) {
                secondDistance = dx;
            }
        }

        if (!nearest) {
            return;
        }

        const float nextGap = (secondDistance == std::numeric_limits<float>::max())
            ? 200.0f
            : std::max(0.0f, secondDistance - nearestDistance);

        const autogd::State state = {
            std::clamp(nearestDistance / autogd::DetectionDistance, 0.0f, 2.0f),
            std::clamp(nextGap / 200.0f, 0.0f, 2.0f),
            1.0f,
            std::clamp(static_cast<float>(m_player1->m_yVelocity) / 20.0f, -1.0f, 1.0f)
        };

        const float probability = autogd::g_policy.predict(state);
        fields->lastProbability = probability;

        // A reliable distance-based baseline ensures the first install acts
        // before any learning has happened. The model may decide to jump earlier,
        // but a low untrained score can no longer suppress every jump.
        const bool shouldJump =
            probability >= autogd::NeuralEarlyJumpThreshold ||
            nearestDistance <= autogd::FallbackJumpDistance;

        if (autogd::learningEnabled()) {
            fields->pendingState = state;
            fields->pendingObjectId = nearest->m_uniqueID;
            fields->pendingObjectX = nearest->getPositionX();
            fields->pendingActionJump = shouldJump;
            fields->hasPendingSample = true;
        }

        if (shouldJump) {
            fields->cooldown = 7;
            this->handleButton(true, 1, true);
            fields->releaseNextFrame = true;
            log::info(
                "AutoGDLevels: jump p={:.3f}, obstacle={}, distance={:.1f}",
                probability,
                nearest->m_objectID,
                nearestDistance
            );
        } else {
            // Remember this target, then wait until it passes before evaluating again.
            fields->cooldown = 2;
            if (!autogd::learningEnabled()) {
                fields->hasPendingSample = true;
                fields->pendingObjectId = nearest->m_uniqueID;
                fields->pendingObjectX = nearest->getPositionX();
                fields->pendingActionJump = false;
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        if (player == m_player1 && fields->hasPendingSample && autogd::learningEnabled()) {
            // A death before passing the obstacle means the selected action was wrong.
            const float desiredJump = fields->pendingActionJump ? 0.0f : 1.0f;
            autogd::g_policy.train(
                fields->pendingState,
                desiredJump,
                false,
                autogd::LearningRate
            );
            log::info("AutoGDLevels: failure stored; replay memory updated");
            fields->hasPendingSample = false;
            fields->pendingObjectId = -1;
            fields->pendingActionJump = false;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        auto* fields = m_fields.self();
        fields->releaseNextFrame = false;
        fields->hasPendingSample = false;
        fields->pendingObjectId = -1;
        fields->pendingActionJump = false;
        fields->cooldown = 0;
        PlayLayer::resetLevel();
    }

private:
    void ensureStatusLabel() {
        auto* fields = m_fields.self();
        if (fields->status) {
            return;
        }

        auto* label = CCLabelBMFont::create("AutoGDLevels: ON", "chatFont.fnt");
        if (!label) {
            return;
        }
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
        if (!fields->status) {
            return;
        }

        const bool show = autogd::showStatusEnabled();
        fields->status->setVisible(show);
        if (!show || (++fields->uiCounter % 12) != 0) {
            return;
        }

        const auto text = fmt::format(
            "AutoGDLevels: {} | OK {} | FAIL {} | MEM {}/{}",
            autogd::autoPlayEnabled() ? "ON" : "OFF",
            autogd::g_policy.successCount(),
            autogd::g_policy.failureCount(),
            autogd::g_policy.sampleCount(),
            autogd::NeuralPolicy::MemoryCapacity
        );
        fields->status->setString(text.c_str());
    }

    void confirmPassedTarget() {
        auto* fields = m_fields.self();
        if (!fields->hasPendingSample || fields->pendingObjectId < 0) {
            return;
        }

        const float playerX = m_player1->getPositionX();
        float targetX = fields->pendingObjectX;
        bool targetStillExists = false;

        for (unsigned int i = 0; i < m_objects->count(); ++i) {
            auto* object = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (!object || object->m_uniqueID != fields->pendingObjectId) {
                continue;
            }
            targetStillExists = true;
            targetX = object->getPositionX();
            break;
        }

        const float dx = targetX - playerX;
        const bool passed = dx < -24.0f ||
            (!targetStillExists && playerX > fields->pendingObjectX + 24.0f);

        if (!passed) {
            return;
        }

        if (autogd::learningEnabled()) {
            // Successful jump => repeat jump; safe pass without jumping => don't jump.
            const float desiredJump = fields->pendingActionJump ? 1.0f : 0.0f;
            autogd::g_policy.train(
                fields->pendingState,
                desiredJump,
                true,
                autogd::LearningRate
            );
        }

        fields->hasPendingSample = false;
        fields->pendingObjectId = -1;
        fields->pendingActionJump = false;
    }
};

