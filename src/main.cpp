#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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
// Physics simulation (cube): level snapshot + 60 Hz frame stepper
// ---------------------------------------------------------------------------
namespace {
    constexpr float HALF = 15.f;                    // cube half-size
    constexpr float JUMP_V = 11.180032f;            // cube jump velocity (units/frame @60)
    constexpr float GRAV = 0.958199f;               // gravity (units/frame^2)
    constexpr float MAX_FALL = 15.f;
    constexpr float FLOOR_TOP = 90.f;               // top of the ground
    constexpr float COL = 30.f;                     // spatial grid column width
    // m_playerSpeed is 0.7 / 0.9 / 1.1 / 1.3 / 1.6 ; 0.9 == 311.58 units/s
    constexpr float SPEED_UNIT = 346.2f / 60.f;     // units/frame per 1.0 of m_playerSpeed

    // slope: 0 = not a slope, otherwise the EMPTY corner of its bounding square
    // (1 = top-left, 2 = top-right, 3 = bottom-right, 4 = bottom-left).
    // Floor slopes (1, 2) are ridden along their hypotenuse; ceiling slopes (3, 4)
    // and every other solid use their full box.
    struct Box { float x1, y1, x2, y2; bool hazard; int id; int slope; float tan; };
    struct Orb { float x, y; GameObject* obj; };
    struct S { float x, y, vy, speed; bool ground; float launch; };

    std::vector<Box> g_boxes;
    std::unordered_map<int, std::vector<int>> g_grid;
    std::vector<Orb> g_orbs;                        // sorted by x
    std::unordered_set<int> g_badJump;              // learned: jump buckets that led to death
    std::vector<CCPoint> g_deaths;                  // learned: failed X points

    bool isOrbId(int id) {
        switch (id) {
            case 36: case 84: case 141: case 1022: case 1330:
            case 1333: case 1704: case 1751: case 1816:
                return true;
            default:
                return false;
        }
    }

    template <class F>
    bool query(float x1, float y1, float x2, float y2, F f) {
        int c1 = (int)std::floor(x1 / COL), c2 = (int)std::floor(x2 / COL);
        for (int c = c1; c <= c2; ++c) {
            auto it = g_grid.find(c);
            if (it == g_grid.end()) continue;
            for (int i : it->second) {
                const Box& b = g_boxes[i];
                if (b.x2 <= x1 || b.x1 >= x2 || b.y2 <= y1 || b.y1 >= y2) continue;
                if (f(b)) return true;
            }
        }
        return false;
    }

    // Height of a floor slope's surface at x (x is clamped to the slope).
    float slopeSurface(const Box& b, float x) {
        float w = std::max(b.x2 - b.x1, 1.f);
        x = std::clamp(x, b.x1, b.x2);
        float t = (b.slope == 1) ? (x - b.x1) / w : (b.x2 - x) / w;   // 1 rises right, 2 rises left
        return b.y1 + t * (b.y2 - b.y1);
    }

    // Player corner on the high side of the slope, which touches the surface first.
    float slopeLeadX(const Box& b, const S& s) {
        return b.slope == 1 ? s.x + HALF : s.x - HALF;
    }

