#pragma once
// Decision making. Cube: deterministic jump-timing search with orb forks and click BUFFERING,
// coin routing, ledge / overhead rules, long-range tie-breaks and never-ending chained paths.
// Dash orbs: hold-vs-release evaluation. Flying modes: beam search + a large set of candidate
// trajectories (let-go, hold, hold/release pulses, spam cadences, goal-seeking controllers).
#include "Guidance.hpp"
#include "Learning.hpp"

namespace tb {
// ============================================================ cube / orb planner
struct Press { int f; int len; };                       // press at frame f, held for len frames
struct Res {
    int frames = 0; int coins = 0; int orbs = 0; int fired = 0; float pen = 0.f;
    std::vector<Press> pr;                              // the plan itself (for never-ending paths)
};
inline int pop32(uint32_t v) { int c = 0; while (v) { v &= v - 1; ++c; } return c; }
inline float value(const Res& r, int H) {
    float v = r.frames >= H ? 100000.f + (float)r.coins * cfg::COIN_REWARD + (float)r.orbs * cfg::ORB_ARC_BONUS +
                              (float)r.fired * cfg::ORB_FIRE_BONUS
                            : (float)r.frames * 100.f;
    return v - r.pen * cfg::PEN_WEIGHT;
}
inline bool orbCand(const S& s) {
    if (s.mode == M_WAVE) return false;
    int oi = orbOverlapIdx(s);
    return oi >= 0 && oi != s.orbUsed;
}
inline bool coinsLeft(const S& s) { return (int)g_planCoins.size() > pop32(s.coinMask); }

// Frames until an orb can be touched with no input (0 = overlapping now, -1 = none / dies first).
inline int framesToOrb(S s, int maxF) {
    for (int i = 0; i <= maxF; ++i) {
        if (orbCand(s)) return i;
        if (!stepGen(s, false)) return -1;
    }
    return -1;
}
// Press now and KEEP holding (click buffering) until an orb fires or maxF frames pass.
inline bool holdUntilOrb(S& s, int maxF, int& used) {
    int f0 = s.fired;
    used = 0;
    for (; used < maxF; ) {
        if (!stepGen(s, true)) return false;
        ++used;
        if (s.fired > f0) break;
    }
    return true;
}

// Orb-to-platform / orb-to-orb validation: after pressing an orb the path must reach a
// safe walkable landing, or chain into another orb that does. Dash-aware.
inline bool validateOrbBranch(S s, int depth) {
    if (s.dash) {
        static const int ks[] = {0, 2, 4, 6, 8, 12, 16, 24, 32};
        for (int k : ks) {
            if (s.dashT + k > cfg::DASH_MAX) break;
            S c = s;
            bool alive = true;
            for (int i = 0; i < k; ++i) { if (!stepGen(c, true)) { alive = false; break; } if (!c.dash) break; }
            if (!alive) break;
            if (!stepGen(c, false)) continue;
            if (validateOrbBranch(c, depth)) return true;
        }
        return false;
    }
    int settle = 0;
    for (int f = 0; f < 160; ++f) {
        if (!stepGen(s, false)) return false;
        if (s.ground) { if (++settle >= cfg::ORB_SETTLE) return true; } else settle = 0;
        if (depth > 0 && !s.ground && orbCand(s)) {
            S j = s;
            if (stepGen(j, true) && validateOrbBranch(j, depth - 1)) return true;
        }
    }
    return true;
}

inline Res survive(S s, int left, int H, bool coinSearch);

// A dash in progress: the rollout may keep holding for k more frames before releasing.
inline Res surviveDash(S s, int left, int H, bool coinSearch) {
    static const int ks[] = {0, 2, 4, 6, 8, 12, 16, 24, 32};
    Res best;
    bool any = false;
    for (int k : ks) {
        if (s.dashT + k > cfg::DASH_MAX) break;
        S c = s;
        int used = 0;
        bool alive = true;
        for (; used < k && used < H; ++used) {
            if (!stepGen(c, true)) { alive = false; break; }
            if (!c.dash) break;
        }
        Res r;
        if (!alive) r.frames = used;
        else if (used >= H) { r.frames = H; r.coins = pop32(c.coinMask); r.orbs = c.orbArc; r.fired = c.fired; }
        else if (!stepGen(c, false)) r.frames = used;
        else {
            Res sub = survive(c, left, H - used - 1, coinSearch);
            r.frames = used + 1 + sub.frames; r.coins = sub.coins; r.orbs = sub.orbs; r.fired = sub.fired; r.pen = sub.pen;
        }
        if (!any || value(r, H) > value(best, H)) { best = r; any = true; }
        if (!alive) break;
    }
    return best;
}

// Frames survived with no input; if that dies (or coins remain) search presses from every
// ground / orb frame before it, TAPS and BUFFERED holds (stride 1 => deterministic, earliest
// surviving press wins ties). The best plan is returned in Res::pr.
inline Res survive(S s, int left, int H, bool coinSearch) {
    Res base;
    if (H <= 0) return base;
    if (s.dash) return surviveDash(s, left, H, coinSearch);
    std::vector<S> states;
    states.reserve((size_t)H);
    int d = H;
    S last = s;
    for (int f = 0; f < H; ++f) {
        states.push_back(s);
        last = s;
        if (!stepGen(s, false)) { d = f; break; }
    }
    if (d >= H) last = s;
    base.frames = d; base.coins = pop32(last.coinMask); base.orbs = last.orbArc; base.fired = last.fired;
    if (left <= 0) return base;
    if (d >= H && !(coinSearch && coinsLeft(last))) return base;

    Res best = base;
    int searchTo = (d >= H) ? H : d;
    for (int f = 0; f < searchTo; ++f) {
        const S& st = states[(size_t)f];
        // (a) tap: ground jump, or an orb that is overlapped right now
        if (st.ground || orbCand(st)) {
            S j = st;
            if (stepGen(j, true) && !(j.fired > st.fired && !validateOrbBranch(j, 2))) {
                Res sub = survive(j, left - 1, H - f - 1, coinSearch);
                Res cand;
                cand.frames = f + 1 + sub.frames; cand.coins = sub.coins; cand.orbs = sub.orbs; cand.fired = sub.fired;
                cand.pen = sub.pen + penalty(st.mode, st.x, st.y, true);
                cand.pr.push_back({f, 1});
                for (const Press& p : sub.pr) cand.pr.push_back({p.f + f + 1, p.len});
                if (value(cand, H) > value(best, H)) best = cand;
                if (!coinSearch && cand.frames >= H && cand.pen <= 0.f) return cand;
            }
        }
        // (b) buffered click: press early and hold until the orb is touched
        if (!st.ground && !orbCand(st)) {
            int t = framesToOrb(st, 10);
            if (t > 0) {
                S j = st;
                int used = 0;
                if (holdUntilOrb(j, t + 2, used) && j.fired > st.fired && validateOrbBranch(j, 2)) {
                    Res sub = survive(j, left - 1, H - f - used, coinSearch);
                    Res cand;
                    cand.frames = f + used + sub.frames; cand.coins = sub.coins; cand.orbs = sub.orbs; cand.fired = sub.fired;
                    cand.pen = sub.pen + penalty(st.mode, st.x, st.y, true);
                    cand.pr.push_back({f, used});
                    for (const Press& p : sub.pr) cand.pr.push_back({p.f + f + used, p.len});
                    if (value(cand, H) > value(best, H)) best = cand;
                    if (!coinSearch && cand.frames >= H && cand.pen <= 0.f) return cand;
                }
            }
        }
    }
    return best;
}

inline Res branchRes(S s, bool press, int H, bool coinSearch) {
    S before = s;
    Res r;
    if (!stepGen(s, press)) return r;
    Res sub = survive(s, coinSearch ? 2 : 1, H - 1, coinSearch);
    r.frames = 1 + sub.frames; r.coins = sub.coins; r.orbs = sub.orbs; r.fired = sub.fired;
    r.pen = sub.pen + penalty(before.mode, before.x, before.y, press);
    if (press) r.pr.push_back({0, 1});
    for (const Press& p : sub.pr) r.pr.push_back({p.f + 1, p.len});
    return r;
}

// Buffered click: press now, hold until the orb fires. frames == -1 means "not possible / unsafe".
inline Res branchResBuf(S s, int H, bool coinSearch, int maxHold) {
    S before = s;
    Res r;
    r.frames = -1;
    int used = 0;
    if (!holdUntilOrb(s, maxHold, used)) { r.frames = 0; return r; }
    if (s.fired <= before.fired) return r;
    if (!validateOrbBranch(s, 2)) return r;
    Res sub = survive(s, coinSearch ? 2 : 1, H - used, coinSearch);
    r.frames = used + sub.frames; r.coins = sub.coins; r.orbs = sub.orbs; r.fired = sub.fired;
    r.pen = sub.pen + penalty(before.mode, before.x, before.y, true);
    r.pr.push_back({0, used});
    for (const Press& p : sub.pr) r.pr.push_back({p.f + used, p.len});
    return r;
}

inline bool closeObjectAbove(const S& s, float margin) {
    float y0 = s.g == 1 ? s.y + s.half : s.y - s.half - margin;
    return query(s.x - s.half + 1.f, y0, s.x + s.half - 1.f, y0 + margin, [](const Box& b) { return !b.pad; });
}
inline bool approachingObstacle(const S& s, float dist) {
    float x0 = s.dir > 0 ? s.x : s.x - dist, x1 = s.dir > 0 ? s.x + dist : s.x;
    float yb = s.g == 1 ? s.y - s.half + 4.f : s.y - 4000.f;
    float yt = s.g == 1 ? s.y + 4000.f : s.y + s.half - 4.f;
    return queryAll(s.t, x0, yb, x1, yt, [](const Box& b) { return !b.pad; });
}
inline bool nearLedge(S s) {
    for (int i = 0; i < 10; ++i) {
        if (!stepGen(s, false)) return false;
        if (!s.ground) return true;
    }
    return false;
}

struct CubeDecision {
    bool press = false;      // tap now
    bool buffer = false;     // press now and keep holding until the orb fires
    Res a, b, c;
    float va = 0.f, vb = 0.f, vc = -1e9f;
    bool gated = false, longUsed = false, forced = false, orbAhead = false;
    bool nearLedgeF = false, approaching = false, overhead = false, topEdge = false;
    int tOrb = -1;
    const char* why = "";
};

inline CubeDecision cubeDecide(const S& s, int H, bool coinSearch, int longH) {
    CubeDecision d;
    bool orbNow = orbCand(s);
    d.tOrb = framesToOrb(s, 10);
    d.orbAhead = d.tOrb >= 0;
    bool bufPossible = d.tOrb > 0 && !orbNow;
    if (!s.ground && !orbNow && !bufPossible) { d.why = "airborne"; return d; }

    d.overhead = closeObjectAbove(s, g_tun.closeOverhead);
    float launch = 0.f;
    int sk = s.ground ? supportKind(s, launch) : 0;
    d.nearLedgeF = s.ground && nearLedge(s);
    d.topEdge = s.g == 1 && s.ground && (sk == 2 || d.nearLedgeF);
    d.approaching = approachingObstacle(s, 150.f);

    d.a = branchRes(s, true, H, coinSearch);
    d.b = branchRes(s, false, H, coinSearch);
    if (bufPossible) d.c = branchResBuf(s, H, coinSearch, d.tOrb + 3);
    else d.c.frames = -1;

    bool allow = orbNow || bufPossible || (!d.overhead && (d.topEdge || d.approaching));
    // The straight-line (no-jump) rollout dies but a jump survives: never fall back to the flat line.
    bool needJump = d.b.frames < H && d.a.frames > d.b.frames;
    d.forced = needJump && !d.overhead;
    if (!allow && !d.forced) { d.gated = true; d.why = d.overhead ? "overhead" : "gated"; return d; }

    float va = value(d.a, H), vb = value(d.b, H);
    float vc = d.c.frames >= 0 ? value(d.c, H) : -1e9f;
    if (orbNow) {                                          // the orb must lead somewhere safe
        S j = s;
        if (!stepGen(j, true) || (j.fired > s.fired && !validateOrbBranch(j, 2))) va = -1e9f;
    }
    if (d.a.frames >= H && d.b.frames >= H && (d.topEdge || d.approaching) && longH > H && vc < -1e8f) {
        Res a2 = branchRes(s, true, longH, coinSearch), b2 = branchRes(s, false, longH, coinSearch);
        va = value(a2, longH); vb = value(b2, longH);
        d.longUsed = true;
        if (orbNow) { S j = s; if (!stepGen(j, true) || (j.fired > s.fired && !validateOrbBranch(j, 2))) va = -1e9f; }
    }
    d.va = va; d.vb = vb; d.vc = vc;
    // On a tie a buffered click wins: holding until the orb is touched tolerates timing error.
    d.buffer = vc > -1e8f && vc >= vb && vc >= va;
    d.press = !d.buffer && va > vb;
    d.why = d.buffer ? "buffer" : (d.press ? "press" : "wait");
    return d;
}

// ============================================================ dash orbs
struct DashDecision { bool hold = true; int bestK = 0; };
// Keep holding for k more frames vs release now. Pass 1 scores 16 release times cheaply,
// pass 2 re-scores the best three with follow-up jumps / orbs and a landing check.
inline DashDecision dashDecide(const S& s, int H) {
    static const int ks[] = {0, 1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40};
    struct C { int k; float v; };
    std::vector<C> cands;
    for (int k : ks) {
        if (s.dashT + k > cfg::DASH_MAX) break;
        S c = s;
        bool ok = true;
        for (int i = 0; i < k; ++i) { if (!stepGen(c, true)) { ok = false; break; } if (!c.dash) break; }
        if (!ok) break;                                    // holding longer dies
        S r = c;
        Res res;
        if (!stepGen(r, false)) res.frames = k;
        else { Res sub = survive(r, 0, H - k - 1, false); res.frames = k + 1 + sub.frames; res.coins = sub.coins; res.orbs = sub.orbs; res.fired = sub.fired; }
        float v = value(res, H);
        if (res.frames >= H && !validateOrbBranch(r, 1)) v -= 5000.f;       // bad landing zone
        cands.push_back({k, v});
    }
    DashDecision out;
    if (cands.empty()) { out.hold = false; return out; }
    std::stable_sort(cands.begin(), cands.end(), [](const C& a, const C& b) { return a.v > b.v; });
    float bestV = -1e30f;
    out.bestK = cands[0].k;
    int top = std::min((int)cands.size(), 3);
    for (int i = 0; i < top; ++i) {
        int k = cands[(size_t)i].k;
        S c = s;
        for (int j = 0; j < k; ++j) { if (!stepGen(c, true)) break; if (!c.dash) break; }
        Res res;
        if (!stepGen(c, false)) res.frames = k;
        else { Res sub = survive(c, 1, H - k - 1, false); res.frames = k + 1 + sub.frames; res.coins = sub.coins; res.orbs = sub.orbs; res.fired = sub.fired; }
        float v = value(res, H);
        if (v > bestV + 1e-3f || (std::fabs(v - bestV) <= 1e-3f && k < out.bestK)) { bestV = v; out.bestK = k; }
    }
    out.hold = out.bestK > 0;
    return out;
}

// ============================================================ never-ending trajectories
inline void holdSchedule(const Res& r, int n, std::vector<uint8_t>& out) {
    out.assign((size_t)std::max(n, 0), 0);
    for (const Press& p : r.pr)
        for (int i = 0; i < p.len; ++i) { int k = p.f + i; if (k >= 0 && k < n) out[(size_t)k] = 1; }
}
inline bool applyCubePlan(S& s, const Res& r, int frames, int Hw, std::vector<CCPoint>& pts) {
    std::vector<uint8_t> sched;
    holdSchedule(r, frames, sched);
    for (int f = 0; f < frames; ++f) {
        bool hold = sched[(size_t)f] != 0;
        if (s.dash) hold = dashDecide(s, Hw).hold;           // dashes keep their own hold / release logic
        if (!stepGen(s, hold)) return false;
        pts.push_back({s.x, s.y});
    }
    return true;
}
// A trajectory does not stop after one jump or at the landing: it is a chain of planning windows
// (each one a full search), so it keeps jumping / landing / orbing for as long as it can think.
inline bool chainCube(S s, bool firstPress, int Hw, int windows, bool coin, std::vector<CCPoint>& pts) {
    pts.push_back({s.x, s.y});
    for (int w = 0; w < windows; ++w) {
        int offset = 0;
        Res r;
        if (w == 0 && firstPress) {
            if (!stepGen(s, true)) return true;
            pts.push_back({s.x, s.y});
            offset = 1;
            r = survive(s, 2, Hw - 1, coin);
        } else r = survive(s, 2, Hw, coin);
        if (!applyCubePlan(s, r, Hw - offset, Hw, pts)) return true;
    }
    return false;
}

// ============================================================ flying modes
struct BeamOpts {
    std::vector<Guide> guides;
    bool wave = false;
    float toggle = 0.25f;
    bool coins = false;
    float clearMul = 1.f;
};

inline float stepCost(const S& s, bool wave, float mul = 1.f) {
    float c = 0.f;
    float m1 = s.half + 4.f;
    queryAll(s.t, s.x - m1, s.y - m1, s.x + m1, s.y + m1, [&](const Box& b) {
        if (b.pad) return false;
        if (b.hazard) { c += b.angled ? 3.5f : 2.f; return false; }
        bool support = (s.g == 1) ? (b.y2 <= s.y - s.half + 3.f) : (b.y1 >= s.y + s.half - 3.f);
        if (!support || wave) c += wave ? 1.2f : 0.6f;
        return false;
    });
    float m2 = s.half + 10.f;
    queryAll(s.t, s.x - m2, s.y - m2, s.x + m2, s.y + m2, [&](const Box& b) {
        if (b.hazard) c += b.angled ? 1.6f : 0.8f;
        return false;
    });
    if (s.touch) c += wave ? 1.5f : 0.1f;
    return c * mul;
}

inline float guideCost(const std::vector<Guide>& gs, const S& prev, const S& ns) {
    float c = 0.f;
    for (const Guide& g : gs) {
        float out = std::max(0.f, std::max(g.lo - ns.y, ns.y - g.hi));
        bool crossed = (prev.x <= g.x && ns.x > g.x) || (prev.x >= g.x && ns.x < g.x);
        if (crossed) c += g.w * out * 0.08f;
        else if (std::fabs(g.x - ns.x) < 150.f) c += g.w * out * 0.012f;
    }
    return c;
}

struct BeamResult {
    bool hold = false;
    bool dies = false;
    int depth = 0;
    std::vector<CCPoint> path;
    std::vector<uint8_t> acts;
};

inline BeamResult beamPlan(const S& start, bool curHold, int H, const BeamOpts& o) {
    struct Node { S s; float cost; int parent; bool act; };
    std::vector<std::vector<Node>> layers;
    layers.reserve((size_t)H + 1);
    layers.push_back(std::vector<Node>{Node{start, 0.f, -1, curHold}});
    int reached = 0;
    const size_t W = g_beamW;
    auto keyOf = [](const S& q) {
        int iy = std::clamp((int)std::floor(q.y / 3.f) + 2000, 0, 65535);
        int iv = std::clamp((int)std::lround(q.vy * 3.f) + 512, 0, 1023);
        return (uint64_t)iy | ((uint64_t)iv << 16) | ((uint64_t)(q.held ? 1 : 0) << 32) |
               ((uint64_t)(q.ground ? 1 : 0) << 33) | ((uint64_t)(q.g == 1 ? 1 : 0) << 34) |
               ((uint64_t)std::min(q.holdAge, 31) << 35) | ((uint64_t)(q.dash ? 1 : 0) << 41);
    };
    for (int d = 0; d < H; ++d) {
        std::vector<Node> next;
        next.reserve(W * 2);
        std::unordered_map<uint64_t, int> best;
        const std::vector<Node>& cur = layers[(size_t)d];
        for (int i = 0; i < (int)cur.size(); ++i) {
            for (int a = 0; a < 2; ++a) {
                S ns = cur[(size_t)i].s;
                bool act = (a == 1);
                bool toggled = (act != ns.held);
                if (!stepGen(ns, act)) continue;
                float c = cur[(size_t)i].cost + stepCost(ns, o.wave, o.clearMul) + (toggled ? o.toggle : 0.f);
                if (!o.guides.empty()) c += guideCost(o.guides, cur[(size_t)i].s, ns);
                c += penalty(ns.mode, ns.x, ns.y, act) * 0.6f;
                if (o.coins) c -= 6.f * (float)(pop32(ns.coinMask) - pop32(cur[(size_t)i].s.coinMask));
                uint64_t k = keyOf(ns);
                auto it = best.find(k);
                if (it == best.end()) { best[k] = (int)next.size(); next.push_back(Node{ns, c, i, act}); }
                else if (c < next[(size_t)it->second].cost) next[(size_t)it->second] = Node{ns, c, i, act};
            }
        }
        if (next.empty()) break;
        if (next.size() > W) {
            std::nth_element(next.begin(), next.begin() + (long)W, next.end(),
                [](const Node& a, const Node& b) {
                    if (a.cost != b.cost) return a.cost < b.cost;
                    if (a.act != b.act) return a.act < b.act;
                    return a.parent < b.parent;
                });
            next.resize(W);
        }
        layers.push_back(std::move(next));
        reached = d + 1;
    }
    BeamResult r;
    r.depth = reached;
    r.dies = reached < H;
    r.hold = curHold;
    if (reached == 0) return r;
    const std::vector<Node>& last = layers[(size_t)reached];
    int bi = 0;
    for (int i = 1; i < (int)last.size(); ++i) {
        const Node& a = last[(size_t)i]; const Node& b = last[(size_t)bi];
        if (a.cost < b.cost || (a.cost == b.cost && a.act < b.act)) bi = i;
    }
    std::vector<CCPoint> rev;
    std::vector<uint8_t> revActs;
    int idx = bi;
    for (int d = reached; d >= 1; --d) {
        const Node& n = layers[(size_t)d][(size_t)idx];
        rev.push_back({n.s.x, n.s.y});
        revActs.push_back(n.act ? 1 : 0);
        if (d == 1) r.hold = n.act;
        idx = n.parent;
    }
    r.acts.assign(revActs.rbegin(), revActs.rend());
    r.path.push_back({start.x, start.y});
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) r.path.push_back(*it);
    return r;
}

