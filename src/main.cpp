#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>

using namespace geode::prelude;

class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        // Check if the mod is enabled in Geode settings
        if (!Mod::get()->getSettingValue<bool>("enabled")) {
            releaseIfHolding();
            return;
        }

        // Ensure player exists and isn't dead or finished
        if (!m_player1 || m_player1->m_isDead || m_hasCompletedLevel) {
            releaseIfHolding();
            return;
        }

        float lookahead = Mod::get()->getSettingValue<double>("lookahead-distance");
        CCPoint playerPos = m_player1->getPosition();
        CCRect playerBox = m_player1->getObjectRect();

        bool dangerAhead = false;
        bool hazardAbove = false;
        bool hazardBelow = false;

        // Iterate through active objects in the current section
        if (m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isDisabled) continue;

                CCPoint objPos = obj->getPosition();
                float dx = objPos.x - playerPos.x;

                // Only evaluate objects slightly behind up to the lookahead limit
                if (dx < -15.0f || dx > lookahead) continue;

                // Check if the object is a spike, sawblade, or lethal hazard
                if (obj->m_objectType == GameObjectType::Hazard) {
                    float dy = objPos.y - playerPos.y;

                    // Vertical collision band check
                    if (std::abs(dy) < 42.0f) {
                        dangerAhead = true;
                        if (dy >= 0) hazardAbove = true;
                        else hazardBelow = true;
                    }
                }
            }
        }

        handleGamemodeLogic(dangerAhead, hazardAbove, hazardBelow);
    }

    void handleGamemodeLogic(bool dangerAhead, bool hazardAbove, bool hazardBelow) {
        // 1. Ship, Wave, or Swing (Continuous Flight / Vertical Control)
        if (m_player1->m_isShip || m_player1->m_isDart || m_player1->m_isSwing) {
            if (hazardBelow && !hazardAbove) {
                holdButton();
            } else if (hazardAbove) {
                releaseIfHolding();
            } else {
                // Gentle stabilization hover when no immediate spikes are detected
                if (m_player1->m_yVelocity < -1.5) {
                    holdButton();
                } else {
                    releaseIfHolding();
                }
            }
            return;
        }

        // 2. Cube, Robot, Ball, Spider, UFO (Discrete Jump / Orb / Gravity Flip)
        if (dangerAhead) {
            // Only jump if grounded (for Cube/Robot) or mid-air for UFO/Orbs
            if (m_player1->m_isOnGround || m_player1->m_isBird) {
                holdButton();
            }
        } else {
            releaseIfHolding();
        }
    }

    void holdButton() {
        if (!m_fields->isHolding) {
            m_player1->pushButton(PlayerButton::Jump);
            m_fields->isHolding = true;
        }
    }

    void releaseIfHolding() {
        if (m_fields->isHolding) {
            m_player1->releaseButton(PlayerButton::Jump);
            m_fields->isHolding = false;
        }
    }

    void resetLevel() {
        releaseIfHolding();
        PlayLayer::resetLevel();
    }
};
