#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace geode::prelude;

class FloatingBotButton : public CCLayer {
protected:
    CCScale9Sprite* m_bg = nullptr;
    CCLabelBMFont* m_label = nullptr;
    CCPoint m_touchStartPos;
    CCPoint m_nodeStartPos;
    bool m_isDragging = false;
    bool m_isTouching = false;

public:
    static FloatingBotButton* create() {
        auto ret = new FloatingBotButton();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool init() override {
        if (!CCLayer::init()) return false;
        setID("autoplayer-floating-btn"_spr);
        setTouchEnabled(true);
        setTouchMode(kCCTouchesOneByOne);
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        m_bg = CCScale9Sprite::create("GJ_square05.png");
        m_bg->setContentSize({54.f, 28.f});
        m_bg->setOpacity(210);
        addChild(m_bg);
        m_label = CCLabelBMFont::create("BOT", "bigFont.fnt");
        m_label->setScale(0.38f);
        m_bg->addChild(m_label);
        m_label->setPosition(m_bg->getContentSize() / 2);

        setPosition({
            Mod::get()->getSavedValue<float>("btn-x", 45.f),
            Mod::get()->getSavedValue<float>("btn-y", winSize.height - 65.f)
        });
        updateVisualState();
        return true;
    }

    void updateVisualState() {
        bool enabled = Mod::get()->getSettingValue<bool>("enabled");
        m_bg->setColor(enabled ? ccColor3B{60, 220, 110} : ccColor3B{50, 50, 60});
        m_label->setString(enabled ? "BOT: ON" : "BOT: OFF");
        m_label->setScale(0.32f);
        m_label->setPosition(m_bg->getContentSize() / 2);
    }

    bool isTouchInside(CCTouch* touch) {
        CCPoint p = convertToNodeSpace(touch->getLocation());
        CCSize s = m_bg->getContentSize();
        return CCRect{-s.width / 2, -s.height / 2, s.width, s.height}.containsPoint(p);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!isVisible() || !isTouchInside(touch)) return false;
        m_isTouching = true;
        m_isDragging = false;
        m_touchStartPos = touch->getLocation();
        m_nodeStartPos = getPosition();
        m_bg->setScale(0.92f);
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_isTouching) return;
        CCPoint delta = touch->getLocation() - m_touchStartPos;
        if (ccpLength(delta) > 6.f) m_isDragging = true;
        if (m_isDragging) {
            auto size = CCDirector::sharedDirector()->getWinSize();
            CCPoint p = m_nodeStartPos + delta;
            p.x = std::clamp(p.x, 30.f, size.width - 30.f);
            p.y = std::clamp(p.y, 20.f, size.height - 20.f);
            setPosition(p);
        }
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (!m_isTouching) return;
        m_isTouching = false;
        m_bg->setScale(1.f);
        if (m_isDragging) {
            Mod::get()->setSavedValue("btn-x", getPositionX());
            Mod::get()->setSavedValue("btn-y", getPositionY());
        } else {
            bool enabled = Mod::get()->getSettingValue<bool>("enabled");
            Mod::get()->setSettingValue("enabled", !enabled);
            updateVisualState();
        }
    }

    void ccTouchCancelled(CCTouch*, CCEvent*) override {
        m_isTouching = false;
        m_isDragging = false;
        m_bg->setScale(1.f);
    }
};

class $modify(BotMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (!OverlayManager::get()->getChildByID("autoplayer-floating-btn"_spr))
            OverlayManager::get()->addChild(FloatingBotButton::create(), 100);
        return true;
    }
};

