#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <unordered_set>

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
        if (enabled) {
            m_bg->setColor({ 60, 220, 110 });
            m_label->setString("BOT: ON");
        } else {
            m_bg->setColor({ 50, 50, 60 });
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
        m_bg->setScale(0.92f);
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
            auto btn = FloatingBotButton::create();
            OverlayManager::get()->addChild(btn, 100);
        }
        return true;
    }
};

// =========================================================
// 2. AUTOPLAYER BOT LOGIC (TIMED SPIKES + ORB CLICKING)
// =========================================================
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
        int orbClickTimer = 0;
        std::unordered_set<GameObject*> clickedOrbs;
    };

    bool isJumpOrb(GameObject* obj) {
        if (obj->m_objectType == GameObjectType::Orb) return true;

        // Fallback ID check for standard 2.2 orbs
        switch (obj->m_objectID) {
            case 36:   // Yellow Orb
            case 84:   // Blue Orb
            case 141:  // Pink Orb
            case 1022: // Green Orb
            case 1330: // Red Orb
            case 1333: // Black Orb
            case 1704: // Green Dash Orb
            case 1751: // Pink Dash Orb
            case 2903: // Spider Orb
                return true;
            default:
                return false;
        }
    }

    bool isDashOrb(int id) {
        return id == 1704 || id == 1751;
    }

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

        // Convert the slider (40..200, default 95) into a tighter time-based reaction lead
        // Default 95 -> ~0.175s ahead (~54 units at 1x speed, scaling up automatically at 2x/3x/4x)
        float sliderVal = Mod::get()->getSettingValue<double>("lookahead-distance");
        float reactionTime = (sliderVal / 95.0f) * 0.175f;
        float speedMultiplier = m_player1->m_playerSpeed > 0.1f ? m_player1->m_playerSpeed : 1.0f;
        float spikeLookahead = 311.58f * speedMultiplier * reactionTime;

        CCPoint playerPos = m_player1->getPosition();

        bool dangerAhead = false;
        bool hazardAbove = false;
        bool hazardBelow = false;
        GameObject* targetOrb = nullptr;

        if (m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isDisabled) continue;

                CCPoint objPos = obj