    // Advance one frame. Returns false if the cube dies.
    bool stepSim(S& s, bool jump) {
        bool wasGround = s.ground;
        if (jump && s.ground) { s.vy = JUMP_V; s.ground = false; s.launch = 0.f; }
        float prevBottom = s.y - HALF;
        if (!s.ground) {
            s.vy -= GRAV;
            if (s.vy < -MAX_FALL) s.vy = -MAX_FALL;
        } else {
            s.vy = 0.f;
        }
        s.x += s.speed;
        s.y += s.vy;

        bool landed = false;
        float launch = 0.f;
        if (s.y - HALF <= FLOOR_TOP) { s.y = FLOOR_TOP + HALF; s.vy = 0.f; landed = true; }

        bool dead = false;
        query(s.x - HALF, s.y - HALF, s.x + HALF, s.y + HALF, [&](const Box& b) {
            if (b.hazard) { dead = true; return true; }

            if (b.slope == 1 || b.slope == 2) {
                float sy = slopeSurface(b, slopeLeadX(b, s));
                float bottom = s.y - HALF;
                if (bottom >= sy - 0.01f) return false;               // above the surface
                float tol = 10.f + s.speed * b.tan;
                if (s.vy <= 0.f && prevBottom >= sy - tol) {          // slide along it
                    s.y = sy + HALF; s.vy = 0.f; landed = true;
                    launch = (b.slope == 1) ? s.speed * b.tan : 0.f;
                    return false;
                }
                dead = true;
                return true;
            }

            if (s.vy <= 0.f && prevBottom >= b.y2 - 10.f) {
                s.y = b.y2 + HALF; s.vy = 0.f; landed = true; launch = 0.f;
                return false;
            }
            dead = true;
            return true;
        });
        if (dead) return false;

        if (!landed && s.vy <= 0.f) {
            query(s.x - HALF + 1.f, s.y - HALF - 1.5f, s.x + HALF - 1.f, s.y - HALF + 0.5f,
                [&](const Box& b) {
                    if (b.hazard) return false;
                    if (b.slope == 1 || b.slope == 2) {
                        float sy = slopeSurface(b, slopeLeadX(b, s));
                        if (std::fabs(sy - (s.y - HALF)) < 2.f) {
                            landed = true;
                            launch = (b.slope == 1) ? s.speed * b.tan : 0.f;
                            return true;
                        }
                        return false;
                    }
                    if (std::fabs(b.y2 - (s.y - HALF)) < 2.f) { landed = true; launch = 0.f; return true; }
                    return false;
                });
        }

        if (landed) {
            s.launch = launch;
        } else {
            if (wasGround) s.vy = s.launch;     // leaving a rising slope launches the cube
            s.launch = 0.f;
        }
        s.ground = landed;
        return true;
    }

    // Frames survived with no input, allowing up to `left` future jumps (best case).
    // The plain no-click run is simulated first; jumps are only searched if it dies,
    // and only from frames before the death.
    int survive(S s, int left, int H) {
        if (left <= 0) {
            for (int f = 0; f < H; ++f)
                if (!stepSim(s, false)) return f;
            return H;
        }
        std::vector<S> states;
        states.reserve(H);
        int d = H;
        for (int f = 0; f < H; ++f) {
            states.push_back(s);
            if (!stepSim(s, false)) { d = f; break; }
        }
        if (d >= H) return H;

        int best = d;
        int stride = H > 100 ? 3 : 2;
        for (int f = 0; f < d; f += stride) {
            if (!states[f].ground) continue;
            S j = states[f];
            if (stepSim(j, true)) {
                best = std::max(best, f + 1 + survive(j, left - 1, H - f - 1));
                if (best >= H) return H;
            }
        }
        return best;
    }

    int branchScore(S s, bool jump, int H) {
        if (!stepSim(s, jump)) return 0;
        return 1 + survive(s, 1, H - 1);
    }

    // Straight projection for drawing. Returns true if it dies (X at the last point).
    bool simPath(S s, bool jumpFirst, int H, std::vector<CCPoint>& pts) {
        pts.push_back({s.x, s.y});
        for (int f = 0; f < H; ++f) {
            if (!stepSim(s, f == 0 && jumpFirst)) return true;
            pts.push_back({s.x, s.y});
        }
        return false;
    }

    int slopeCodeFor(GameObject* obj) {
        float rot = std::fmod(std::fmod(obj->getRotation(), 360.f) + 360.f, 360.f);
        float q = rot / 90.f;
        int k = (int)std::lround(q);
        if (std::fabs(q - (float)k) > 0.05f) return 0;     // odd angle: treat as a plain block
        k %= 4;
        int c = 1;                                          // unrotated slope: empty top-left
        if (obj->m_isFlipX) c = (c == 1) ? 2 : (c == 2) ? 1 : (c == 3) ? 4 : 3;
        if (obj->m_isFlipY) c = (c == 1) ? 4 : (c == 4) ? 1 : (c == 2) ? 3 : 2;
        return (c - 1 + k) % 4 + 1;
    }