// ---- candidate trajectories for flying modes ------------------------------------------
struct Traj {
    const char* name = "";
    ccColor4F col{1.f, 1.f, 1.f, 1.f};
    std::vector<uint8_t> acts;
    std::vector<CCPoint> path;
    int frames = 0;
    bool dies = false;
    float clear = 40.f;
    int toggles = 0;
    float score = 0.f;
    bool firstHold = false;
    int pat = 0;                                         // spam pattern code (learning), 0 = none
};

inline void evalActs(const S& start, Traj& t, int H, bool wantClear) {
    S s = start;
    t.frames = H; t.dies = false; t.path.clear(); t.path.push_back({s.x, s.y});
    t.clear = 40.f; t.toggles = 0;
    bool prev = start.held;
    for (int f = 0; f < H; ++f) {
        bool a = t.acts.empty() ? false : ((size_t)f < t.acts.size() ? t.acts[(size_t)f] != 0 : t.acts.back() != 0);
        if (a != prev) ++t.toggles;
        prev = a;
        if (!stepGen(s, a)) { t.frames = f; t.dies = true; break; }
        t.path.push_back({s.x, s.y});
        if (wantClear && (f & 1) == 0) t.clear = std::min(t.clear, clearance(s));
    }
    t.firstHold = t.acts.empty() ? false : t.acts[0] != 0;
}