// Trajectories are estimates from live player position and measured movement.
// A red X denotes an estimated hazard overlap; this is not exact game physics.
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Forecast {
        bool collision = false;
        float collisionTime = 0.f;
        CCPoint collisionPoint = CCPoint(0, 0);
    };

    struct Fields {
        bool isHolding = false;
        bool havePreviousSample = false;
        float previousPlayerX = 0.f;
        float horizontalSpeed = 0.f;
        float gravity = -900.f;
        float nearestHazardX = 0.f;
        int hazardsAhead = 0;
        int orbsAhead = 0;
        Forecast noClickResult;
        Forecast clickResult;
        GameObject* triggeredOrb = nullptr;
        CCLabelBMFont* debugLabel = nullptr;
        CCDrawNode* noClickDraw = nullptr;
        CCDrawNode* clickDraw = nullptr;
    };

    bool isOrb(GameObject* obj) {
        if (!obj) return false;
        switch (obj->m_objectID) {
            case 36: case 84: case 141: case 1022:
            case 1333: case 1704: case 1751: case 1816:
                return true;
            default:
                return false;
        }
    }

    void ensureOverlays() {
        if (!m_fields->debugLabel) {
            auto label = CCLabelBMFont::create("BOT", "chatFont.fnt");
            if (label) {
                label->setScale(0.42f);
                label->setAnchorPoint({0.f, 1.f});
                label->setPosition({8.f, CCDirector::sharedDirector()->getWinSize().height - 8.f});
                addChild(label, 9999);
                m_fields->debugLabel = label;
            }
        }
        if (!m_fields->noClickDraw) {
            m_fields->noClickDraw = CCDrawNode::create();
            if (m_fields->noClickDraw) addChild(m_fields->noClickDraw, 9997);
        }
        if (!m_fields->clickDraw) {
            m_fields->clickDraw = CCDrawNode::create();
            if (m_fields->clickDraw) addChild(m_fields->clickDraw, 9998);
        }
    }

    bool pointHitsHazard(const CCPoint& p, const std::vector<CCPoint>& hazards) {
        for (const auto& h : hazards) {
            if (std::abs(p.x - h.x) < 24.f && std::abs(p.y - h.y) < 42.f)
                return true;
        }
        return false;
    }

    Forecast drawScenario(CCDrawNode* draw, const CCPoint& start, float initialVy,
                          bool simulateClick, bool grounded,
                          const std::vector<CCPoint>& hazards, const ccColor4F& color,
                          bool visible) {
        Forecast result;
        if (!draw) return result;
        draw->clear();
        draw->setVisible(visible);

        constexpr int steps = 30;
        constexpr float stepTime = 0.04f;
        constexpr float estimatedJumpImpulse = 600.f;
        float vy = initialVy + ((simulateClick && grounded) ? estimatedJumpImpulse : 0.f);
        CCPoint previous = start;

        for (int i = 1; i <= steps; ++i) {
            float t = i * stepTime;
            float y = start.y + vy * t + 0.5f * m_fields->gravity * t * t;
            // A grounded no-click scenario stays on its current floor.
            if (grounded && !simulateClick) y = start.y;
            // Keep a jumping path from falling below the starting floor in this estimate.
            if (grounded && simulateClick) y = std::max(start.y, y);

            CCPoint next{start.x + m_fields->horizontalSpeed * t, y};
            if (visible) draw->drawSegment(previous, next, 2.f, color);
            if (!result.collision && pointHitsHazard(next, hazards)) {
                result.collision = true;
                result.collisionTime = t;
                result.collisionPoint = next;
            }
            previous = next;
        }

        if (visible && result.collision) {
            constexpr float markSize = 7.f;
            const CCPoint& mark = result.collisionPoint;
            ccColor4F red{1.f, 0.05f, 0.05f, 1.f};
            draw->drawSegment({mark.x - markSize, mark.y - markSize},
                              {mark.x + markSize, mark.y + markSize}, 3.f, red);
            draw->drawSegment({mark.x - markSize, mark.y + markSize},
                              {mark.x + markSize, mark.y - markSize}, 3.f, red);
        }
        return result;
    }

    void clearForecast() {
        if (m_fields->noClickDraw) {
            m_fields->noClickDraw->clear();
            m_fields->noClickDraw->setVisible(false);
        }
        if (m_fields->clickDraw) {
            m_fields->clickDraw->clear();
            m_fields->clickDraw->setVisible(false);
        }
        m_fields->noClickResult = {};
        m_fields->clickResult = {};
    }

    void updateDebug(const CCPoint& p, const char* decision) {
        if (!m_fields->debugLabel) return;
        bool visible = Mod::get()->getSettingValue<bool>("debug-overlay");
        m_fields->debugLabel->setVisible(visible);
        if (!visible) return;
        auto status = [](const Forecast& f) { return f.collision ? "X" : "SAFE"; };
        std::string text = fmt::format(
            "BOT {} HOLD {}\nCube X {:.1f} Y {:.1f} speed {:.1f}\nHazards {} nearest dx {:.1f}\nBLUE no-click {}  ORANGE click {}\nChoice: {}",
            Mod::get()->getSettingValue<bool>("enabled") ? "ON" : "OFF",
            m_fields->isHolding ? "YES" : "NO", p.x, p.y, m_fields->horizontalSpeed,
            m_fields->hazardsAhead, m_fields->nearestHazardX,
            status(m_fields->noClickResult), status(m_fields->clickResult), decision);
        m_fields->debugLabel->setString(text.c_str());
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        ensureOverlays();
        if (!m_player1) {
            clearForecast();
            releaseIfHolding();
            return;
        }

        CCPoint playerPos = m_player1->getPosition();
        if (m_player1->m_isDead) {
            clearForecast();
            m_fields->havePreviousSample = false;
            m_fields->horizontalSpeed = 0.f;
            m_fields->triggeredOrb = nullptr;
            releaseIfHolding();
            updateDebug(playerPos, "waiting for reset");
            return;
        }

        // Recompute speed from the cube's actual displacement on every game update.
        if (dt > 0.f && m_fields->havePreviousSample) {
            m_fields->horizontalSpeed = (playerPos.x - m_fields->previousPlayerX) / dt;
        }
        m_fields->previousPlayerX = playerPos.x;
        m_fields->havePreviousSample = true;

        float lookahead = Mod::get()->getSettingValue<float>("lookahead-distance");
        std::vector<CCPoint> hazards;
        bool dangerAhead = false;
        bool hazardAbove = false;
        bool hazardBelow = false;
        GameObject* orbToHit = nullptr;
        float nearestOrbX = std::numeric_limits<float>::max();
        m_fields->hazardsAhead = 0;
        m_fields->orbsAhead = 0;
        m_fields->nearestHazardX = lookahead;

        if (m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isDisabled) continue;
                CCPoint objPos = obj->getPosition();
                float dx = objPos.x - playerPos.x;

                if (obj->m_objectType == GameObjectType::Hazard && dx >= -15.f && dx <= lookahead) {
                    ++m_fields->hazardsAhead;
                    hazards.push_back(objPos);
                    m_fields->nearestHazardX = std::min(m_fields->nearestHazardX, dx);
                    float dy = objPos.y - playerPos.y;
                    if (std::abs(dy) < 42.f) {
                        dangerAhead = true;
                        if (dy >= 0.f) hazardAbove = true;
                        else hazardBelow = true;
                    }
                }

                if (isOrb(obj) && dx >= -12.f && dx <= 36.f &&
                    std::abs(objPos.y - playerPos.y) <= 55.f) {
                    ++m_fields->orbsAhead;
                    if (dx < nearestOrbX) {
                        nearestOrbX = dx;
                        orbToHit = obj;
                    }
                }
            }
        }

        bool preview = Mod::get()->getSettingValue<bool>("trajectory-preview");
        bool enabled = Mod::get()->getSettingValue<bool>("enabled");
        bool vehicle = m_player1->m_isShip || m_player1->m_isDart || m_player1->m_isSwing;

        if (!vehicle && m_fields->noClickDraw && m_fields->clickDraw) {
            bool grounded = m_player1->m_isOnGround || m_player1->m_isBird;
            float vy = m_player1->m_yVelocity;
            m_fields->noClickResult = drawScenario(
                m_fields->noClickDraw, playerPos, vy, false, grounded, hazards,
                {0.15f, 0.65f, 1.f, 0.95f}, preview);
            m_fields->clickResult = drawScenario(
                m_fields->clickDraw, playerPos, vy, true, grounded, hazards,
                {1.f, 0.55f, 0.12f, 0.95f}, preview);
        } else {
            clearForecast();
        }

        if (!enabled || m_hasCompletedLevel) {
            m_fields->triggeredOrb = nullptr;
            releaseIfHolding();
            updateDebug(playerPos, "inactive");
            return;
        }

        if (orbToHit) {
            if (m_fields->triggeredOrb != orbToHit) {
                releaseIfHolding();
                m_fields->triggeredOrb = orbToHit;
                holdButton();
            }
            updateDebug(playerPos, "orb");
            return;
        }
        m_fields->triggeredOrb = nullptr;

        const char* decision = "mode logic";
        if (!vehicle) {
            bool noClickSafe = !m_fields->noClickResult.collision;
            bool clickSafe = !m_fields->clickResult.collision;
            bool chooseClick = false;

            if (noClickSafe && clickSafe) {
                chooseClick = false;
                decision = "no-click (both safe)";
            } else if (noClickSafe) {
                chooseClick = false;
                decision = "no-click (safe)";
            } else if (clickSafe) {
                chooseClick = true;
                decision = "click (safe)";
            } else {
                // Neither candidate avoids death in this estimate; pick whichever lasts longer.
                chooseClick = m_fields->clickResult.collisionTime > m_fields->noClickResult.collisionTime;
                decision = chooseClick ? "click (both hit, later)" : "no-click (both hit, later)";
            }

            if (chooseClick) holdButton();
            else releaseIfHolding();
        } else {
            handleGamemodeLogic(dangerAhead, hazardAbove, hazardBelow);
        }
        updateDebug(playerPos, decision);
    }

    void handleGamemodeLogic(bool dangerAhead, bool hazardAbove, bool hazardBelow) {
        if (m_player1->m_isShip || m_player1->m_isDart || m_player1->m_isSwing) {
            if (hazardBelow && !hazardAbove) holdButton();
            else if (hazardAbove) releaseIfHolding();
            else if (m_player1->m_yVelocity < -1.5f) holdButton();
            else releaseIfHolding();
            return;
        }
        if (dangerAhead) {
            if (m_player1->m_isOnGround || m_player1->m_isBird) holdButton();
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
        if (m_fields->isHolding && m_player1) {
            m_player1->releaseButton(PlayerButton::Jump);
            m_fields->isHolding = false;
        }
    }

    void resetLevel() {
        m_fields->triggeredOrb = nullptr;
        m_fields->havePreviousSample = false;
        m_fields->horizontalSpeed = 0.f;
        clearForecast();
        releaseIfHolding();
        PlayLayer::resetLevel();
    }
};