    void buildGrid(PlayLayer* pl) {
        g_boxes.clear();
        g_grid.clear();
        g_orbs.clear();
        if (!pl->m_objects) return;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj) continue;
            if (isOrbId(obj->m_objectID)) {
                CCPoint op = obj->getPosition();
                g_orbs.push_back({op.x, op.y, obj});
                continue;
            }
            bool haz = obj->m_objectType == GameObjectType::Hazard;
            bool isSlope = obj->m_objectType == GameObjectType::Slope;
            bool sol = obj->m_objectType == GameObjectType::Solid || isSlope;
            if (!haz && !sol) continue;

            CCRect r = obj->getObjectRect();
            float pad = haz ? 2.f : 0.f;                    // safety margin around hazards
            float x1 = r.getMinX() - pad, y1 = r.getMinY() - pad;
            float x2 = r.getMaxX() + pad, y2 = r.getMaxY() + pad;

            int slope = 0;
            float tn = 0.f;
            if (isSlope) {
                slope = slopeCodeFor(obj);
                if ((slope == 1 || slope == 2) && (x2 - x1) > 1.f) tn = (y2 - y1) / (x2 - x1);
                else if (slope == 1 || slope == 2) slope = 0;
            }

            int idx = (int)g_boxes.size();
            g_boxes.push_back({x1, y1, x2, y2, haz, idx, slope, tn});
            int c1 = (int)std::floor(x1 / COL);
            int c2 = std::min(c1 + 400, (int)std::floor(x2 / COL));
            for (int c = c1; c <= c2; ++c) g_grid[c].push_back(idx);
        }
        std::sort(g_orbs.begin(), g_orbs.end(), [](const Orb& a, const Orb& b) { return a.x < b.x; });
    }

    GameObject* findOrb(float px, float py) {
        auto it = std::lower_bound(g_orbs.begin(), g_orbs.end(), px - 12.f,
            [](const Orb& o, float v) { return o.x < v; });
        GameObject* best = nullptr;
        float bestX = std::numeric_limits<float>::max();
        for (; it != g_orbs.end() && it->x <= px + 36.f; ++it) {
            if (std::fabs(it->y - py) > 55.f) continue;
            if (it->x < bestX) { bestX = it->x; best = it->obj; }
        }
        return best;
    }

    void drawX(CCDrawNode* d, CCPoint p, ccColor4F col, float size = 7.f) {
        d->drawSegment({p.x - size, p.y - size}, {p.x + size, p.y + size}, 1.5f, col);
        d->drawSegment({p.x - size, p.y + size}, {p.x + size, p.y - size}, 1.5f, col);
    }
}

