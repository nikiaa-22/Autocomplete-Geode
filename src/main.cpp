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
        // High touch priority so it captures clicks before game layers
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);

        auto winSize = CCDirector::sharedDirector()->getWinSize();

        // Compact pill-shaped button background
        m_bg = CCScale9Sprite::create("GJ_square05.png");
        m_bg->setContentSize({ 54.f, 28.f });
        m_bg->setOpacity(210);
        this->addChild(m_bg);

        m_label = CCLabelBMFont::create("BOT", "bigFont.fnt");
        m_label->setScale(0.38f);
        m_bg->addChild(m_label);
        m_label->setPosition(m_bg->getContentSize() / 2);

        // Default position: top-left corner below pause/back buttons
        float savedX = Mod::get()->getSavedValue<float>("btn-x", 45.f);
        float savedY = Mod::get()->getSavedValue<float>("btn-y", winSize.height - 65.f);
        this->setPosition({ savedX, savedY });

        updateVisualState();
        return true;
    }

    void updateVisualState() {
        bool enabled = Mod::get()->getSettingValue<bool>("enabled");
        if (enabled) {
            m_bg->setColor({ 60, 220, 110 }); // Neon green when active
            m_label->setString("BOT: ON");
        } else {
            m_bg->setColor({ 50, 50, 60 });   // Dark Eclipse-style slate when off
            m_label->setString("BOT: OFF");
        }
        m_label->setScale(0.32f);
        m_label->setPosition(m_bg->getContentSize() / 2);
    }

    bool isTouchInside(CCTouch* touch) {
        CCPoint localPos = this->convertToNodeSpace(touch->getLocation());
        CCSize size = m_bg->getContentSize();
        CCRect rect = { -size.width / 2, -size.height / 2, size.width, size.height };
        return rect.containsPoint(localPos);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent* event) override {
        if (!this->isVisible() || !isTouchInside(touch)) return false;

        m_isTouching = true;
        m_isDragging = false;
        m_touchStartPos = touch->getLocation();
        m_nodeStartPos = this->getPosition();
        m_bg->setScale(0.92f); // Subtle press feedback
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent* event) override {
        if (!m_isTouching) return;

        CCPoint delta = touch->getLocation() - m_touchStartPos;
        if (ccpLength(delta) > 6.0f) {
            m_isDragging = true;
        }

        if (m_isDragging) {
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            CCPoint newPos = m_nodeStartPos + delta;

            // Clamp inside screen borders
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
            // Save dragged position so it stays where you put it
            Mod::get()->setSavedValue("btn-x", this->getPositionX());
            Mod::get()->setSavedValue("btn-y", this->getPositionY());
        } else {
            // Short tap toggles the AutoPlayer on/off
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

// Inject the floating button into Geode's persistent OverlayManager once on startup
class $modify(BotMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        if (!OverlayManager::get()->getChildByID("autoplayer-floating-btn"_spr)) {
            auto btn = FloatingBotButton::create();
            OverlayManager::get()->addChild(btn, 100);
        }
        return true;
    }
};

// =========================================================
// 2. AUTOPLAYER BOT LOGIC
// =========================================================
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!Mod::get()->getSettingValue<bool>("enabled")) {
            releaseIfHolding();
            return;
        }

        if (!m_player1 || m_player1->m_isDead || m_hasCompletedLevel) {
            releaseIfHolding();
            return;
        }

        float lookahead = Mod::get()->getSettingValue<double>("lookahead-distance");
        CCPoint playerPos = m_player1->getPosition();

        bool dangerAhead = false;
        bool hazardAbove = false;
        bool hazardBelow = false;

        if (m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isDisabled) continue;

                CCPoint objPos = obj->getPosition();
                float dx = objPos.x - playerPos.x;

                if (dx < -15.0f || dx > lookahead) continue;

                if (obj->m_objectType == GameObjectType::Hazard) {
                    float dy = objPos.y - playerPos.y;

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
        if (m_player1->m_isShip || m_player1->m_isDart || m_player1->m_isSwing) {
            if (hazardBelow && !hazardAbove) {
                holdButton();
            } else if (hazardAbove) {
                releaseIfHolding();
            } else {
                if (m_player1->m_yVelocity < -1.5) {
                    holdButton();
                } else {
                    releaseIfHolding();
                }
            }
            return;
        }

        if (dangerAhead) {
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