// Greedy goal seeking: choose the input whose constant-input rollout ends closer to `target`.
inline bool seekAct(const S& s, bool prev, float target, int look) {
    float y[2]; bool alive[2];
    for (int a = 0; a < 2; ++a) {
        S c = s; alive[a] = true;
        for (int i = 0; i < look; ++i) if (!stepGen(c, a == 1)) { alive[a] = false; break; }
        y[a] = c.y;
    }
    if (alive[0] != alive[1]) return alive[1];
    float d0 = std::fabs(y[0] - target), d1 = std::fabs(y[1] - target);
    if (std::fabs(d0 - d1) < 1.f) return prev;
    return d1 < d0;
}

template <class F>
inline Traj makeController(const char* name, ccColor4F col, const S& start, int H, F targetFn) {
    Traj t; t.name = name; t.col = col;
    S s = start;
    bool prev = start.held;
    int look = start.mode == M_WAVE ? 6 : 10;
    float target = start.y;
    for (int f = 0; f < H; ++f) {
        if (f % 6 == 0) target = targetFn(s);
        bool a = seekAct(s, prev, target, look);
        t.acts.push_back(a ? 1 : 0);
        prev = a;
        if (!stepGen(s, a)) break;
    }
    return t;
}

inline Traj makeProgram(const char* name, ccColor4F col, int H, int pAct, int p0, int h, int r, int phase) {
    Traj t; t.name = name; t.col = col;
    for (int f = 0; f < H; ++f) {
        bool a = (f < p0) ? (pAct == 1) : (r > 0 ? spamHold(f - p0, h, r, phase) : (pAct == 1));
        t.acts.push_back(a ? 1 : 0);
    }
    if (h > 0 && r > 0 && p0 == 0) t.pat = 1 + ((h << 8) | (r << 4) | phase);
    return t;
}