// ---------------------------------------------------------------------------
// PlayLayer hook
// ---------------------------------------------------------------------------
// Trajectories come from a 60 Hz frame simulation of the cube against a snapshot of
// the level's solids and hazards. A red X is a simulated fatal collision.
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
        bool tapPending = false;
        float lastJumpX = -1e9f;
        GameObject* triggeredOrb = nullptr;
        CCLabelBMFont* debugLabel = nullptr;
        CCDrawNode* noClickDraw = nullptr;
        CCDrawNode* clickDraw = nullptr;
        int noClickScore = 0;
        int clickScore = 0;
        bool noClickDies = false;
        bool clickDies = false;
        int hazardsAhead = 0;
        float nearestHazardX = 0.f;
    };

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        buildGrid(this);
        ensureOverlays();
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
        // FIX: draw in the object layer. The old code added the draw nodes to the
        // PlayLayer itself, so world-space coordinates never lined up with the screen.
        if (m_objectLayer) {
            if (!m_fields->noClickDraw) {
                m_fields->noClickDraw = CCDrawNode::create();
                if (m_fields->noClickDraw) m_objectLayer->addChild(m_fields->noClickDraw, 9997);
            }
            if (!m_fields->clickDraw) {
                m_fields->clickDraw = CCDrawNode::create();
                if (m_fields->clickDraw) m_objectLayer->addChild(m_fields->clickDraw, 9998);
            }
        }
    }

    void clearForecast() {
        if (m_fields->noClickDraw) { m_fields->noClickDraw->clear(); m_fields->noClickDraw->setVisible(false); }
        if (m_fields->clickDraw) { m_fields->clickDraw->clear(); m_fields->clickDraw->setVisible(false); }
        m_fields->noClickDies = m_fields->clickDies = false;
        m_fields->noClickScore = m_fields->clickScore = 0;
    }

    void updateDebug(const S& s, const char* decision) {
        if (!m_fields->debugLabel) return;
        bool visible = Mod::get()->getSettingValue<bool>("debug-overlay");
        m_fields->debugLabel->setVisible(visible);
        if (!visible) return;
        std::string text = fmt::format(
            "BOT {} HOLD {}\nCube X {:.1f} Y {:.1f} vy {:.2f} speed {:.2f}\nHazards {} nearest dx {:.1f}\nBLUE no-click {} ({}f)  ORANGE click {} ({}f)\nLearned bad jumps {} deaths {}\nChoice: {}",
            Mod::get()->getSettingValue<bool>("enabled") ? "ON" : "OFF",
            m_fields->isHolding ? "YES" : "NO", s.x, s.y, s.vy, s.speed,
            m_fields->hazardsAhead, m_fields->nearestHazardX,
            m_fields->noClickDies ? "X" : "SAFE", m_fields->noClickScore,
            m_fields->clickDies ? "X" : "SAFE", m_fields->clickScore,
            g_badJump.size(), g_deaths.size(), decision);
        m_fields->debugLabel->setString(text.c_str());
    }

    // FIX: use GJBaseGameLayer::handleButton so inputs go through the game's own
    // input path instead of poking the PlayerObject directly.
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
        m_fields->tapPending = true;   // released at the start of the next frame
        m_fields->lastJumpX = x;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        ensureOverlays();

        auto f = m_fields.self();
        auto p = m_player1;
        if (!p) { clearForecast(); releaseIfHolding(); return; }

        S s{p->getPositionX(), p->getPositionY(), (float)p->m_yVelocity,
            SPEED_UNIT * (float)p->m_playerSpeed, p->m_isOnGround, 0.f};

        if (p->m_isDead) {
            clearForecast();
            f->triggeredOrb = nullptr;
            f->tapPending = false;
            releaseIfHolding();
            updateDebug(s, "waiting for reset");
            return;
        }

        if (f->tapPending) {
            releaseIfHolding();
            f->tapPending = false;
        }

        auto mod = Mod::get();
        float lookahead = mod->getSettingValue<float>("lookahead-distance");
        int H = (int)mod->getSettingValue<int64_t>("horizon");
        bool preview = mod->getSettingValue<bool>("trajectory-preview");
        bool enabled = mod->getSettingValue<bool>("enabled");
        bool debug = mod->getSettingValue<bool>("debug-overlay");

        // Nearby hazards (used by vehicle logic and the debug overlay).
        bool dangerAhead = false, hazardAbove = false, hazardBelow = false;
        f->hazardsAhead = 0;
        f->nearestHazardX = lookahead;
        {
            std::unordered_set<int> seen;
            query(s.x - 15.f, 0.f, s.x + lookahead, 4000.f, [&](const Box& b) {
                if (!b.hazard) return false;
                if (!seen.insert(b.id).second) return false;
                float cy = (b.y1 + b.y2) * 0.5f, cx = (b.x1 + b.x2) * 0.5f;
                float dy = cy - s.y;
                ++f->hazardsAhead;
                f->nearestHazardX = std::min(f->nearestHazardX, cx - s.x);
                if (std::fabs(dy) < 42.f) {
                    dangerAhead = true;
                    if (dy >= 0.f) hazardAbove = true; else hazardBelow = true;
                }
                return false;
            });
        }

        bool vehicle = p->m_isShip || p->m_isDart || p->m_isSwing;
        bool cube = !(p->m_isShip || p->m_isBird || p->m_isBall || p->m_isDart ||
                      p->m_isRobot || p->m_isSpider || p->m_isSwing);
        bool planner = cube && !p->m_isUpsideDown;

        // Forecast paths (blue = no click, orange = click, red X = simulated death).
        if (planner && f->noClickDraw && f->clickDraw) {
            std::vector<CCPoint> noClick, click;
            f->noClickDies = simPath(s, false, H, noClick);
            f->clickDies = simPath(s, true, H, click);
            f->noClickDraw->clear();
            f->clickDraw->clear();
            f->noClickDraw->setVisible(preview);
            f->clickDraw->setVisible(preview);
            if (preview) {
                for (size_t i = 1; i < noClick.size(); ++i)
                    f->noClickDraw->drawSegment(noClick[i - 1], noClick[i], 2.f, {0.15f, 0.65f, 1.f, 0.95f});
                for (size_t i = 1; i < click.size(); ++i)
                    f->clickDraw->drawSegment(click[i - 1], click[i], 2.f, {1.f, 0.55f, 0.12f, 0.95f});
                ccColor4F red{1.f, 0.05f, 0.05f, 1.f};
                if (f->noClickDies && !noClick.empty()) drawX(f->noClickDraw, noClick.back(), red);
                if (f->clickDies && !click.empty()) drawX(f->clickDraw, click.back(), red);
                // learned failure points from earlier attempts
                for (auto& d : g_deaths) drawX(f->noClickDraw, d, {1.f, 0.4f, 0.f, 0.8f}, 5.f);
            }
            f->noClickScore = (int)noClick.size() - 1;
            f->clickScore = (int)click.size() - 1;
        } else {
            clearForecast();
        }

        if (!enabled || m_hasCompletedLevel) {
            f->triggeredOrb = nullptr;
            releaseIfHolding();
            updateDebug(s, "inactive");
            return;
        }

        // Orbs: press once per orb while inside its activation window.
        if (auto orb = findOrb(s.x, s.y)) {
            if (f->triggeredOrb != orb) {
                releaseIfHolding();
                f->triggeredOrb = orb;
                holdButton();
            }
            updateDebug(s, "orb");
            return;
        }
        f->triggeredOrb = nullptr;

        const char* decision = "idle";
        if (planner) {
            if (s.ground) {
                int a = branchScore(s, true, H);
                int b = branchScore(s, false, H);
                f->clickScore = a;
                f->noClickScore = b;
                int margin = g_badJump.count((int)(s.x / 6.f)) ? 8 : 0;   // learned: avoid this timing
                if (a > b + margin) {
                    tapJump(s.x);
                    decision = "click";
                } else {
                    releaseIfHolding();
                    decision = "no-click";
                }
            } else {
                releaseIfHolding();
                decision = "airborne";
            }
        } else if (vehicle) {
            if (p->m_isShip || p->m_isDart || p->m_isSwing) {
                if (hazardBelow && !hazardAbove) holdButton();
                else if (hazardAbove) releaseIfHolding();
                else if (s.vy < -1.5f) holdButton();
                else releaseIfHolding();
            }
            decision = "vehicle logic";
        } else {
            // UFO / ball / robot / spider / upside-down cube: simple hazard reaction.
            if (dangerAhead && (p->m_isOnGround || p->m_isBird)) tapJump(s.x);
            else if (!f->tapPending) releaseIfHolding();
            decision = "mode logic";
        }
        updateDebug(s, decision);
    }

    // Learning: remember where we died and which jump timing led there.
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (player == m_player1 && Mod::get()->getSettingValue<bool>("enabled")) {
            g_deaths.push_back(player->getPosition());
            if (g_deaths.size() > 60) g_deaths.erase(g_deaths.begin());
            float jx = m_fields->lastJumpX;
            if (player->getPositionX() - jx < 500.f) {
                int b = (int)(jx / 6.f);
                g_badJump.insert(b - 1);
                g_badJump.insert(b);
                g_badJump.insert(b + 1);
            }
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        m_fields->triggeredOrb = nullptr;
        m_fields->tapPending = false;
        m_fields->lastJumpX = -1e9f;
        clearForecast();
        releaseIfHolding();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        g_badJump.clear();
        g_deaths.clear();
        g_boxes.clear();
        g_grid.clear();
        g_orbs.clear();
        PlayLayer::onQuit();
    }
};
