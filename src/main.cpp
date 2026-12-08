#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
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
// Physics simulation: level snapshot + 60 Hz frame stepper for every gamemode
// ---------------------------------------------------------------------------
namespace {
    enum Mode { M_CUBE = 0, M_SHIP, M_UFO, M_BALL, M_WAVE, M_ROBOT, M_SPIDER, M_SWING, M_COUNT };
    const char* modeName(int m) {
        static const char* n[] = {"CUBE", "SHIP", "UFO", "BALL", "WAVE", "ROBOT", "SPIDER", "SWING"};
        return n[m];
    }

    constexpr float JUMP_V = 11.180032f;            // cube jump velocity (units/frame @60)
    constexpr float GRAV = 0.958199f;               // cube gravity (units/frame^2)
    constexpr float MAX_FALL = 15.f;
    constexpr float DEFAULT_FLOOR = 90.f;
    constexpr float COL = 30.f;                     // spatial grid column width
    constexpr float NO_BOUND = 1e9f;
    // m_playerSpeed is 0.7 / 0.9 / 1.1 / 1.3 / 1.6 ; 0.9 == 311.58 units/s
    constexpr float SPEED_UNIT = 346.2f / 60.f;     // units/frame per 1.0 of m_playerSpeed

    // slope: 0 = not a slope, otherwise the EMPTY corner of its bounding square
    // (1 = top-left, 2 = top-right, 3 = bottom-right, 4 = bottom-left).
    struct Box { float x1, y1, x2, y2; bool hazard; int id; int slope; float tan; };
    struct Orb { float x, y; GameObject* obj; };

    // Simulated player. vy is the vertical displacement per 60 Hz frame (real world axis).
    struct S {
        float x, y, vy, speed;
        bool ground;
        float launch;       // vertical launch speed when leaving a rising slope
        bool held;          // input state during the previous frame (for click edges)
        int g;              // +1 normal gravity, -1 upside down
        int mode;
        float half;         // hitbox half-size
        int holdAge;        // frames held since leaving the ground (robot)
    };

    // Vertical dynamics per (mode, gravity). Learned online from the real player,
    // so the simulation matches whatever the game really does.
    struct Phys {
        float aHold, aRel;      // change of per-frame displacement per frame (held / released)
        float vMax, vMin;       // per-frame displacement limits
        float tapV;             // displacement per frame right after a tap / jump
        float waveUp, waveDown; // wave dy/dx while held / released
        int holdMax;            // frames a robot jump can keep rising while held
        int n[5];               // sample counts: aHold, aRel, tapV, waveUp, waveDown
    };

    std::vector<Box> g_boxes;
    std::unordered_map<int, std::vector<int>> g_grid;
    std::vector<Orb> g_orbs;                        // sorted by x
    std::unordered_set<int> g_badJump;              // learned: jump buckets that led to death
    std::vector<CCPoint> g_deaths;                  // learned: failed X points
    Phys g_phys[M_COUNT][2];
    bool g_physReady = false;
    float g_floorY = DEFAULT_FLOOR;                 // learned floor / ceiling heights
    float g_ceilY = NO_BOUND;

    Phys mk(float aH, float aR, float vMx, float vMn, float tap, float wu, float wd, int hm) {
        Phys p{};
        p.aHold = aH; p.aRel = aR; p.vMax = vMx; p.vMin = vMn; p.tapV = tap;
        p.waveUp = wu; p.waveDown = wd; p.holdMax = hm;
        for (int i = 0; i < 5; ++i) p.n[i] = 0;
        return p;
    }

    void setPhys(int m, const Phys& p) {
        g_phys[m][0] = p;
        Phys q = p;                                  // upside down = mirrored
        q.aHold = -p.aHold; q.aRel = -p.aRel;
        q.vMax = -p.vMin; q.vMin = -p.vMax;
        q.tapV = -p.tapV; q.waveUp = -p.waveUp; q.waveDown = -p.waveDown;
        g_phys[m][1] = q;
    }

