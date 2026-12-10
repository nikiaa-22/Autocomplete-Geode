#pragma once
// Deterministic 60 Hz frame stepper for every gamemode. Pure function of the state S
// and the level snapshot, so repeated rollouts always give identical results.
#include "World.hpp"

namespace tb {
enum Mode { M_CUBE = 0, M_SHIP, M_UFO, M_BALL, M_WAVE, M_ROBOT, M_SPIDER, M_SWING, M_COUNT };
inline const char* modeName(int m) {
    static const char* n[] = {"CUBE", "SHIP", "UFO", "BALL", "WAVE", "ROBOT", "SPIDER", "SWING"};
    return n[m];
}

struct S {
    float x, y, vy, speed;
    bool ground;
    float launch;       // vertical launch when leaving a rising slope
    bool held;          // input state during the previous frame (click edges)
    int g;              // +1 normal gravity, -1 upside down
    int mode;
    float half;         // hitbox half-size
    int holdAge;        // frames held since leaving the ground (robot)
    int dir;            // +1 right, -1 left (direction-change triggers)
    float t;            // frames since the rollout started (moving-object prediction)
    bool dash;          // dash orb in progress
    float dashAng;
    int dashT;
    bool dashFlip;
    int orbUsed;        // orb / pad already consumed
    int padUsed;
    int lastOrbSeen;
    int orbArc;         // distinct orbs the path passed through
    int fired;          // orbs actually activated
    int lastFired;
    uint32_t coinMask;  // collected coins (bit i == g_planCoins[i])
    bool touch;         // touched a solid this frame (wave hugging penalty)
};

inline S makeState(float x, float y, float vy, float speed, bool ground, bool held, int g, int mode,
                   float half, int holdAge, int dir) {
    S s{};
    s.x = x; s.y = y; s.vy = vy; s.speed = speed; s.ground = ground; s.held = held;
    s.g = g; s.mode = mode; s.half = half; s.holdAge = holdAge; s.dir = dir;
    s.orbUsed = s.padUsed = s.lastOrbSeen = s.lastFired = -1;
    return s;
}

struct Phys {
    float aHold, aRel, vMax, vMin, tapV, waveUp, waveDown;
    int holdMax;
    int n[5];
};
inline Phys g_phys[M_COUNT][2];
inline bool g_physReady = false;
inline float g_floorY = cfg::DEFAULT_FLOOR;
inline float g_ceilY = cfg::NO_BOUND;
inline float g_killY = -1e9f;

inline Phys mk(float aH, float aR, float vMx, float vMn, float tap, float wu, float wd, int hm) {
    Phys p{};
    p.aHold = aH; p.aRel = aR; p.vMax = vMx; p.vMin = vMn; p.tapV = tap;
    p.waveUp = wu; p.waveDown = wd; p.holdMax = hm;
    return p;
}
inline void setPhys(int m, const Phys& p) {
    g_phys[m][0] = p;
    Phys q = p;
    q.aHold = -p.aHold; q.aRel = -p.aRel; q.vMax = -p.vMin; q.vMin = -p.vMax;
    q.tapV = -p.tapV; q.waveUp = -p.waveUp; q.waveDown = -p.waveDown;
    g_phys[m][1] = q;
}
// Starting guesses; every value is replaced by what the bot observes on the real player.
inline void initPhys() {
    if (g_physReady) return;
    g_physReady = true;
    using namespace cfg;
    setPhys(M_CUBE,   mk(0.f,   -GRAV,  0.f,  -MAX_FALL, JUMP_V, 1.f, -1.f, 0));
    setPhys(M_SHIP,   mk(0.55f, -0.65f, 8.f,  -6.4f,     0.f,    1.f, -1.f, 0));
    setPhys(M_UFO,    mk(0.f,   -0.55f, 12.f, -9.f,      7.0f,   1.f, -1.f, 0));
    setPhys(M_BALL,   mk(0.f,   -0.60f, 12.f, -12.f,     0.f,    1.f, -1.f, 0));
    setPhys(M_WAVE,   mk(0.f,   0.f,    0.f,  0.f,       0.f,    1.f, -1.f, 0));
    setPhys(M_ROBOT,  mk(-0.3f, -0.9f,  12.f, -15.f,     6.5f,   1.f, -1.f, 12));
    setPhys(M_SPIDER, mk(0.f,   -0.9f,  15.f, -15.f,     0.f,    1.f, -1.f, 0));
    setPhys(M_SWING,  mk(0.f,   -0.70f, 8.f,  -8.f,      0.f,    1.f, -1.f, 0));
}
inline Phys& phys(int mode, int g) { initPhys(); return g_phys[mode][g == 1 ? 0 : 1]; }
inline void learnVal(float& v, int& n, float obs) {
    if (n == 0) v = obs; else v += (obs - v) * 0.25f;
    if (n < 1000) ++n;
}

inline float slopeSurface(const Box& b, float x) {
    float w = std::max(b.x2 - b.x1, 1.f);
    x = std::clamp(x, b.x1, b.x2);
    float t = (b.slope == 1) ? (x - b.x1) / w : (b.x2 - x) / w;
    return b.y1 + t * (b.y2 - b.y1);
}
inline float slopeLeadX(const Box& b, const S& s) { return b.slope == 1 ? s.x + s.half : s.x - s.half; }

// 0 = nothing, 1 = flat top, 2 = slope. launch = slope launch speed.
inline int supportKind(const S& s, float& launch) {
    int kind = 0;
    launch = 0.f;
    if (s.g == 1) {
        query(s.x - s.half + 1.f, s.y - s.half - 1.5f, s.x + s.half - 1.f, s.y - s.half + 0.5f,
            [&](const Box& b) {
                if (b.hazard || b.pad) return false;
                if (b.slope == 1 || b.slope == 2) {
                    float sy = slopeSurface(b, slopeLeadX(b, s));
                    if (std::fabs(sy - (s.y - s.half)) < 2.f) {
                        kind = 2; launch = (b.slope == 1) ? s.speed * b.tan : 0.f; return true;
                    }
                    return false;
                }
                if (std::fabs(b.y2 - (s.y - s.half)) < 2.f) { kind = 1; return true; }
                return false;
            });
    } else {
        query(s.x - s.half + 1.f, s.y + s.half - 0.5f, s.x + s.half - 1.f, s.y + s.half + 1.5f,
            [&](const Box& b) {
                if (b.hazard || b.pad) return false;
                if (std::fabs(b.y1 - (s.y + s.half)) < 2.f) { kind = 1; return true; }
                return false;
            });
    }
    return kind;
}
inline bool probeSupport(const S& s, float& launch) { return supportKind(s, launch) != 0; }

inline void clampVy(S& s, const Phys& P) {
    if (s.vy > P.vMax) s.vy = P.vMax;
    if (s.vy < P.vMin) s.vy = P.vMin;
}

// Index of the orb the player currently overlaps, or -1.
inline int orbOverlapIdx(const S& s) {
    if (g_orbs.empty()) return -1;
    float rx = s.half + cfg::ORB_RX, ry = s.half + cfg::ORB_RY;
    auto it = std::lower_bound(g_orbs.begin(), g_orbs.end(), s.x - rx,
        [](const Orb& o, float v) { return o.x < v; });
    for (; it != g_orbs.end() && it->x <= s.x + rx; ++it)
        if (std::fabs(it->y - s.y) <= ry) return (int)(it - g_orbs.begin());
    return -1;
}

inline void applyOrb(S& s, const Orb& o, int idx) {
    using namespace cfg;
    float up = (float)s.g;
    switch (o.kind) {
        case OK_YELLOW: s.vy = ORB_YELLOW * up; break;
        case OK_PINK:   s.vy = ORB_PINK * up; break;
        case OK_RED:    s.vy = ORB_RED * up; break;
        case OK_BLACK:  s.vy = -ORB_BLACK * up; break;
        case OK_BLUE:   s.g = -s.g; s.vy = -(float)s.g * ORB_BLUE_PUSH; break;
        case OK_GREEN:  s.g = -s.g; s.vy = -(float)s.g * ORB_GREEN; break;
        default:        // dash orbs
            s.dash = true; s.dashT = 0; s.dashAng = o.ang; s.dashFlip = (o.kind == OK_DASHPINK); s.vy = 0.f;
            break;
    }
    s.ground = false;
    s.launch = 0.f;
    s.orbUsed = idx;
    s.lastFired = idx;
    ++s.fired;
}

inline void applyPad(S& s, const Box& b) {
    using namespace cfg;
    float d = (float)b.padDir;
    switch (b.padKind) {
        case 0: s.vy = PAD_YELLOW * d; break;
        case 1: s.vy = PAD_PINK * d; break;
        case 2: s.vy = PAD_RED * d; break;
        default: s.g = -b.padDir; s.vy = PAD_BLUE_PUSH * d; break;
    }
    s.ground = false;
    s.launch = 0.f;
    s.padUsed = b.id;
}

// Advance one frame with the given input. Returns false if the player dies.
inline bool stepGen(S& s, bool hold) {
    using namespace cfg;
    Phys* P = &phys(s.mode, s.g);
    bool edge = hold && !s.held;
    bool wasGround = s.ground;
    bool jumped = false;
    s.held = hold;
    s.touch = false;
    float dxMove = s.speed * (float)s.dir;

    // orbs: a click -- fresh OR buffered (button already held when the orb is touched) -- fires it
    if (hold && s.mode != M_WAVE) {
        int oi = orbOverlapIdx(s);
        if (oi >= 0 && oi != s.orbUsed) {
            applyOrb(s, g_orbs[oi], oi);
            P = &phys(s.mode, s.g);
            edge = false;
            wasGround = false;
        }
    }
    {   // path statistics: distinct orbs the arc passes through
        int oi = orbOverlapIdx(s);
        if (oi >= 0 && oi != s.lastOrbSeen) { ++s.orbArc; s.lastOrbSeen = oi; }
    }

    // dash orbs: hold keeps dashing, release ends it
    bool dashing = false;
    if (s.dash) {
        if (hold && s.dashT < DASH_MAX) {
            ++s.dashT;
            float sp = s.speed * g_dashMult;
            dxMove = sp * std::cos(s.dashAng) * (float)s.dir;
            s.vy = sp * std::sin(s.dashAng);
            s.ground = false;
            dashing = true;
        } else {
            s.dash = false;
            s.vy = 0.f;
            if (s.dashFlip) { s.g = -s.g; P = &phys(s.mode, s.g); }
        }
    }

    if (!dashing) switch (s.mode) {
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
                        [&](const Box& b) { if (!b.hazard && !b.pad && b.y1 < best) best = b.y1; return false; });
                    if (best < NO_BOUND * 0.5f) { s.y = best - s.half; teleported = true; }
                } else {
                    float best = g_floorY;
                    query(s.x - s.half, s.y - s.half - 1500.f, s.x + s.half, s.y - s.half,
                        [&](const Box& b) { if (!b.hazard && !b.pad && b.y2 > best) best = b.y2; return false; });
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
    float ox = s.x;
    s.x += dxMove;
    s.y += s.vy;
    if (dirCrossings(ox, s.x) & 1) s.dir = -s.dir;       // direction-change trigger
    s.t += 1.f;

    bool landed = false;
    bool boosted = false;
    float launch = 0.f;
    if (s.g == 1) {
        if (s.y - s.half <= g_floorY) { s.y = g_floorY + s.half; if (s.vy < 0.f) s.vy = 0.f; landed = true; }
        if (s.y + s.half >= g_ceilY) { s.y = g_ceilY - s.half; if (s.vy > 0.f) s.vy = 0.f; }
    } else {
        if (s.y + s.half >= g_ceilY) { s.y = g_ceilY - s.half; if (s.vy > 0.f) s.vy = 0.f; landed = true; }
        if (s.y - s.half <= g_floorY) { s.y = g_floorY + s.half; if (s.vy < 0.f) s.vy = 0.f; }
    }
    if (s.y + s.half < g_killY) return false;            // bottomless pit

    bool dead = false;
    queryAll(s.t, s.x - s.half, s.y - s.half, s.x + s.half, s.y + s.half, [&](const Box& b) {
        if (b.pad) {
            if (s.padUsed != b.id) { applyPad(s, b); landed = false; boosted = true; prevBottom = s.y - s.half; }
            return false;
        }
        if (b.hazard) { dead = true; return true; }

        if (s.g == 1 && (b.slope == 1 || b.slope == 2)) {
            float sy = slopeSurface(b, slopeLeadX(b, s));
            float bottom = s.y - s.half;
            if (bottom >= sy - 0.01f) return false;
            float tol = 10.f + s.speed * b.tan;
            if (s.vy <= 0.f && prevBottom >= sy - tol) {
                s.y = sy + s.half; s.vy = 0.f; landed = true; s.touch = true;
                launch = (b.slope == 1) ? s.speed * b.tan : 0.f;
                return false;
            }
            dead = true;
            return true;
        }
        if (s.g == 1) {
            if (s.vy <= 0.f && prevBottom >= b.y2 - 10.f) {
                s.y = b.y2 + s.half; s.vy = 0.f; landed = true; launch = 0.f; s.touch = true;
                return false;
            }
            if (s.vy > 0.f && prevTop <= b.y1 + 10.f) {
                s.y = b.y1 - s.half; s.vy = 0.f; s.touch = true;
                return false;
            }
        } else {
            if (s.vy >= 0.f && prevTop <= b.y1 + 10.f) {
                s.y = b.y1 - s.half; s.vy = 0.f; landed = true; s.touch = true;
                return false;
            }
            if (s.vy < 0.f && prevBottom >= b.y2 - 10.f) {
                s.y = b.y2 + s.half; s.vy = 0.f; s.touch = true;
                return false;
            }
        }
        dead = true;                                     // hit a wall / side
        return true;
    });
    if (dead) return false;

    if (!landed && ((s.g == 1 && s.vy <= 0.f) || (s.g == -1 && s.vy >= 0.f))) {
        float l = 0.f;
        if (probeSupport(s, l)) { landed = true; launch = l; }
    }

    if (landed) {
        s.launch = launch;
        if (s.dash) { s.dash = false; }                  // landing ends a dash
    } else {
        if (s.mode == M_CUBE && wasGround && !jumped && s.g == 1 && !dashing && !boosted) s.vy = s.launch;
        s.launch = 0.f;
    }
    s.ground = landed;

    // coins
    for (int i = 0; i < (int)g_planCoins.size(); ++i) {
        if (s.coinMask & (1u << i)) continue;
        const Coin& c = g_planCoins[i];
        if (std::fabs(s.x - c.x) <= s.half + cfg::COIN_R && std::fabs(s.y - c.y) <= s.half + cfg::COIN_R)
            s.coinMask |= (1u << i);
    }
    return true;
}

// Straight projection for drawing: `first` input on frame 0, `rest` afterwards.
inline bool simPath(S s, bool first, bool rest, int H, std::vector<CCPoint>& pts) {
    pts.push_back({s.x, s.y});
    for (int f = 0; f < H; ++f) {
        if (!stepGen(s, f == 0 ? first : rest)) return true;
        pts.push_back({s.x, s.y});
    }
    return false;
}
}