struct FlyPick { bool hold = false; const char* name = "beam"; int pat = 0; int frames = 0; bool dies = false; std::vector<uint8_t> acts; };

// Evaluates ~30 trajectories (let-go, hold, hold->release and release->hold pulses, ten spam
// cadences, seven goal-seeking controllers, two beams) and returns the best first input.
inline FlyPick flyingPlan(const S& s, bool curHold, int H, const BeamOpts& bo, const BeamResult& beam,
                          bool tight, const std::vector<Guide>& gaps, const std::vector<Guide>& portals,
                          std::vector<Traj>& out) {
    out.clear();
    const bool wave = s.mode == M_WAVE;
    // programs
    out.push_back(makeProgram(wave ? "let-go" : "release", {0.2f, 0.9f, 1.f, 1.f}, H, 0, H, 0, 0, 0));
    out.push_back(makeProgram("hold", {1.f, 0.55f, 0.1f, 1.f}, H, 1, H, 0, 0, 0));
    static const int ks[] = {3, 6, 10, 16};
    for (int k : ks) {
        out.push_back(makeProgram("hold>let-go", {1.f, 0.8f, 0.2f, 1.f}, H, 1, k, 0, 0, 0));
        out.back().acts.resize((size_t)H, 0);
        for (int f = k; f < H; ++f) out.back().acts[(size_t)f] = 0;
        out.push_back(makeProgram("let-go>hold", {0.4f, 1.f, 0.9f, 1.f}, H, 0, k, 0, 0, 0));
        out.back().acts.resize((size_t)H, 1);
        for (int f = k; f < H; ++f) out.back().acts[(size_t)f] = 1;
    }
    for (int pi = 0; pi < SPAM_PAT_N; ++pi) {
        int h = SPAM_PAT[pi][0], r = SPAM_PAT[pi][1];
        out.push_back(makeProgram("spam", {0.9f, 0.3f, 1.f, 1.f}, H, 0, 0, h, r, 0));
    }
    // controllers
    float gapY = s.y, portalY = s.y, coinY = s.y;
    bool haveGap = !gaps.empty(), havePortal = !portals.empty(), haveCoin = false;
    if (haveGap) gapY = (gaps[0].lo + gaps[0].hi) * 0.5f;
    if (havePortal) portalY = (portals[0].lo + portals[0].hi) * 0.5f;
    { float best = 1e30f; for (int i = 0; i < (int)g_planCoins.size(); ++i) {
          if (s.coinMask & (1u << i)) continue;
          float dx = (g_planCoins[(size_t)i].x - s.x) * (float)s.dir;
          if (dx >= -10.f && dx < best) { best = dx; coinY = g_planCoins[(size_t)i].y; haveCoin = true; } } }
    float y0 = s.y;
    out.push_back(makeController("level", {0.6f, 0.6f, 0.6f, 1.f}, s, H, [y0](const S&) { return y0; }));
    out.push_back(makeController("climb", {0.5f, 1.f, 0.5f, 1.f}, s, H, [y0](const S&) { return y0 + 90.f; }));
    out.push_back(makeController("dive", {1.f, 0.5f, 0.5f, 1.f}, s, H, [y0](const S&) { return y0 - 90.f; }));
    if (haveGap) out.push_back(makeController("gap", {1.f, 1.f, 0.3f, 1.f}, s, H, [gapY](const S&) { return gapY; }));
    if (havePortal) out.push_back(makeController("portal", {0.3f, 0.6f, 1.f, 1.f}, s, H, [portalY](const S&) { return portalY; }));
    if (haveCoin) out.push_back(makeController("coin", {1.f, 0.85f, 0.f, 1.f}, s, H, [coinY](const S&) { return coinY; }));
    out.push_back(makeController("corridor", {0.8f, 0.8f, 1.f, 1.f}, s, H, [](const S& q) {
        float lo, hi; boundsFor(q, lo, hi);
        std::vector<std::pair<float, float>> bands;
        float xc = q.x + 70.f * (float)q.dir;
        freeBandsAt(xc, lo, hi, 2.f * q.half + 6.f, bands, q.t + 12.f);
        float best = q.y, bd = 1e30f;
        for (auto& b : bands) { float c = (b.first + b.second) * 0.5f, d = std::fabs(c - q.y); if (d < bd) { bd = d; best = c; } }
        return best; }));
    // beams (best and a safer / spammier variant when the situation is tight)
    {
        Traj t; t.name = "beam"; t.col = {0.2f, 1.f, 0.35f, 1.f}; t.acts = beam.acts;
        if (t.acts.empty()) t.acts.push_back(curHold ? 1 : 0);
        out.push_back(std::move(t));
    }
    if (tight || beam.dies) {
        BeamOpts b2 = bo; b2.clearMul = 2.5f; b2.toggle = std::min(bo.toggle, 0.05f);
        BeamResult r2 = beamPlan(s, curHold, H, b2);
        Traj t; t.name = "beam-safe"; t.col = {0.1f, 0.8f, 0.6f, 1.f}; t.acts = r2.acts;
        if (t.acts.empty()) t.acts.push_back(curHold ? 1 : 0);
        out.push_back(std::move(t));
    }
    // evaluate: survival first, clearance only for the survivors
    int maxFrames = 0;
    for (Traj& t : out) { evalActs(s, t, H, false); maxFrames = std::max(maxFrames, t.frames); }
    int bi = -1;
    float bestScore = -1e30f;
    for (int i = 0; i < (int)out.size(); ++i) {
        Traj& t = out[(size_t)i];
        if (t.frames >= maxFrames - 2) evalActs(s, t, H, true);
        float pen = penalty(s.mode, s.x, s.y, t.firstHold) * 5.f;
        if (t.pat > 0) { int c = t.pat - 1; pen += patPenalty(s.mode, s.x, (c >> 8) & 15, (c >> 4) & 15, c & 15) * 10.f; }
        t.score = (float)t.frames * 1000.f + t.clear * 10.f - (float)t.toggles * (wave ? 0.15f : 0.4f) - pen
                  + (std::string(t.name).rfind("beam", 0) == 0 ? 4.f : 0.f) + (t.firstHold == curHold ? 2.f : 0.f);
        if (t.score > bestScore) { bestScore = t.score; bi = i; }
    }
    FlyPick pick;
    if (bi >= 0) {
        const Traj& t = out[(size_t)bi];
        pick.hold = t.firstHold; pick.name = t.name; pick.pat = t.pat; pick.frames = t.frames; pick.dies = t.dies;
        pick.acts = t.acts;
    }
    return pick;
}

// Never-ending flying path: chains beam windows, re-reading walls / portals every window.
inline bool chainBeam(S s, bool curHold, int Hw, int windows, const BeamOpts& base, std::vector<CCPoint>& pts) {
    pts.push_back({s.x, s.y});
    bool hold = curHold;
    for (int w = 0; w < windows; ++w) {
        BeamOpts bo = base;
        bo.guides.clear();
        wallGuides(s, 420.f, bo.guides);
        portalGuides(s, 360.f, bo.guides);
        BeamResult r = beamPlan(s, hold, Hw, bo);
        if (r.acts.empty()) return true;
        for (uint8_t a : r.acts) {
            hold = a != 0;
            if (!stepGen(s, hold)) return true;
            pts.push_back({s.x, s.y});
        }
        if (r.dies) return true;
    }
    return false;
}
}