    // Starting guesses only; every value is replaced by what the bot actually observes.
    void initPhys() {
        if (g_physReady) return;
        g_physReady = true;
        setPhys(M_CUBE,   mk(0.f,  -GRAV, 0.f,  -MAX_FALL, JUMP_V, 1.f, -1.f, 0));
        setPhys(M_SHIP,   mk(0.55f, -0.65f, 8.f, -6.4f,    0.f,    1.f, -1.f, 0));
        setPhys(M_UFO,    mk(0.f,  -0.55f, 12.f, -9.f,     7.0f,   1.f, -1.f, 0));
        setPhys(M_BALL,   mk(0.f,  -0.60f, 12.f, -12.f,    0.f,    1.f, -1.f, 0));
        setPhys(M_WAVE,   mk(0.f,   0.f,   0.f,   0.f,     0.f,    1.f, -1.f, 0));
        setPhys(M_ROBOT,  mk(-0.3f, -0.9f, 12.f, -15.f,    6.5f,   1.f, -1.f, 12));
        setPhys(M_SPIDER, mk(0.f,  -0.9f,  15.f, -15.f,    0.f,    1.f, -1.f, 0));
        setPhys(M_SWING,  mk(0.f,  -0.70f, 8.f,  -8.f,     0.f,    1.f, -1.f, 0));
    }

    Phys& phys(int mode, int g) {
        initPhys();
        return g_phys[mode][g == 1 ? 0 : 1];
    }

