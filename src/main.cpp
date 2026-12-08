#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>

using namespace geode::prelude;

// =========================================================
// 1. FLOATING ECLIPSE-STYLE OVERLAY BUTTON
// =========================================================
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
        this->setID("autoplayer-floating-btn"_spr);
        this->setTouchEnabled(true);
        this->setTouchMode(kCCTouchesOneByOne);
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        m_bg = CCScale9Sprite::create("GJ_square05.png");
        m_bg->setContentSize({ 54.f, 28.f });
        m_bg->setOpacity(210);
        this->addChild(m_bg);
        m_label = CCLabelBMFont::create("BOT", "bigFont.fnt");
        m_label->setScale(0.38f);
        m_bg->addChild(m_label);
        m_label->setPosition(m_bg->getContentSize() / 2);

        float savedX = Mod::get()->getSavedValue<float>("btn-x", 45.f);
        float savedY = Mod::get()->getSavedValue<float>("btn-y", winSize.height - 65.f);
        this->setPosition({ savedX, savedY });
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
        CCPoint localPos = this->convertToNodeSpace(touch->getLocation());
        CCSize size = m_bg->getContentSize();
        return CCRect{-size.width / 2, -size.height / 2, size.width, size.height}.containsPoint(localPos);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent* event) override {
        if (!this->isVisible() || !isTouchInside(touch)) return false;
        m_isTouching = true;
        m_isDragging = false;
        m_touchStartPos = touch->getLocation();
        m_nodeStartPos = this->getPosition();
        m_bg->setScale(0.92f);
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent* event) override {
        if (!m_isTouching) return;
        CCPoint delta = touch->getLocation() - m_touchStartPos;
        if (ccpLength(delta) > 6.0f) m_isDragging = true;
        if (m_isDragging) {
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            CCPoint newPos = m_nodeStartPos + delta;
            newPos.x = std::clamp(newPos.x, 30.f, winSize.width - 30.f);
            newPos.y = std::clamp(newPos.y, 20.f, winSize.height - 20.f);
            this->setPosition(newPos);
        }
    }

    void ccTouchEnded(CCTouch* touch, CCEvent* event) override {
        if (!m_isTouching) return;
        m_isTouching = false;
        m_bg->setScale(1.0f);
        if (m_isDragging) {
            Mod::get()->setSavedValue("btn-x", this->getPositionX());
            Mod::get()->setSavedValue("btn-y", this->getPositionY());
        } else {
            bool current = Mod::get()->getSettingValue<bool>("enabled");
            Mod::get()->setSettingValue("enabled", !current);
            updateVisualState();
        }
    }

    void ccTouchCancelled(CCTouch* touch, CCEvent* event) override {
        m_isTouching = false;
        m_isDragging = false;
        m_bg->setScale(1.0f);
    }
};

class $modify(BotMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (!OverlayManager::get()->getChildByID("autoplayer-floating-btn"_spr)) {
            OverlayManager::get()->addChild(FloatingBotButton::create(), 100);
        }
        return true;
    }
};

