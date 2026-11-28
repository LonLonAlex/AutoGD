#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include "NeuralPolicy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

using namespace geode::prelude;

namespace autogd {

NeuralPolicy g_policy;

bool isSpikeLikeHazard(int id) {
    // Common spike-like object IDs. This intentionally does not include every
    // dangerous object in GD; moving saws, orbs, pads and portals need separate logic.
    switch (id) {
        case 8:   // black gradient spike
        case 9:   // non-colorable spike hazard
        case 39:  // half spike
        case 103: // small spike
        case 144: // invisible spike
        case 145: // small invisible spike
        case 363:
        case 364:
        case 365:
        case 392: // tiny spike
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

float clamp01(float value) {
    return std::clamp(value, 0.0f, 1.0f);
}

} // namespace autogd

class $modify(AutoGDPlayLayer, PlayLayer) {
    struct Fields {
        Ref<CCLabelBMFont> status;
        bool releaseNextFrame = false;
        bool hasPendingSample = false;
        int pendingObjectId = -1;
        int cooldown = 0;
        int uiCounter = 0;
        autogd::State pendingState{};
        float lastProbability = 0.0f;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto* fields = m_fields.self();

        this->ensureStatusLabel();
        this->updateStatusText();

        // Release one frame after a generated tap. This keeps the input pulse short.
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

        // This first controller is intentionally limited to grounded jumps.
        // It does not yet solve ship, wave, UFO, ball, robot, spider, swing,
        // dual, orb, pad, portal, moving-object or platformer sections.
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

        autogd::State state = {
            std::clamp(nearestDistance / std::max(triggerDistance, 1.0f), 0.0f, 2.0f),
            std::clamp(nextGap / 200.0f, 0.0f, 2.0f),
            m_player1->m_isOnGround ? 1.0f : 0.0f,
            std::clamp(static_cast<float>(m_player1->m_yVelocity) / 20.0f, -1.0f, 1.0f)
        };

        const float probability = autogd::g_policy.predict(state);
        fields->lastProbability = probability;

        // A probability threshold turns the network output into a jump action.
        if (probability < 0.58f) {
            return;
        }

        fields->pendingState = state;
        fields->pendingObjectId = nearest->m_uniqueID;
        fields->hasPendingSample = true;
        fields->cooldown = 7;
        this->handleButton(true, 1, true);
        fields->releaseNextFrame = true;

        log::info(
            "AutoGD: jump decision p={:.3f}, hazard={}, distance={:.1f}",
            probability,
            nearest->m_objectID,
            nearestDistance
        );
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto* fields = m_fields.self();
        if (player == m_player1 && fields->hasPendingSample) {
            const float lr = static_cast<float>(
                Mod::get()->getSettingValue<double>("learning-rate")
            );
            autogd::g_policy.train(fields->pendingState, 0.0f, lr);
            fields->hasPendingSample = false;
            fields->pendingObjectId = -1;
            log::info("AutoGD: failed attempt sample trained (negative reward)");
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void resetLevel() {
        auto* fields = m_fields.self();
        fields->releaseNextFrame = false;
        fields->hasPendingSample = false;
        fields->pendingObjectId = -1;
        fields->cooldown = 0;
        PlayLayer::resetLevel();
    }

private:
    void ensureStatusLabel() {
        auto* fields = m_fields.self();
        if (fields->status) {
            return;
        }

        auto* label = CCLabelBMFont::create("AutoGD AI: OFF", "chatFont.fnt");
        if (!label) {
            return;
        }
        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        label->setAnchorPoint({0.0f, 1.0f});
        label->setScale(0.55f);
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
        if (!show || (++fields->uiCounter % 8) != 0) {
            return;
        }

        const bool enabled = Mod::get()->getSettingValue<bool>("auto-play");
        const auto text = fmt::format(
            "AutoGD AI: {} | P {:.0f}%",
            enabled ? "ON" : "OFF",
            fields->lastProbability * 100.0f
        );
        fields->status->setString(text.c_str());
    }

    void confirmPassedTarget() {
        auto* fields = m_fields.self();
        if (!fields->hasPendingSample || fields->pendingObjectId < 0) {
            return;
        }

        const float playerX = m_player1->getPositionX();
        for (unsigned int i = 0; i < m_objects->count(); ++i) {
            auto* object = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (!object || object->m_uniqueID != fields->pendingObjectId) {
                continue;
            }

            const float dx = object->getPositionX() - playerX;
            if (dx < -24.0f) {
                const float lr = static_cast<float>(
                    Mod::get()->getSettingValue<double>("learning-rate")
                );
                autogd::g_policy.train(fields->pendingState, 1.0f, lr);
                fields->hasPendingSample = false;
                fields->pendingObjectId = -1;
                log::info("AutoGD: obstacle passed; positive sample trained");
            }
            return;
        }
    }
};
