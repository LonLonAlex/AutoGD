#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include "NeuralPolicy.hpp"

#include <algorithm>
#include <array>
#include <limits>

using namespace geode::prelude;

namespace autogd {

NeuralPolicy g_policy;

constexpr float LearningRate = 0.015f;
constexpr float JumpThreshold = 0.58f;

bool isSpikeLikeHazard(int id) {
    // First release supports common ground spike objects only.
    // Other hazards and game modes require their own perception/controller.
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

} // namespace autogd

class $modify(AutoGDPlayLayer, PlayLayer) {
    struct Fields {
        Ref<CCLabelBMFont> status;
        bool modelLoaded = false;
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

        if (!fields->modelLoaded) {
            const bool restored = autogd::g_policy.load();
            fields->modelLoaded = true;
            log::info(
                "AutoGD: {} saved learning data ({} samples, {} passed, {} deaths)",
                restored ? "restored" : "starting with a new model",
                autogd::g_policy.sampleCount(),
                autogd::g_policy.successCount(),
                autogd::g_policy.failureCount()
            );
        }

        this->ensureStatusLabel();
        this->updateStatusText();

        if (fields->releaseNextFrame) {
            this->handleButton(false, 1, true);
            fields->releaseNextFrame = false;
        }

        if (!Mod::get()->getSettingValue<bool>("auto-play")) {
            return;
        }
        if (m_isPlatformer || !m_player1 || m_player1->m_isDead || !m_objects) {
            return;
        }

        if (fields->cooldown > 0) {
            --fields->cooldown;
        }

        this->confirmPassedTarget();

        // v0.2 controls only grounded cube jumps over spike-like objects.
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
            if (dx <= 0.0f || dx > 220.0f) {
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

        const float triggerDistance = static_cast<float>(
            Mod::get()->getSettingValue<double>("trigger-distance")
        );
        if (nearestDistance > triggerDistance) {
            return;
        }

        const float nextGap = (secondDistance == std::numeric_limits<float>::max())
            ? 200.0f
            : std::max(0.0f, secondDistance - nearestDistance);

        const autogd::State state = {
            std::clamp(nearestDistance / std::max(triggerDistance, 1.0f), 0.0f, 2.0f),
            std::clamp(nextGap / 200.0f, 0.0f, 2.0f),
            1.0f,
            std::clamp(static_cast<float>(m_player1->m_yVelocity) / 20.0f, -1.0f, 1.0f)
        };

        const float probability = autogd::g_policy.predict(state);
        fields->lastProbability = probability;
        const bool shouldJump = probability >= autogd::JumpThreshold;
        const bool learningEnabled = Mod::get()->getSettingValue<bool>("learn-from-attempts");

        // Track both decisions. If jumping and then dying is bad, teach "don't jump";
        // if not jumping and then dying is bad, teach "jump". Passing the target
        // gives the opposite feedback.
        if (learningEnabled) {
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
                "AutoGD: jump p={:.3f}, obstacle={}, distance={:.1f}",
                probability,
                nearest->m_objectID,
                nearestDistance
            );
        } else {
            // Avoid re-evaluating the same obstacle every frame when
            // learning is turned off.
            fields->cooldown = 2;
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        if (player == m_player1 && fields->hasPendingSample) {
            if (Mod::get()->getSettingValue<bool>("learn-from-attempts")) {
                const float desiredJump = fields->pendingActionJump ? 0.0f : 1.0f;
                autogd::g_policy.train(
                    fields->pendingState,
                    desiredJump,
                    false,
                    autogd::LearningRate
                );
                log::info("AutoGD: saved a failure example and replayed past experience");
            }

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

        auto* label = CCLabelBMFont::create("AutoGD: OFF", "chatFont.fnt");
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

        const bool show = Mod::get()->getSettingValue<bool>("show-status");
        fields->status->setVisible(show);
        if (!show || (++fields->uiCounter % 12) != 0) {
            return;
        }

        const bool enabled = Mod::get()->getSettingValue<bool>("auto-play");
        const auto text = fmt::format(
            "AutoGD: {} | OK {} | FAIL {} | MEM {}",
            enabled ? "ON" : "OFF",
            autogd::g_policy.successCount(),
            autogd::g_policy.failureCount(),
            autogd::g_policy.sampleCount()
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

        if (Mod::get()->getSettingValue<bool>("learn-from-attempts")) {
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
