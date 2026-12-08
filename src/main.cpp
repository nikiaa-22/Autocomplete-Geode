#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "Planner.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------------------
// Floating ON/OFF button
// ---------------------------------------------------------------------------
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

    // FIX: register exactly once. The old code registered a delegate in init()
    // AND let CCLayer register one, so every tap fired twice and toggled the
    // bot on then immediately off again.
    void registerWithTouchDispatcher() override {
        CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);
    }

    bool init() override {
        if (!CCLayer::init()) return false;
        setID("autoplayer-floating-btn"_spr);
        setTouchMode(kCCTouchesOneByOne);
        setTouchEnabled(true);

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


// ---------------------------------------------------------------------------
// PlayLayer hook
// ---------------------------------------------------------------------------
using namespace tb;

namespace {
    bool diesWithin(S s, int n) {
        for (int i = 0; i < n; ++i) if (!stepGen(s, false)) return true;
        return false;
    }

    // Roll the cached inputs forward; false if they would now kill the player (new hazard).
    bool verifyCached(S s, int frames) {
        for (int i = 0; i < frames; ++i) {
            bool h;
            if (!cacheHoldAt(s.x, s.mode, h)) return true;
            if (!stepGen(s, h)) return false;
        }
        return true;
    }

    // 4th trajectory: run with no input until an orb can be touched, then press it and continue.
    bool orbForkPath(S s, int H, std::vector<CCPoint>& pts) {
        pts.push_back({s.x, s.y});
        bool forked = false;
        for (int f = 0; f < H; ++f) {
            bool press = false;
            if (!forked && !s.ground && orbCand(s)) { press = true; forked = true; }
            if (!stepGen(s, press)) return true;
            pts.push_back({s.x, s.y});
        }
        return false;
    }

    std::string levelKey(GJGameLevel* l) {
        if (!l) return "";
        std::string name = std::string(l->m_levelName);
        return fmt::format("{}-{:x}", (int)l->m_levelID.value(), (unsigned)(std::hash<std::string>{}(name) & 0xffffffffu));
    }

    void readTunables() {
        auto m = Mod::get();
        g_tun.startGuardTicks = (int)m->getSettingValue<int64_t>("start-guard-ticks");
        g_tun.coinRouting = m->getSettingValue<bool>("coin-routing");
        g_tun.useCache = m->getSettingValue<bool>("use-level-cache");
        g_tun.learning = m->getSettingValue<bool>("learning");
        g_tun.longHorizon = (int)m->getSettingValue<int64_t>("long-horizon");
        g_tun.closeOverhead = (float)m->getSettingValue<double>("close-overhead");
    }
}

class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
        bool tapPending = false;
        float lastJumpX = -1e9f;
        CCLabelBMFont* debugLabel = nullptr;
        CCDrawNode* draw = nullptr;

        // health / initialisation
        bool worldReady = false;
        int worldRetries = 0;
        void* levelPtr = nullptr;
        int stallTicks = 0;
        int holdTicks = 0;
        float lastX = -1e9f;
        int ticks = 0;                 // ticks since the (re)start, for the start guard

        // frame-to-frame tracking
        bool havePrev = false, havePrevD = false, prevGrounded = false, prevHoldDec = false, prevEdge = false;
        int prevMode = -1, prevG = 1;
        float prevX = 0.f, prevY = 0.f, prevD = 0.f;
        int lastDySign = 0, stuckFrames = 0, holdAge = 0;
        int dir = 1;

        // orbs / dash
        int lastOrb = -1;
        bool dashActive = false, dashFlip = false, prevDashHold = false;
        int dashT = 0, dashOrb = -1;
        float dashAng = 0.f;

        int curPat = 0;

        // debug
        std::string source = "-";
        std::string info;
        int planDepth = 0;
        bool planDies = false;
        bool tunnelTight = false;
        int noClickScore = 0, clickScore = 0;
    };

    // ------------------------------------------------------------ setup / health
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        m_fields->worldReady = false;      // built (and verified) by ensureReady()
        ensureReady();
    }

    void ensureOverlays() {
        auto f = m_fields.self();
        if (!f->debugLabel || !f->debugLabel->getParent()) {
            auto label = CCLabelBMFont::create("BOT", "chatFont.fnt");
            if (label) {
                label->setScale(0.4f);
                label->setAnchorPoint({0.f, 1.f});
                label->setPosition({8.f, CCDirector::sharedDirector()->getWinSize().height - 8.f});
                addChild(label, 9999);
                f->debugLabel = label;
            }
        }
        if (m_objectLayer && (!f->draw || !f->draw->getParent())) {
            f->draw = CCDrawNode::create();
            if (f->draw) m_objectLayer->addChild(f->draw, 9998);
        }
    }

    // Explicit start-up / state health check: (re)build the world whenever it is missing,
    // empty (missed hook) or belongs to another level, and re-create dropped overlay nodes.
    void ensureReady() {
        auto f = m_fields.self();
        bool levelChanged = f->levelPtr != (void*)m_level;
        bool empty = g_boxes.empty() && m_objects && m_objects->count() > 0 && f->worldRetries < 3;
        if (!f->worldReady || levelChanged || empty) {
            buildWorld(this);
            f->worldReady = true;
            f->levelPtr = (void*)m_level;
            if (g_boxes.empty()) ++f->worldRetries; else f->worldRetries = 0;
            g_floorY = cfg::DEFAULT_FLOOR;
            g_ceilY = cfg::NO_BOUND;
            g_killY = -1e9f;
            if (levelChanged || g_cacheKey.empty()) loadCache(levelKey(m_level));
            clearLearning();
            softReset();
        }
        ensureOverlays();
    }

    // Fresh attempt / checkpoint respawn: drop every stale flag.
    void softReset() {
        auto f = m_fields.self();
        f->havePrev = false; f->havePrevD = false;
        f->prevHoldDec = false; f->prevEdge = false;
        f->holdAge = 0; f->stuckFrames = 0; f->lastDySign = 0; f->stallTicks = 0; f->holdTicks = 0;
        f->ticks = 0; f->lastOrb = -1; f->curPat = 0; f->tapPending = false;
        f->dashActive = false; f->dashT = 0; f->dashOrb = -1; f->prevDashHold = false;
        f->dir = 1; f->lastX = -1e9f;
        f->source = "-";
        traceReset();
        g_hist.clear();
        g_cacheOK = true;
    }

    void clearDraw() {
        if (m_fields->draw) { m_fields->draw->clear(); m_fields->draw->setVisible(false); }
    }

    // ------------------------------------------------------------ input
    void holdButton() {
        if (!m_fields->isHolding) {
            this->handleButton(true, static_cast<int>(PlayerButton::Jump), true);
            m_fields->isHolding = true;
        }
    }
    void releaseIfHolding() {
        if (m_fields->isHolding) {
            this->handleButton(false, static_cast<int>(PlayerButton::Jump), true);
            m_fields->isHolding = false;
        }
    }
    void tapJump(float x) {
        holdButton();
        m_fields->tapPending = true;
        m_fields->lastJumpX = x;
    }
    void setHold(bool want) { if (want) holdButton(); else releaseIfHolding(); }

    // ------------------------------------------------------------ physics learning
    void learnPhysics(const S& s, bool grounded, float dt, float frames) {
        auto f = m_fields.self();
        if (!f->havePrev || f->prevMode != s.mode || f->prevG != s.g || dt <= 0.004f) {
            f->havePrevD = false;
            return;
        }
        Phys& P = phys(s.mode, s.g);
        float d = (s.y - f->prevY) / frames;
        float dx = (s.x - f->prevX) * (float)s.dir;

        if (f->prevDashHold && f->dashActive && std::fabs(std::cos(f->dashAng)) > 0.3f && s.speed > 0.1f) {
            float m = (dx / frames) / (s.speed * std::fabs(std::cos(f->dashAng)));
            if (m > 1.f && m < 4.f) g_dashMult += (m - g_dashMult) * 0.25f;
        }
        if (s.mode == M_WAVE) {
            if (dx > 0.5f) {
                float r = (s.y - f->prevY) / dx;
                if (std::fabs(r) > 0.4f && std::fabs(r) < 4.f) {
                    if (f->prevHoldDec) learnVal(P.waveUp, P.n[3], r);
                    else learnVal(P.waveDown, P.n[4], r);
                }
            }
            return;
        }
        bool jumpedOff = f->prevGrounded && !grounded && f->prevHoldDec;
        if (s.mode == M_UFO && f->prevEdge && !grounded && d * (float)s.g > 0.f && std::fabs(d) < 20.f)
            learnVal(P.tapV, P.n[2], d);
        if (s.mode == M_ROBOT && jumpedOff && d * (float)s.g > 0.f && std::fabs(d) < 20.f)
            learnVal(P.tapV, P.n[2], d);

        bool free = !grounded && !f->prevGrounded && !f->prevEdge && !jumpedOff && !f->dashActive;
        if (free && f->havePrevD && frames > 0.5f) {
            float a = (d - f->prevD) / frames;
            if (std::fabs(a) < 3.f) {
                switch (s.mode) {
                    case M_SHIP:
                        if (f->prevHoldDec) learnVal(P.aHold, P.n[0], a); else learnVal(P.aRel, P.n[1], a);
                        break;
                    case M_ROBOT:
                        if (f->prevHoldDec && f->holdAge < P.holdMax) learnVal(P.aHold, P.n[0], a);
                        else learnVal(P.aRel, P.n[1], a);
                        break;
                    case M_UFO: case M_BALL: case M_SPIDER: case M_SWING:
                        learnVal(P.aRel, P.n[1], a);
                        break;
                    default: break;
                }
                if (s.mode != M_CUBE && std::fabs(a) < 0.03f && std::fabs(d) > 0.5f) {
                    if (d > 0.f) P.vMax += (d - P.vMax) * 0.25f; else P.vMin += (d - P.vMin) * 0.25f;
                }
            }
        }
        if (free && d > P.vMax) P.vMax = d;
        if (free && d < P.vMin) P.vMin = d;
    }

    // ------------------------------------------------------------ debug overlay
    void updateDebug(const S& s) {
        auto f = m_fields.self();
        if (!f->debugLabel) return;
        bool visible = Mod::get()->getSettingValue<bool>("debug-overlay");
        f->debugLabel->setVisible(visible);
        if (!visible) return;
        Phys& P = phys(s.mode, s.g);
        std::string text = fmt::format(
            "BOT {} {} g{} {} HOLD {} dir {}\nX {:.0f} Y {:.0f} vy {:.2f} tick {}/{}\nSource: {}  {}\nBLUE {}f  ORANGE {}f  plan depth {} {} tunnel {}\nCoins ahead {} (got {})  orbs {}  spans {}  dyn {}\nPhys aH {:.2f} aR {:.2f} tap {:.2f} wave {:.2f}/{:.2f} dash x{:.2f}\nLearned: deaths {} cells {} | cache {} @ {:.0f}{}",
            Mod::get()->getSettingValue<bool>("enabled") ? "ON" : "OFF", modeName(s.mode), s.g,
            s.ground ? "GROUND" : "AIR", f->isHolding ? "YES" : "NO", s.dir,
            s.x, s.y, s.vy, f->ticks, g_tun.startGuardTicks, f->source, f->info,
            f->noClickScore, f->clickScore, f->planDepth, f->planDies ? "(X)" : "(ok)", f->tunnelTight ? "TIGHT" : "-",
            g_planCoins.size(), pop32(s.coinMask), g_orbs.size(), g_spans.size(), g_dyn.size(),
            P.aHold, P.aRel, P.tapV, P.waveUp, P.waveDown, g_dashMult,
            g_deathCount, g_pen.size(), g_cache.size(), g_cacheEnd, g_cacheOK ? "" : " DESYNC");
        f->debugLabel->setString(text.c_str());
    }

    // ------------------------------------------------------------ main tick
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        initPhys();
        readTunables();
        ensureReady();

        auto f = m_fields.self();
        auto p = m_player1;
        if (!p) { clearDraw(); releaseIfHolding(); softReset(); return; }

        auto mod = Mod::get();
        bool enabled = mod->getSettingValue<bool>("enabled");
        bool preview = mod->getSettingValue<bool>("trajectory-preview");
        bool debug = mod->getSettingValue<bool>("debug-overlay");
        int H = (int)mod->getSettingValue<int64_t>("horizon");

        int mode = M_CUBE;
        if (p->m_isShip) mode = M_SHIP;
        else if (p->m_isBird) mode = M_UFO;
        else if (p->m_isBall) mode = M_BALL;
        else if (p->m_isDart) mode = M_WAVE;
        else if (p->m_isRobot) mode = M_ROBOT;
        else if (p->m_isSpider) mode = M_SPIDER;
        else if (p->m_isSwing) mode = M_SWING;
        int g = p->m_isUpsideDown ? -1 : 1;
        float sc = std::fabs(p->getScaleX());
        if (sc < 0.3f || sc > 2.5f) sc = 1.f;
        float half = (mode == M_WAVE ? 5.f : 15.f) * sc;
        float frames = std::clamp(dt * 60.f, 0.2f, 5.f);

        S s = makeState(p->getPositionX(), p->getPositionY(), 0.f, cfg::SPEED_UNIT * (float)p->m_playerSpeed,
                        false, f->isHolding, g, mode, half, f->holdAge, f->dir);

        if (p->m_isDead) {
            clearDraw();
            f->tapPending = false;
            releaseIfHolding();
            softReset();
            f->info = "waiting for reset";
            updateDebug(s);
            return;
        }

        // teleport / checkpoint respawn without a resetLevel call
        if (f->havePrev && std::fabs(s.x - f->prevX) > 200.f) softReset();

        if (f->tapPending) {
            releaseIfHolding();
            f->tapPending = false;
            s.held = false;
        }

        if (f->havePrev && dt > 0.004f) {
            float dx = s.x - f->prevX;
            if (std::fabs(dx) > 0.5f) f->dir = dx > 0.f ? 1 : -1;
        }
        s.dir = f->dir;

        // stall / stale-flag guards (the bot must never sit silently on stale state)
        if (std::fabs(s.x - f->lastX) < 0.01f && dt > 0.004f) ++f->stallTicks; else f->stallTicks = 0;
        f->lastX = s.x;
        if (f->stallTicks > 180) { releaseIfHolding(); softReset(); }
        if (f->isHolding) ++f->holdTicks; else f->holdTicks = 0;
        if (f->holdTicks > 900) { releaseIfHolding(); f->holdTicks = 0; }
        ++f->ticks;

        refreshDynamics(frames);                              // moving / animated objects

        if (f->havePrev && f->prevMode == mode && f->prevG == g && dt > 0.004f)
            s.vy = (s.y - f->prevY) / frames;

        bool grounded = p->m_isOnGround;
        float launch = 0.f;
        int sk = supportKind(s, launch);
        bool supported = sk != 0;
        if (!grounded && supported && std::fabs(s.vy) < 0.6f) grounded = true;
        if (!grounded && g == 1 && s.y - half <= g_floorY + 0.5f && std::fabs(s.vy) < 0.6f) grounded = true;
        if (!grounded && g == -1 && s.y + half >= g_ceilY - 0.5f && std::fabs(s.vy) < 0.6f) grounded = true;
        s.ground = grounded;
        s.launch = supported ? launch : 0.f;
        if (grounded) f->holdAge = 0; else if (f->isHolding) ++f->holdAge;
        s.holdAge = f->holdAge;
        s.orbUsed = f->lastOrb;
        if (orbOverlapIdx(s) < 0) { f->lastOrb = -1; s.orbUsed = -1; }
        if (f->dashActive) {
            s.dash = true; s.dashT = f->dashT; s.dashAng = f->dashAng; s.dashFlip = f->dashFlip; s.orbUsed = f->dashOrb;
        }

        // level floor / ceiling heights that are not objects; bottomless pits
        if (p->m_isOnGround && !supported) {
            if (g == 1) { if (std::fabs(g_floorY - (s.y - half)) > 0.5f) g_floorY = s.y - half; }
            else if (std::fabs(g_ceilY - (s.y + half)) > 0.5f) g_ceilY = s.y + half;
        }
        if (mode != M_CUBE && f->havePrev && f->prevMode == mode && dt > 0.004f && !p->m_isOnGround) {
            float dy = s.y - f->prevY;
            if (std::fabs(dy) > 0.05f) { f->lastDySign = dy > 0.f ? 1 : -1; f->stuckFrames = 0; }
            else ++f->stuckFrames;
            if (f->stuckFrames >= 3 && f->lastDySign != 0) {
                bool near = queryAll(0.f, s.x - half - 4.f, s.y - half - 4.f, s.x + half + 4.f, s.y + half + 4.f,
                                     [](const Box&) { return true; });
                if (!near) { if (f->lastDySign > 0) g_ceilY = s.y + half; else g_floorY = s.y - half; }
            }
        } else if (mode == M_CUBE || p->m_isOnGround) f->stuckFrames = 0;

        if (enabled && !f->dashActive) learnPhysics(s, p->m_isOnGround, dt, frames);
        else if (enabled) learnPhysics(s, p->m_isOnGround, dt, frames);
        if (f->havePrev && f->prevMode == mode && f->prevG == g && dt > 0.004f) {
            f->prevD = (s.y - f->prevY) / frames; f->havePrevD = true;
        } else f->havePrevD = false;
        f->prevX = s.x; f->prevY = s.y; f->prevMode = mode; f->prevG = g;
        f->prevGrounded = p->m_isOnGround; f->havePrev = true;

        if (g_tun.coinRouting) gatherPlanCoins(s.x, s.dir, g_tun.coinRange); else g_planCoins.clear();

        // ---------------------------------------------------------- trajectories
        bool cube = mode == M_CUBE;
        bool needPaths = preview || debug;
        bool longGate = false;
        if (cube && needPaths && s.ground) longGate = approachingObstacle(s, 150.f) || nearLedge(s);
        if (f->draw) {
            f->draw->clear();
            f->draw->setVisible(preview);
        }
        if (needPaths) {
            std::vector<CCPoint> a, b;
            bool da = simPath(s, false, false, H, a);                       // 1: no input
            bool db = simPath(s, true, !cube, H, b);                        // 2: jump now / hold
            f->noClickScore = (int)a.size() - 1; f->clickScore = (int)b.size() - 1;
            if (preview && f->draw) {
                ccColor4F red{1.f, 0.05f, 0.05f, 1.f};
                for (size_t i = 1; i < a.size(); ++i) f->draw->drawSegment(a[i - 1], a[i], 2.f, {0.15f, 0.65f, 1.f, 0.95f});
                for (size_t i = 1; i < b.size(); ++i) f->draw->drawSegment(b[i - 1], b[i], 2.f, {1.f, 0.55f, 0.12f, 0.95f});
                for (auto& dpt : g_deaths) drawX(f->draw, dpt, {1.f, 0.4f, 0.f, 0.8f}, 5.f);   // learned failure points
                if (da && !a.empty()) drawX(f->draw, a.back(), red);
                if (db && !b.empty()) drawX(f->draw, b.back(), red);
                std::vector<CCPoint> o;                                      // 4: orb touch / tap
                bool orbNear = false;
                { S t = s; for (int i = 0; i < 60 && !orbNear; ++i) { if (!t.ground && orbCand(t)) orbNear = true; if (!stepGen(t, false)) break; } }
                if (orbNear) {
                    bool dO = orbForkPath(s, H, o);
                    for (size_t i = 1; i < o.size(); ++i) f->draw->drawSegment(o[i - 1], o[i], 2.f, {0.9f, 0.2f, 1.f, 0.95f});
                    if (dO && !o.empty()) drawX(f->draw, o.back(), red);
                }
                if (longGate) {                                              // 5 / 6: long range
                    int LH = std::max(g_tun.longHorizon, H);
                    std::vector<CCPoint> la, lb;
                    bool dla = simPath(s, false, false, LH, la);
                    bool dlb = simPath(s, true, false, LH, lb);              // keeps going after landing
                    for (size_t i = 1; i < la.size(); ++i) f->draw->drawSegment(la[i - 1], la[i], 1.f, {0.7f, 0.7f, 0.7f, 0.6f});
                    for (size_t i = 1; i < lb.size(); ++i) f->draw->drawSegment(lb[i - 1], lb[i], 1.f, {1.f, 1.f, 1.f, 0.6f});
                    if (dla && !la.empty()) drawX(f->draw, la.back(), {0.8f, 0.2f, 0.2f, 0.8f}, 5.f);
                    if (dlb && !lb.empty()) drawX(f->draw, lb.back(), {0.8f, 0.2f, 0.2f, 0.8f}, 5.f);
                }
            }
        }

        if (!enabled || m_hasCompletedLevel) {
            releaseIfHolding();
            f->prevHoldDec = false; f->prevEdge = false; f->havePrev = false;
            f->info = "inactive";
            updateDebug(s);
            return;
        }

        bool heldBefore = f->isHolding;
        f->info.clear();
        f->source = "live";

        // ---------------------------------------------------------- start-of-level guard
        bool imminent = diesWithin(s, 10);
        if (f->ticks < g_tun.startGuardTicks && !imminent) {
            releaseIfHolding();
            f->source = "guard";
            f->prevHoldDec = false; f->prevEdge = false;
            traceFrame(s.x, s.y, false, mode);
            updateDebug(s);
            return;
        }

        bool decided = false;
        bool wantHold = false;
        bool tapStyle = false;                                // cube-style one-frame press

        // ---------------------------------------------------------- per-level cache
        if (!decided && g_tun.useCache) {
            bool ch;
            if (cacheLookup(s.x, s.y, mode, ch)) {
                if (verifyCached(s, 26)) { wantHold = ch; decided = true; f->source = "cache"; }
                else { invalidateCacheFrom(s.x - 20.f); g_cacheOK = false; f->info = "cache invalid (new hazard)"; }
            }
        }

        // ---------------------------------------------------------- dash: hold vs release
        if (!decided && f->dashActive) {
            DashDecision dd = dashDecide(s, H);
            wantHold = dd.hold && f->dashT < cfg::DASH_MAX;
            decided = true;
            f->info = fmt::format("dash {} (release in {})", wantHold ? "HOLD" : "RELEASE", dd.bestK);
        }

        if (!decided) {
            if (cube) {
                bool coinSearch = g_tun.coinRouting && coinsLeft(s);
                CubeDecision cd = cubeDecide(s, H, coinSearch, g_tun.longHorizon);
                f->clickScore = cd.a.frames; f->noClickScore = cd.b.frames;
                wantHold = cd.press;
                tapStyle = true;
                decided = true;
                f->info = fmt::format("{} edge{} ledge{} appr{} over{}{}{}", cd.why, cd.topEdge ? 1 : 0, cd.nearLedgeF ? 1 : 0,
                                      cd.approaching ? 1 : 0, cd.overhead ? 1 : 0, cd.longUsed ? " LONG" : "",
                                      coinSearch ? " COIN" : "");
            } else {
                BeamOpts bo;
                bo.wave = mode == M_WAVE;
                bo.toggle = bo.wave ? 0.6f : 0.25f;
                bo.coins = g_tun.coinRouting && coinsLeft(s);
                wallGuides(s, 420.f, bo.guides);                         // steer toward open gaps
                portalGuides(s, 360.f, bo.guides);                       // portal entry alignment
                Tunnel tun = tunnelAhead(s, 300.f);
                f->tunnelTight = tun.tight;
                if (tun.tight) bo.toggle = 0.05f;                        // spam allowed in tight tunnels
                BeamResult r = beamPlan(s, f->isHolding, std::min(H, 90), bo);
                f->planDepth = r.depth; f->planDies = r.dies;
                wantHold = r.hold;
                const char* tag = "beam";
                std::vector<CCPoint>* pathOut = &r.path;
                FanResult fr;
                if (tun.tight || r.dies) {                               // fan: durations x cadences x phases
                    fr = fanPlan(s, f->isHolding, std::min(H, 90));
                    if (fr.ok && (fr.frames > r.depth || (tun.tight && fr.frames >= r.depth))) {
                        wantHold = fr.hold; tag = fr.patCode ? "spam" : "fan";
                        f->curPat = fr.patCode;
                        f->planDepth = fr.frames; f->planDies = fr.frames < std::min(H, 90);
                        pathOut = &fr.path;
                    } else f->curPat = 0;
                } else f->curPat = 0;
                if (preview && f->draw && pathOut) {
                    for (size_t i = 1; i < pathOut->size(); ++i)
                        f->draw->drawSegment((*pathOut)[i - 1], (*pathOut)[i], 2.5f, {0.2f, 1.f, 0.35f, 0.95f});
                    if (f->planDies && !pathOut->empty()) drawX(f->draw, pathOut->back(), {1.f, 0.05f, 0.05f, 1.f});
                }
                decided = true;
                f->info = fmt::format("{} guides{} spans{}", tag, bo.guides.size(), tun.spans);
            }
        }

        // ---------------------------------------------------------- execute
        bool wantsPress = wantHold && !heldBefore;
        int orbIdx = -1;
        if (wantsPress && mode != M_WAVE) { orbIdx = orbOverlapIdx(s); if (orbIdx == s.orbUsed) orbIdx = -1; }
        bool dashOrb = orbIdx >= 0 && g_orbs[(size_t)orbIdx].kind >= OK_DASH;

        if (tapStyle && wantHold && !dashOrb && f->source != "cache") tapJump(s.x);
        else setHold(wantHold);

        if (orbIdx >= 0) {
            f->lastOrb = orbIdx;
            if (dashOrb) {
                f->dashActive = true; f->dashT = 0; f->dashOrb = orbIdx;
                f->dashAng = g_orbs[(size_t)orbIdx].ang; f->dashFlip = g_orbs[(size_t)orbIdx].kind == OK_DASHPINK;
            }
        }
        if (f->dashActive) {
            if (f->isHolding) { ++f->dashT; f->prevDashHold = true; }
            else { f->dashActive = false; f->prevDashHold = false; }
            if (f->dashT >= cfg::DASH_MAX) { f->dashActive = false; releaseIfHolding(); }
        }

        f->prevHoldDec = f->isHolding;
        f->prevEdge = f->isHolding && !heldBefore;
        traceFrame(s.x, s.y, f->isHolding, mode);
        recordHist(s.x, s.y, f->isHolding, mode, f->curPat);
        updateDebug(s);
    }

    // ------------------------------------------------------------ learning hooks
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (player == m_player1 && Mod::get()->getSettingValue<bool>("enabled") && g_tun.learning) {
            float dx = player->getPositionX();
            int mode = M_CUBE;
            auto p = player;
            if (p->m_isShip) mode = M_SHIP; else if (p->m_isBird) mode = M_UFO; else if (p->m_isBall) mode = M_BALL;
            else if (p->m_isDart) mode = M_WAVE; else if (p->m_isRobot) mode = M_ROBOT;
            else if (p->m_isSpider) mode = M_SPIDER; else if (p->m_isSwing) mode = M_SWING;
            g_deaths.push_back(player->getPosition());
            if (g_deaths.size() > 60) g_deaths.erase(g_deaths.begin());
            learnFromDeath(mode);                                  // penalise the failing actions / cadences
            if (!g_cache.empty() && g_cacheEnd >= dx - 10.f) invalidateCacheFrom(dx - 300.f);
            commitTrace(dx - 150.f);                               // keep the validated prefix
            saveCache();
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void levelComplete() {
        if (Mod::get()->getSettingValue<bool>("enabled")) {
            commitTrace(1e9f);
            saveCache();
        }
        PlayLayer::levelComplete();
    }

    void resetLevel() {
        releaseIfHolding();
        clearDraw();
        PlayLayer::resetLevel();
        m_fields->isHolding = false;                               // the game cleared the buttons
        softReset();
    }

    void onQuit() {
        saveCache();
        clearLearning();
        clearWorld();
        g_deaths.clear();
        g_planCoins.clear();
        g_cacheKey.clear();
        m_fields->worldReady = false;
        PlayLayer::onQuit();
    }
};