// =========================================================
// 2. PREDICTIVE AUTOPLAYER + OPTIONAL TRAJECTORY PREVIEW
// =========================================================
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
        float previousPlayerX = 0.f;
        float horizontalSpeed = 0.f;
        float nearestHazardX = 0.f;
        float nearestHazardY = 0.f;
        int hazardsAhead = 0;
        int orbsAhead = 0;
        GameObject* triggeredOrb = nullptr;
        CCLabelBMFont* debugLabel = nullptr;
        CCDrawNode* trajectoryDraw = nullptr;
    };

    bool isOrb(GameObject* obj) {
        if (!obj) return false;
        switch (obj->m_objectID) {
            case 36: case 84: case 141: case 1022:
            case 1333: case 1704: case 1751: case 1816:
                return true;
            default: return false;
        }
    }

    void ensureOverlays() {
        if (!m_fields->debugLabel) {
            auto label = CCLabelBMFont::create("BOT", "chatFont.fnt");
            if (label) {
                label->setScale(0.42f);
                label->setAnchorPoint({0.f, 1.f});
                label->setPosition({8.f, CCDirector::sharedDirector()->getWinSize().height - 8.f});
                this->addChild(label, 9999);
                m_fields->debugLabel = label;
            }
        }
        if (!m_fields->trajectoryDraw) {
            m_fields->trajectoryDraw = CCDrawNode::create();
            if (m_fields->trajectoryDraw) this->addChild(m_fields->trajectoryDraw, 9998);
        }
    }

    void drawPredictedTrajectory(const CCPoint& playerPos, float verticalSpeed) {
        ensureOverlays();
        if (!m_fields->trajectoryDraw) return;
        auto draw = m_fields->trajectoryDraw;
        draw->clear();
        bool visible = Mod::get()->getSettingValue<bool>("trajectory-preview");
        draw->setVisible(visible);
        if (!visible) return;

        // A short constant-velocity projection for visualization and hazard checks.
        // It is an estimate, not a full Geometry Dash physics simulation.
        constexpr int steps = 18;
        constexpr float stepTime = 0.06f;
        constexpr float gravity = -900.f;
        CCPoint previous = playerPos;
        for (int i = 1; i <= steps; ++i) {
            float t = i * stepTime;
            CCPoint next = {
                playerPos.x + m_fields->horizontalSpeed * t,
                playerPos.y + verticalSpeed * t + 0.5f * gravity * t * t
            };
            draw->drawSegment(previous, next, 1.5f, {0.1f, 0.9f, 1.f, 0.8f});
            previous = next;
        }
    }

    bool hazardOnProjectedPath(GameObject* hazard, const CCPoint& playerPos, float verticalSpeed) {
        if (!hazard) return false;
        CCPoint hazardPos = hazard->getPosition();
        constexpr int steps = 18;
        constexpr float stepTime = 0.06f;
        constexpr float gravity = -900.f;
        for (int i = 1; i <= steps; ++i) {
            float t = i * stepTime;
            float projectedX = playerPos.x + m_fields->horizontalSpeed * t;
            float projectedY = playerPos.y + verticalSpeed * t + 0.5f * gravity * t * t;
            if (std::abs(projectedX - hazardPos.x) < 24.f && std::abs(projectedY - hazardPos.y) < 42.f) {
                return true;
            }
        }
        return false;
    }

    void updateDebug(bool danger, bool orbActive, const CCPoint& playerPos) {
        ensureOverlays();
        if (!m_fields->debugLabel) return;
        bool visible = Mod::get()->getSettingValue<bool>("debug-overlay");
        m_fields->debugLabel->setVisible(visible);
        if (!visible) return;
        std::string text = fmt::format(
            "BOT {}  HOLD {}\nX {:.1f} Y {:.1f}\nHazards {} nearest dx {:.1f}\nOrbs {}  Forecast {}",
            Mod::get()->getSettingValue<bool>("enabled") ? "ON" : "OFF",
            m_fields->isHolding ? "YES" : "NO", playerPos.x, playerPos.y,
            m_fields->hazardsAhead, m_fields->nearestHazardX, m_fields->orbsAhead,
            orbActive ? "ORB" : (danger ? "DANGER" : "CLEAR"));
        m_fields->debugLabel->setString(text.c_str());
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        ensureOverlays();
        if (!m_player1) {
            if (m_fields->trajectoryDraw) m_fields->trajectoryDraw->setVisible(false);
            releaseIfHolding();
            return;
        }

        CCPoint playerPos = m_player1->getPosition();
        if (dt > 0.f && m_fields->previousPlayerX != 0.f) {
            m_fields->horizontalSpeed = (playerPos.x - m_fields->previousPlayerX) / dt;
        }
        m_fields->previousPlayerX = playerPos.x;
        drawPredictedTrajectory(playerPos, m_player1->m_yVelocity);

        if (!Mod::get()->getSettingValue<bool>("enabled") || m_player1->m_isDead || m_hasCompletedLevel) {
            m_fields->triggeredOrb = nullptr;
            releaseIfHolding();
            updateDebug(false, false, playerPos);
            return;
        }

        float lookahead = Mod::get()->getSettingValue<float>("lookahead-distance");
        bool dangerAhead = false;
        bool hazardAbove = false;
        bool hazardBelow = false;
        GameObject* orbToHit = nullptr;
        float nearestOrbX = std::numeric_limits<float>::max();
        m_fields->hazardsAhead = 0;
        m_fields->orbsAhead = 0;
        m_fields->nearestHazardX = lookahead;
        m_fields->nearestHazardY = 0.f;

        if (m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isDisabled) continue;
                CCPoint objPos = obj->getPosition();
                float dx = objPos.x - playerPos.x;
                if (obj->m_objectType == GameObjectType::Hazard && dx >= -15.f && dx <= lookahead) {
                    float dy = objPos.y - playerPos.y;
                    ++m_fields->hazardsAhead;
                    m_fields->nearestHazardX = std::min(m_fields->nearestHazardX, dx);
                    if (std::abs(dy) < 42.f) {
                        dangerAhead = true;
                        m_fields->nearestHazardX = dx;
                        m_fields->nearestHazardY = dy;
                        if (dy >= 0.f) hazardAbove = true;
                        else hazardBelow = true;
                    }
                    if (hazardOnProjectedPath(obj, playerPos, m_player1->m_yVelocity)) {
                        dangerAhead = true;
                        if (dy >= 0.f) hazardAbove = true;
                        else hazardBelow = true;
                    }
                }
                if (isOrb(obj) && dx >= -12.f && dx <= 36.f && std::abs(objPos.y - playerPos.y) <= 55.f) {
                    ++m_fields->orbsAhead;
                    if (dx < nearestOrbX) { nearestOrbX = dx; orbToHit = obj; }
                }
            }
        }

        if (orbToHit) {
            if (m_fields->triggeredOrb != orbToHit) {
                releaseIfHolding();
                m_fields->triggeredOrb = orbToHit;
                holdButton();
            }
            updateDebug(dangerAhead, true, playerPos);
            return;
        }
        m_fields->triggeredOrb = nullptr;
        handleGamemodeLogic(dangerAhead, hazardAbove, hazardBelow);
        updateDebug(dangerAhead, false, playerPos);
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
        } else releaseIfHolding();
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
        m_fields->previousPlayerX = 0.f;
        m_fields->horizontalSpeed = 0.f;
        if (m_fields->trajectoryDraw) m_fields->trajectoryDraw->clear();
        releaseIfHolding();
        PlayLayer::resetLevel();
    }
};