    void learnVal(float& v, int& n, float obs) {
        if (n == 0) v = obs; else v += (obs - v) * 0.25f;
        if (n < 1000) ++n;
    }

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
        return b.slope == 1 ? s.x + s.half : s.x - s.half;
    }

    // Is the player resting on a surface on its gravity side?
    bool probeSupport(const S& s, float& launch) {
        bool found = false;
        launch = 0.f;
        if (s.g == 1) {
            query(s.x - s.half + 1.f, s.y - s.half - 1.5f, s.x + s.half - 1.f, s.y - s.half + 0.5f,
                [&](const Box& b) {
                    if (b.hazard) return false;
                    if (b.slope == 1 || b.slope == 2) {
                        float sy = slopeSurface(b, slopeLeadX(b, s));
                        if (std::fabs(sy - (s.y - s.half)) < 2.f) {
                            found = true;
                            launch = (b.slope == 1) ? s.speed * b.tan : 0.f;
                            return true;
                        }
                        return false;
                    }
                    if (std::fabs(b.y2 - (s.y - s.half)) < 2.f) { found = true; return true; }
                    return false;
                });
        } else {
            query(s.x - s.half + 1.f, s.y + s.half - 0.5f, s.x + s.half - 1.f, s.y + s.half + 1.5f,
                [&](const Box& b) {
                    if (b.hazard) return false;
                    if (std::fabs(b.y1 - (s.y + s.half)) < 2.f) { found = true; return true; }
                    return false;
                });
        }
        return found;
    }

    void clampVy(S& s, const Phys& P) {
        if (s.vy > P.vMax) s.vy = P.vMax;
        if (s.vy < P.vMin) s.vy = P.vMin;
    }

    // Advance one frame with the given input. Returns false if the player dies.
    bool stepGen(S& s, bool hold) {
        Phys* P = &phys(s.mode, s.g);
        bool edge = hold && !s.held;
        bool wasGround = s.ground;
        bool jumped = false;
        s.held = hold;

        switch (s.mode) {
            case M_CUBE: {
                float u = s.vy * (float)s.g;
                if (hold && s.ground) { u = JUMP_V; s.ground = false; s.launch = 0.f; jumped = true; }
                if (!s.ground) { u -= GRAV; if (u < -MAX_FALL) u = -MAX_FALL; }
                else u = 0.f;
                s.vy = u * (float)s.g;
                break;
            }
            case M_SHIP:
                s.vy += hold ? P->aHold : P->aRel;
                clampVy(s, *P);
                break;
            case M_SWING:
                if (edge) { s.g = -s.g; P = &phys(s.mode, s.g); }
                s.vy += P->aRel;
                clampVy(s, *P);
                break;
            case M_UFO:
                if (edge) s.vy = P->tapV;
                else if (wasGround) s.vy = 0.f;
                else s.vy += P->aRel;
                clampVy(s, *P);
                break;
            case M_BALL:
                if (edge && s.ground) { s.g = -s.g; s.ground = false; s.vy = 0.f; P = &phys(s.mode, s.g); }
                if (!s.ground) { s.vy += P->aRel; clampVy(s, *P); }
                else s.vy = 0.f;
                break;
            case M_ROBOT:
                if (hold && s.ground) { s.vy = P->tapV; s.ground = false; s.holdAge = 0; jumped = true; }
                else if (!s.ground) {
                    bool boost = hold && s.holdAge < P->holdMax;
                    s.vy += boost ? P->aHold : P->aRel;
                    if (hold) ++s.holdAge; else s.holdAge = P->holdMax;
                    clampVy(s, *P);
                } else s.vy = 0.f;
                break;
            case M_SPIDER: {
                bool teleported = false;
                if (edge && s.ground) {
                    if (s.g == 1) {
                        float best = g_ceilY;
                        query(s.x - s.half, s.y + s.half, s.x + s.half, s.y + s.half + 1500.f,
                            [&](const Box& b) { if (!b.hazard && b.y1 < best) best = b.y1; return false; });
                        if (best < NO_BOUND * 0.5f) { s.y = best - s.half; teleported = true; }
                    } else {
                        float best = g_floorY;
                        query(s.x - s.half, s.y - s.half - 1500.f, s.x + s.half, s.y - s.half,
                            [&](const Box& b) { if (!b.hazard && b.y2 > best) best = b.y2; return false; });
                        s.y = best + s.half; teleported = true;
                    }
                    if (teleported) { s.g = -s.g; s.vy = 0.f; s.ground = true; P = &phys(s.mode, s.g); }
                }
                if (!teleported) {
                    if (!s.ground) { s.vy += P->aRel; clampVy(s, *P); }
                    else s.vy = 0.f;
                }
                break;
            }
            case M_WAVE:
                s.vy = (hold ? P->waveUp : P->waveDown) * s.speed;
                break;
        }

        float prevBottom = s.y - s.half;
        float prevTop = s.y + s.half;
        s.x += s.speed;
        s.y += s.vy;

        bool landed = false;
        float launch = 0.f;

        // level floor / ceiling (players slide along them)
        if (s.g == 1) {
            if (s.y - s.half <= g_floorY) { s.y = g_floorY + s.half; if (s.vy < 0.f) s.vy = 0.f; landed = true; }
            if (s.y + s.half >= g_ceilY) { s.y = g_ceilY - s.half; if (s.vy > 0.f) s.vy = 0.f; }
        } else {
            if (s.y + s.half >= g_ceilY) { s.y = g_ceilY - s.half; if (s.vy > 0.f) s.vy = 0.f; landed = true; }
            if (s.y - s.half <= g_floorY) { s.y = g_floorY + s.half; if (s.vy < 0.f) s.vy = 0.f; }
        }

        bool dead = false;
        query(s.x - s.half, s.y - s.half, s.x + s.half, s.y + s.half, [&](const Box& b) {
            if (b.hazard) { dead = true; return true; }

            if (s.g == 1 && (b.slope == 1 || b.slope == 2)) {
                float sy = slopeSurface(b, slopeLeadX(b, s));
                float bottom = s.y - s.half;
                if (bottom >= sy - 0.01f) return false;               // above the surface
                float tol = 10.f + s.speed * b.tan;
                if (s.vy <= 0.f && prevBottom >= sy - tol) {          // slide along it
                    s.y = sy + s.half; s.vy = 0.f; landed = true;
                    launch = (b.slope == 1) ? s.speed * b.tan : 0.f;
                    return false;
                }
                dead = true;
                return true;
            }

            if (s.g == 1) {
                if (s.vy <= 0.f && prevBottom >= b.y2 - 10.f) {       // land on top
                    s.y = b.y2 + s.half; s.vy = 0.f; landed = true; launch = 0.f;
                    return false;
                }
                if (s.vy > 0.f && prevTop <= b.y1 + 10.f) {           // bump head on the underside
                    s.y = b.y1 - s.half; s.vy = 0.f;
                    return false;
                }
            } else {
                if (s.vy >= 0.f && prevTop <= b.y1 + 10.f) {          // land on the underside
                    s.y = b.y1 - s.half; s.vy = 0.f; landed = true;
                    return false;
                }
                if (s.vy < 0.f && prevBottom >= b.y2 - 10.f) {        // bump on the top
                    s.y = b.y2 + s.half; s.vy = 0.f;
                    return false;
                }
            }
            dead = true;                                              // hit a side
            return true;
        });
        if (dead) return false;

        if (!landed && ((s.g == 1 && s.vy <= 0.f) || (s.g == -1 && s.vy >= 0.f))) {
            float l = 0.f;
            if (probeSupport(s, l)) { landed = true; launch = l; }
        }

        if (landed) {
            s.launch = launch;
        } else {
            // leaving a rising slope launches the cube (not when it just jumped)
            if (s.mode == M_CUBE && wasGround && !jumped && s.g == 1) s.vy = s.launch;
            s.launch = 0.f;
        }
        s.ground = landed;
        return true;
    }

    // ----- cube planner: exact search over jump timings ----------------------------------

    // Frames survived with no input, allowing up to `left` future jumps (best case).
    // The plain no-click run is simulated first; jumps are only searched if it dies,
    // and only from frames before the death.
    int survive(S s, int left, int H) {
        if (left <= 0) {
            for (int f = 0; f < H; ++f)
                if (!stepGen(s, false)) return f;
            return H;
        }
        std::vector<S> states;
        states.reserve(H);
        int d = H;
        for (int f = 0; f < H; ++f) {
            states.push_back(s);
            if (!stepGen(s, false)) { d = f; break; }
        }
        if (d >= H) return H;

        int best = d;
        int stride = H > 100 ? 3 : 2;
        for (int f = 0; f < d; f += stride) {
            if (!states[f].ground) continue;
            S j = states[f];
            if (stepGen(j, true)) {
                best = std::max(best, f + 1 + survive(j, left - 1, H - f - 1));
                if (best >= H) return H;
            }
        }
        return best;
    }

    int branchScore(S s, bool jump, int H) {
        if (!stepGen(s, jump)) return 0;
        return 1 + survive(s, 1, H - 1);
    }

    // ----- vehicle planner: beam search over hold / release ------------------------------

    // Penalty for being close to obstacles so paths keep a safety margin.
    float stepCost(const S& s) {
        float c = 0.f;
        float m1 = s.half + 4.f;
        query(s.x - m1, s.y - m1, s.x + m1, s.y + m1, [&](const Box& b) {
            if (b.hazard) { c += 2.f; return false; }
            bool support = (s.g == 1) ? (b.y2 <= s.y - s.half + 3.f) : (b.y1 >= s.y + s.half - 3.f);
            if (!support) c += 0.6f;
            return false;
        });
        float m2 = s.half + 10.f;
        query(s.x - m2, s.y - m2, s.x + m2, s.y + m2, [&](const Box& b) {
            if (b.hazard) c += 0.8f;
            return false;
        });
        return c;
    }

    struct BeamResult {
        bool hold = false;
        bool dies = false;
        int depth = 0;
        std::vector<CCPoint> path;
    };

    BeamResult beamPlan(const S& start, bool curHold, int H) {
        struct Node { S s; float cost; int parent; bool act; };
        std::vector<std::vector<Node>> layers;
        layers.reserve(H + 1);
        layers.push_back(std::vector<Node>{Node{start, 0.f, -1, curHold}});
        constexpr size_t W = 40;
        int reached = 0;

        auto keyOf = [](const S& q) {
            int iy = std::clamp((int)std::floor(q.y / 3.f) + 2000, 0, 65535);
            int iv = std::clamp((int)std::lround(q.vy * 3.f) + 512, 0, 1023);
            return (uint64_t)iy | ((uint64_t)iv << 16) | ((uint64_t)(q.held ? 1 : 0) << 32) |
                   ((uint64_t)(q.ground ? 1 : 0) << 33) | ((uint64_t)(q.g == 1 ? 1 : 0) << 34) |
                   ((uint64_t)std::min(q.holdAge, 31) << 35);
        };

        for (int d = 0; d < H; ++d) {
            std::vector<Node> next;
            next.reserve(W * 2);
            std::unordered_map<uint64_t, int> best;
            const std::vector<Node>& cur = layers[d];
            for (int i = 0; i < (int)cur.size(); ++i) {
                for (int a = 0; a < 2; ++a) {
                    S ns = cur[i].s;
                    bool act = (a == 1);
                    bool toggled = (act != ns.held);
                    if (!stepGen(ns, act)) continue;
                    float c = cur[i].cost + stepCost(ns) + (toggled ? 0.25f : 0.f);
                    uint64_t k = keyOf(ns);
                    auto it = best.find(k);
                    if (it == best.end()) {
                        best[k] = (int)next.size();
                        next.push_back(Node{ns, c, i, act});
                    } else if (c < next[it->second].cost) {
                        next[it->second] = Node{ns, c, i, act};
                    }
                }
            }
            if (next.empty()) break;
            if (next.size() > W) {
                std::nth_element(next.begin(), next.begin() + W, next.end(),
                    [](const Node& a, const Node& b) { return a.cost < b.cost; });
                next.resize(W);
            }
            layers.push_back(std::move(next));
            reached = d + 1;
        }

        BeamResult r;
        r.depth = reached;
        r.dies = reached < H;
        r.hold = curHold;
        if (reached == 0) return r;                       // every move kills: nothing to plan

        const std::vector<Node>& last = layers[reached];
        int bi = 0;
        for (int i = 1; i < (int)last.size(); ++i)
            if (last[i].cost < last[bi].cost) bi = i;

        std::vector<CCPoint> rev;
        int idx = bi;
        for (int d = reached; d >= 1; --d) {
            const Node& n = layers[d][idx];
            rev.push_back({n.s.x, n.s.y});
            if (d == 1) r.hold = n.act;
            idx = n.parent;
        }
        r.path.push_back({start.x, start.y});
        for (auto it = rev.rbegin(); it != rev.rend(); ++it) r.path.push_back(*it);
        return r;
    }

    // Straight projection for drawing: `first` input on frame 0, `rest` afterwards.
    // Returns true if it dies (X at the last point).
    bool simPath(S s, bool first, bool rest, int H, std::vector<CCPoint>& pts) {
        pts.push_back({s.x, s.y});
        for (int f = 0; f < H; ++f) {
            if (!stepGen(s, f == 0 ? first : rest)) return true;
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
// Every gamemode is simulated against a snapshot of the level's solids and hazards.
// Cube: exact jump-timing search. All other modes: beam search over hold/release,
// using dynamics measured from the real player. A red X is a simulated fatal collision.
class $modify(AutoBotPlayLayer, PlayLayer) {
    struct Fields {
        bool isHolding = false;
        bool tapPending = false;
        float lastJumpX = -1e9f;
        GameObject* triggeredOrb = nullptr;
        CCLabelBMFont* debugLabel = nullptr;
        CCDrawNode* noClickDraw = nullptr;
        CCDrawNode* clickDraw = nullptr;
        CCDrawNode* planDraw = nullptr;
        int noClickScore = 0;
        int clickScore = 0;
        bool noClickDies = false;
        bool clickDies = false;
        int hazardsAhead = 0;
        float nearestHazardX = 0.f;
        int planDepth = 0;
        bool planDies = false;

        // frame-to-frame tracking used to measure the real physics
        bool havePrev = false;
        bool havePrevD = false;
        bool prevGrounded = false;
        bool prevHoldDec = false;
        bool prevEdge = false;
        int prevMode = -1;
        int prevG = 1;
        float prevX = 0.f, prevY = 0.f, prevD = 0.f;
        int lastDySign = 0;
        int stuckFrames = 0;
        int holdAge = 0;
    };

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        buildGrid(this);
        g_floorY = DEFAULT_FLOOR;
        g_ceilY = NO_BOUND;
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
        // Draw in the object layer so world coordinates line up with the screen.
        if (m_objectLayer) {
            if (!m_fields->noClickDraw) {
                m_fields->noClickDraw = CCDrawNode::create();
                if (m_fields->noClickDraw) m_objectLayer->addChild(m_fields->noClickDraw, 9996);
            }
            if (!m_fields->clickDraw) {
                m_fields->clickDraw = CCDrawNode::create();
                if (m_fields->clickDraw) m_objectLayer->addChild(m_fields->clickDraw, 9997);
            }
            if (!m_fields->planDraw) {
                m_fields->planDraw = CCDrawNode::create();
                if (m_fields->planDraw) m_objectLayer->addChild(m_fields->planDraw, 9998);
            }
        }
    }

    void clearForecast() {
        for (auto d : {m_fields->noClickDraw, m_fields->clickDraw, m_fields->planDraw}) {
            if (d) { d->clear(); d->setVisible(false); }
        }
        m_fields->noClickDies = m_fields->clickDies = false;
        m_fields->noClickScore = m_fields->clickScore = 0;
    }

    void resetTracking() {
        m_fields->havePrev = false;
        m_fields->havePrevD = false;
        m_fields->prevHoldDec = false;
        m_fields->prevEdge = false;
        m_fields->holdAge = 0;
        m_fields->stuckFrames = 0;
        m_fields->lastDySign = 0;
    }

    void updateDebug(const S& s, const char* decision) {
        if (!m_fields->debugLabel) return;
        bool visible = Mod::get()->getSettingValue<bool>("debug-overlay");
        m_fields->debugLabel->setVisible(visible);
        if (!visible) return;
        Phys& P = phys(s.mode, s.g);
        std::string text = fmt::format(
            "BOT {} {} g{} {} HOLD {}\nX {:.1f} Y {:.1f} vy {:.2f} speed {:.2f}\nHazards {} nearest dx {:.1f}\nBLUE no-click {} ({}f)  ORANGE click {} ({}f)\nPlan depth {} {}  floor {:.0f} ceil {}\nPhys aHold {:.2f} aRel {:.2f} tap {:.2f} wave {:.2f}/{:.2f}\nLearned bad jumps {} deaths {}\nChoice: {}",
            Mod::get()->getSettingValue<bool>("enabled") ? "ON" : "OFF",
            modeName(s.mode), s.g, s.ground ? "GROUND" : "AIR", m_fields->isHolding ? "YES" : "NO",
            s.x, s.y, s.vy, s.speed,
            m_fields->hazardsAhead, m_fields->nearestHazardX,
            m_fields->noClickDies ? "X" : "SAFE", m_fields->noClickScore,
            m_fields->clickDies ? "X" : "SAFE", m_fields->clickScore,
            m_fields->planDepth, m_fields->planDies ? "(X)" : "(safe)", g_floorY,
            g_ceilY > NO_BOUND * 0.5f ? std::string("?") : fmt::format("{:.0f}", g_ceilY),
            P.aHold, P.aRel, P.tapV, P.waveUp, P.waveDown,
            g_badJump.size(), g_deaths.size(), decision);
        m_fields->debugLabel->setString(text.c_str());
    }

    // Inputs go through GJBaseGameLayer::handleButton, the game's own input path.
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

    // Measure the real physics from consecutive frames so the simulation matches the game.
    void learnPhysics(const S& s, bool grounded, float dt, float frames) {
        auto f = m_fields.self();
        if (!f->havePrev || f->prevMode != s.mode || f->prevG != s.g || dt <= 0.004f) {
            f->havePrevD = false;
            return;
        }
        Phys& P = phys(s.mode, s.g);
        float d = (s.y - f->prevY) / frames;
        float dx = s.x - f->prevX;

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

        bool free = !grounded && !f->prevGrounded && !f->prevEdge && !jumpedOff;
        if (free && f->havePrevD && frames > 0.5f) {
            float a = (d - f->prevD) / frames;
            if (std::fabs(a) < 3.f) {
                switch (s.mode) {
                    case M_SHIP:
                        if (f->prevHoldDec) learnVal(P.aHold, P.n[0], a);
                        else learnVal(P.aRel, P.n[1], a);
                        break;
                    case M_ROBOT:
                        if (f->prevHoldDec && f->holdAge < P.holdMax) learnVal(P.aHold, P.n[0], a);
                        else learnVal(P.aRel, P.n[1], a);
                        break;
                    case M_UFO: case M_BALL: case M_SPIDER: case M_SWING:
                        learnVal(P.aRel, P.n[1], a);
                        break;
                    default:
                        break;
                }
                // steady velocity == terminal velocity
                if (s.mode != M_CUBE && std::fabs(a) < 0.03f && std::fabs(d) > 0.5f) {
                    if (d > 0.f) P.vMax += (d - P.vMax) * 0.25f;
                    else P.vMin += (d - P.vMin) * 0.25f;
                }
            }
        }
        if (free && d > P.vMax) P.vMax = d;
        if (free && d < P.vMin) P.vMin = d;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        ensureOverlays();
        initPhys();

        auto f = m_fields.self();
        auto p = m_player1;
        if (!p) { clearForecast(); releaseIfHolding(); resetTracking(); return; }

        auto mod = Mod::get();
        bool enabled = mod->getSettingValue<bool>("enabled");
        bool preview = mod->getSettingValue<bool>("trajectory-preview");
        bool debug = mod->getSettingValue<bool>("debug-overlay");
        float lookahead = mod->getSettingValue<float>("lookahead-distance");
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
        S s{p->getPositionX(), p->getPositionY(), 0.f, SPEED_UNIT * (float)p->m_playerSpeed,
            false, 0.f, f->isHolding, g, mode, half, f->holdAge};

        if (p->m_isDead) {
            clearForecast();
            f->triggeredOrb = nullptr;
            f->tapPending = false;
            releaseIfHolding();
            resetTracking();
            updateDebug(s, "waiting for reset");
            return;
        }

        if (f->tapPending) {
            releaseIfHolding();
            f->tapPending = false;
            s.held = false;
        }

        // Real vertical velocity (displacement per 60 Hz frame) from consecutive positions.
        if (f->havePrev && f->prevMode == mode && f->prevG == g && dt > 0.004f)
            s.vy = (s.y - f->prevY) / frames;

        // Grounded: the game's flag, or a measurable surface under the player.
        bool grounded = p->m_isOnGround;
        float launch = 0.f;
        bool supported = probeSupport(s, launch);
        if (!grounded && supported && std::fabs(s.vy) < 0.6f) grounded = true;
        if (!grounded && g == 1 && s.y - half <= g_floorY + 0.5f && std::fabs(s.vy) < 0.6f) grounded = true;
        if (!grounded && g == -1 && s.y + half >= g_ceilY - 0.5f && std::fabs(s.vy) < 0.6f) grounded = true;
        s.ground = grounded;
        s.launch = supported ? launch : 0.f;
        if (grounded) f->holdAge = 0;
        else if (f->isHolding) ++f->holdAge;
        s.holdAge = f->holdAge;

        // Learn level floor / ceiling heights that are not objects.
        if (p->m_isOnGround && !supported) {
            if (g == 1) { if (std::fabs(g_floorY - (s.y - half)) > 0.5f) g_floorY = s.y - half; }
            else if (std::fabs(g_ceilY - (s.y + half)) > 0.5f) g_ceilY = s.y + half;
        }
        if (mode != M_CUBE && f->havePrev && f->prevMode == mode && dt > 0.004f && !p->m_isOnGround) {
            float dy = s.y - f->prevY;
            if (std::fabs(dy) > 0.05f) { f->lastDySign = dy > 0.f ? 1 : -1; f->stuckFrames = 0; }
            else ++f->stuckFrames;
            if (f->stuckFrames >= 3 && f->lastDySign != 0) {
                bool near = query(s.x - half - 4.f, s.y - half - 4.f, s.x + half + 4.f, s.y + half + 4.f,
                    [](const Box&) { return true; });
                if (!near) {
                    if (f->lastDySign > 0) g_ceilY = s.y + half;
                    else g_floorY = s.y - half;
                }
            }
        } else if (mode == M_CUBE || p->m_isOnGround) {
            f->stuckFrames = 0;
        }

        if (enabled) learnPhysics(s, p->m_isOnGround, dt, frames);
        if (f->havePrev && f->prevMode == mode && f->prevG == g && dt > 0.004f) {
            f->prevD = (s.y - f->prevY) / frames;
            f->havePrevD = true;
        } else {
            f->havePrevD = false;
        }
        f->prevX = s.x;
        f->prevY = s.y;
        f->prevMode = mode;
        f->prevG = g;
        f->prevGrounded = p->m_isOnGround;
        f->havePrev = true;

        // Hazard stats for the debug overlay.
        f->hazardsAhead = 0;
        f->nearestHazardX = lookahead;
        if (debug) {
            std::unordered_set<int> seen;
            query(s.x - 15.f, 0.f, s.x + lookahead, 4000.f, [&](const Box& b) {
                if (!b.hazard || !seen.insert(b.id).second) return false;
                ++f->hazardsAhead;
                f->nearestHazardX = std::min(f->nearestHazardX, (b.x1 + b.x2) * 0.5f - s.x);
                return false;
            });
        }

        // Forecast paths. Blue = no input, orange = click now (cube) / hold (other modes).
        bool needPaths = preview || debug;
        if (needPaths && f->noClickDraw && f->clickDraw && f->planDraw) {
            std::vector<CCPoint> noClick, click;
            f->noClickDies = simPath(s, false, false, H, noClick);
            f->clickDies = simPath(s, true, mode != M_CUBE, H, click);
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
                for (auto& dpt : g_deaths) drawX(f->noClickDraw, dpt, {1.f, 0.4f, 0.f, 0.8f}, 5.f);
            }
            f->noClickScore = (int)noClick.size() - 1;
            f->clickScore = (int)click.size() - 1;
        } else if (!needPaths) {
            clearForecast();
        }
        if (f->planDraw) { f->planDraw->clear(); f->planDraw->setVisible(preview); }

        if (!enabled || m_hasCompletedLevel) {
            f->triggeredOrb = nullptr;
            releaseIfHolding();
            f->prevHoldDec = false;
            f->prevEdge = false;
            f->havePrev = false;
            updateDebug(s, "inactive");
            return;
        }

        bool heldBefore = f->isHolding;
        const char* decision = "idle";

        // Orbs: press once per orb while inside its activation window.
        bool orbModes = mode == M_CUBE || mode == M_UFO || mode == M_BALL || mode == M_ROBOT || mode == M_SPIDER;
        GameObject* orb = orbModes ? findOrb(s.x, s.y) : nullptr;
        if (orb) {
            if (f->triggeredOrb != orb) {
                releaseIfHolding();
                f->triggeredOrb = orb;
                holdButton();
            }
            decision = "orb";
        } else {
            f->triggeredOrb = nullptr;
            if (mode == M_CUBE) {
                if (s.ground) {
                    int a = branchScore(s, true, H);
                    int b = branchScore(s, false, H);
                    f->clickScore = a;
                    f->noClickScore = b;
                    int margin = g_badJump.count((int)(s.x / 6.f)) ? 8 : 0;   // learned: avoid this timing
                    if (a > b + margin) { tapJump(s.x); decision = "click"; }
                    else { releaseIfHolding(); decision = "no-click"; }
                } else {
                    releaseIfHolding();
                    decision = "airborne";
                }
            } else {
                BeamResult r = beamPlan(s, f->isHolding, std::min(H, 90));
                f->planDepth = r.depth;
                f->planDies = r.dies;
                if (preview && f->planDraw) {
                    for (size_t i = 1; i < r.path.size(); ++i)
                        f->planDraw->drawSegment(r.path[i - 1], r.path[i], 2.5f, {0.2f, 1.f, 0.35f, 0.95f});
                    if (r.dies && !r.path.empty()) drawX(f->planDraw, r.path.back(), {1.f, 0.05f, 0.05f, 1.f});
                }
                if (r.hold) holdButton(); else releaseIfHolding();
                decision = r.hold ? "hold" : "release";
            }
        }

        f->prevHoldDec = f->isHolding;
        f->prevEdge = f->isHolding && !heldBefore;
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
        resetTracking();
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
        g_floorY = DEFAULT_FLOOR;
        g_ceilY = NO_BOUND;
        PlayLayer::onQuit();
    }
};
