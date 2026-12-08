#pragma once
// Decision making. Cube: deterministic jump-timing search with orb forks, coin routing,
// ledge / overhead rules and long-range tie-breaks. Dash orbs: hold-vs-release evaluation.
// Flying modes: beam search + multi-trajectory fan + wave spam patterns.
#include "Guidance.hpp"
#include "Learning.hpp"

namespace tb {
// ============================================================ cube / orb planner
struct Res { int frames = 0; int coins = 0; int orbs = 0; float pen = 0.f; };
inline int pop32(uint32_t v) { int c = 0; while (v) { v &= v - 1; ++c; } return c; }
inline float value(const Res& r, int H) {
    float v = r.frames >= H ? 100000.f + (float)r.coins * cfg::COIN_REWARD + (float)r.orbs * cfg::ORB_ARC_BONUS
                            : (float)r.frames * 100.f;
    return v - r.pen * cfg::PEN_WEIGHT;
}
inline bool orbCand(const S& s) {
    if (s.mode == M_WAVE) return false;
    int oi = orbOverlapIdx(s);
    return oi >= 0 && oi != s.orbUsed;
}
inline bool coinsLeft(const S& s) { return (int)g_planCoins.size() > pop32(s.coinMask); }

// Orb-to-platform / orb-to-orb validation: after pressing an orb the path must reach a
// safe walkable landing, or chain into another orb that does.
inline bool validateOrbBranch(S s, int depth) {
    if (s.dash) {                                         // dash: any release time that lands safely validates it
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
    return true;                                          // still flying and alive: nothing lethal found
}

inline Res survive(S s, int left, int H, bool coinSearch);

// A dash in progress: the rollout may keep holding for k more frames before releasing, so a
// dash orb is judged by its best release time instead of a one-frame tap.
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
        else if (used >= H) { r.frames = H; r.coins = pop32(c.coinMask); r.orbs = c.orbArc; }
        else if (!stepGen(c, false)) r.frames = used;                 // release frame kills
        else {
            Res sub = survive(c, left, H - used - 1, coinSearch);
            r.frames = used + 1 + sub.frames; r.coins = sub.coins; r.orbs = sub.orbs; r.pen = sub.pen;
        }
        if (!any || value(r, H) > value(best, H)) { best = r; any = true; }
        if (!alive) break;                                            // holding longer only dies
    }
    return best;
}

// Frames survived with no input; if that dies (or coins remain) search jump / orb presses
// from every ground or orb frame before it (stride 1, so results are deterministic and the
// EARLIEST surviving press wins ties).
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
    base.frames = d; base.coins = pop32(last.coinMask); base.orbs = last.orbArc;
    if (left <= 0) return base;
    if (d >= H && !(coinSearch && coinsLeft(last))) return base;

    Res best = base;
    int searchTo = (d >= H) ? H : d;
    for (int f = 0; f < searchTo; ++f) {
        const S& st = states[(size_t)f];
        bool orbPress = !st.ground && orbCand(st);
        if (!st.ground && !orbPress) continue;
        S j = st;
        if (!stepGen(j, true)) continue;
        if (orbPress && !validateOrbBranch(j, 2)) continue;
        Res sub = survive(j, left - 1, H - f - 1, coinSearch);
        Res cand;
        cand.frames = f + 1 + sub.frames; cand.coins = sub.coins; cand.orbs = sub.orbs;
        cand.pen = sub.pen + penalty(st.mode, st.x, st.y, true);
        if (value(cand, H) > value(best, H)) best = cand;
        if (!coinSearch && cand.frames >= H) return cand;
    }
    return best;
}

inline Res branchRes(S s, bool press, int H, bool coinSearch) {
    S before = s;
    Res r;
    if (!stepGen(s, press)) return r;
    Res sub = survive(s, coinSearch ? 2 : 1, H - 1, coinSearch);
    r.frames = 1 + sub.frames; r.coins = sub.coins; r.orbs = sub.orbs;
    r.pen = sub.pen + (press ? penalty(before.mode, before.x, before.y, true) : 0.f);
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
    bool press = false;
    Res a, b;
    bool gated = false, longUsed = false;
    bool nearLedgeF = false, approaching = false, overhead = false, topEdge = false;
    const char* why = "";
};

inline CubeDecision cubeDecide(const S& s, int H, bool coinSearch, int longH) {
    CubeDecision d;
    bool orbPress = !s.ground && orbCand(s);
    if (!s.ground && !orbPress) { d.why = "airborne"; return d; }

    d.overhead = closeObjectAbove(s, g_tun.closeOverhead);
    float launch = 0.f;
    int sk = s.ground ? supportKind(s, launch) : 0;
    d.nearLedgeF = s.ground && nearLedge(s);
    d.topEdge = s.g == 1 && s.ground && (sk == 2 || d.nearLedgeF);     // jump only from the top of a block / slope
    d.approaching = approachingObstacle(s, 150.f);

    d.a = branchRes(s, true, H, coinSearch);
    d.b = branchRes(s, false, H, coinSearch);

    bool allow = orbPress || (!d.overhead && (d.topEdge || d.approaching));
    bool emergency = !allow && !d.overhead && d.b.frames < 14 && d.a.frames > d.b.frames;
    if (!allow && !emergency) { d.gated = true; d.why = d.overhead ? "overhead" : "gated"; return d; }

    float va = value(d.a, H), vb = value(d.b, H);
    if (orbPress) {                                       // orb must lead somewhere safe
        S j = s;
        if (!stepGen(j, true) || !validateOrbBranch(j, 2)) va = -1e9f;
    }
    if (d.a.frames >= H && d.b.frames >= H && (d.topEdge || d.approaching) && longH > H) {
        Res a2 = branchRes(s, true, longH, coinSearch), b2 = branchRes(s, false, longH, coinSearch);
        va = value(a2, longH); vb = value(b2, longH);
        d.longUsed = true;
        if (orbPress) { S j = s; if (!stepGen(j, true) || !validateOrbBranch(j, 2)) va = -1e9f; }
    }
    d.press = va > vb;
    d.why = d.press ? "press" : "wait";
    return d;
}

// ============================================================ dash orbs
struct DashDecision { bool hold = true; int bestK = 0; };
// Keep holding for k more frames vs release now; pick the release time with the best outcome.
inline DashDecision dashDecide(const S& s, int H) {
    static const int ks[] = {0, 2, 4, 6, 8, 12, 16, 24, 32};
    DashDecision out;
    float bestV = -1e30f;
    for (int k : ks) {
        if (s.dashT + k > cfg::DASH_MAX) break;
        S c = s;
        bool ok = true;
        for (int i = 0; i < k; ++i) if (!stepGen(c, true)) { ok = false; break; }
        if (!ok) break;                                   // holding longer dies
        Res res;
        S r = c;
        if (!stepGen(r, false)) res.frames = k;
        else {
            Res sub = survive(r, 1, H - k - 1, false);
            res.frames = k + 1 + sub.frames; res.coins = sub.coins; res.orbs = sub.orbs;
        }
        float v = value(res, H);
        if (v > bestV + 1e-3f) { bestV = v; out.bestK = k; }   // ties keep the earlier release
    }
    out.hold = out.bestK > 0;
    return out;
}

// ============================================================ flying modes
struct BeamOpts {
    std::vector<Guide> guides;
    bool wave = false;
    float toggle = 0.25f;
    bool coins = false;
};

inline float stepCost(const S& s, bool wave) {
    float c = 0.f;
    float m1 = s.half + 4.f;
    queryAll(s.t, s.x - m1, s.y - m1, s.x + m1, s.y + m1, [&](const Box& b) {
        if (b.pad) return false;
        if (b.hazard) { c += b.angled ? 3.5f : 2.f; return false; }
        bool support = (s.g == 1) ? (b.y2 <= s.y - s.half + 3.f) : (b.y1 >= s.y + s.half - 3.f);
        if (!support || wave) c += wave ? 1.2f : 0.6f;       // wave: don't hug walls or ride solids
        return false;
    });
    float m2 = s.half + 10.f;
    queryAll(s.t, s.x - m2, s.y - m2, s.x + m2, s.y + m2, [&](const Box& b) {
        if (b.hazard) c += b.angled ? 1.6f : 0.8f;
        return false;
    });
    if (s.touch) c += wave ? 1.5f : 0.1f;
    return c;
}

inline float guideCost(const std::vector<Guide>& gs, const S& prev, const S& ns) {
    float c = 0.f;
    for (const Guide& g : gs) {
        float out = std::max(0.f, std::max(g.lo - ns.y, ns.y - g.hi));
        bool crossed = (prev.x <= g.x && ns.x > g.x) || (prev.x >= g.x && ns.x < g.x);
        if (crossed) c += g.w * out * 0.08f;
        else if (std::fabs(g.x - ns.x) < 150.f) c += g.w * out * 0.012f;   // gentle pull while approaching
    }
    return c;
}

struct BeamResult {
    bool hold = false;
    bool dies = false;
    int depth = 0;
    std::vector<CCPoint> path;
};

inline BeamResult beamPlan(const S& start, bool curHold, int H, const BeamOpts& o) {
    struct Node { S s; float cost; int parent; bool act; };
    std::vector<std::vector<Node>> layers;
    layers.reserve((size_t)H + 1);
    layers.push_back(std::vector<Node>{Node{start, 0.f, -1, curHold}});
    int reached = 0;
    auto keyOf = [](const S& q) {
        int iy = std::clamp((int)std::floor(q.y / 3.f) + 2000, 0, 65535);
        int iv = std::clamp((int)std::lround(q.vy * 3.f) + 512, 0, 1023);
        return (uint64_t)iy | ((uint64_t)iv << 16) | ((uint64_t)(q.held ? 1 : 0) << 32) |
               ((uint64_t)(q.ground ? 1 : 0) << 33) | ((uint64_t)(q.g == 1 ? 1 : 0) << 34) |
               ((uint64_t)std::min(q.holdAge, 31) << 35) | ((uint64_t)(q.dash ? 1 : 0) << 41);
    };
    for (int d = 0; d < H; ++d) {
        std::vector<Node> next;
        next.reserve(cfg::BEAM_W * 2);
        std::unordered_map<uint64_t, int> best;
        const std::vector<Node>& cur = layers[(size_t)d];
        for (int i = 0; i < (int)cur.size(); ++i) {
            for (int a = 0; a < 2; ++a) {
                S ns = cur[(size_t)i].s;
                bool act = (a == 1);
                bool toggled = (act != ns.held);
                if (!stepGen(ns, act)) continue;
                float c = cur[(size_t)i].cost + stepCost(ns, o.wave) + (toggled ? o.toggle : 0.f);
                if (!o.guides.empty()) c += guideCost(o.guides, cur[(size_t)i].s, ns);
                c += penalty(ns.mode, ns.x, ns.y, act) * 0.15f;
                if (o.coins) c -= 6.f * (float)(pop32(ns.coinMask) - pop32(cur[(size_t)i].s.coinMask));
                uint64_t k = keyOf(ns);
                auto it = best.find(k);
                if (it == best.end()) { best[k] = (int)next.size(); next.push_back(Node{ns, c, i, act}); }
                else if (c < next[(size_t)it->second].cost) next[(size_t)it->second] = Node{ns, c, i, act};
            }
        }
        if (next.empty()) break;
        if (next.size() > cfg::BEAM_W) {
            std::nth_element(next.begin(), next.begin() + (long)cfg::BEAM_W, next.end(),
                [](const Node& a, const Node& b) {
                    if (a.cost != b.cost) return a.cost < b.cost;
                    if (a.act != b.act) return a.act < b.act;
                    return a.parent < b.parent;
                });
            next.resize(cfg::BEAM_W);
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
    int idx = bi;
    for (int d = reached; d >= 1; --d) {
        const Node& n = layers[(size_t)d][(size_t)idx];
        rev.push_back({n.s.x, n.s.y});
        if (d == 1) r.hold = n.act;
        idx = n.parent;
    }
    r.path.push_back({start.x, start.y});
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) r.path.push_back(*it);
    return r;
}

// ---- multi-trajectory fan: hold/release durations x spam cadences x phases ------------
struct FanResult {
    bool ok = false;
    bool hold = false;
    int frames = 0;
    float clear = 0.f;
    int h = 0, r = 0, phase = 0;
    int patCode = 0;                                      // 1 + (h<<8 | r<<4 | phase), 0 = no spam pattern
    std::vector<CCPoint> path;
};

inline int rolloutProgram(S s, int pAct, int p0, int h, int r, int phase, int H, bool wantClear,
                          float& minClear, std::vector<CCPoint>* path, int* toggles) {
    minClear = 40.f;
    bool prev = s.held;
    if (toggles) *toggles = 0;
    for (int f = 0; f < H; ++f) {
        bool act = (f < p0) ? (pAct == 1) : spamHold(f - p0, h, r, phase);
        if (toggles && act != prev) ++*toggles;
        prev = act;
        if (!stepGen(s, act)) return f;
        if (wantClear && (f & 1) == 0) minClear = std::min(minClear, clearance(s));
        if (path) path->push_back({s.x, s.y});
    }
    return H;
}

inline FanResult fanPlan(const S& start, bool curHold, int H) {
    struct Cand { int pAct, p0, h, r, phase, frames; };
    static const int prefix[][2] = {{0, 0}, {1, 3}, {0, 3}, {1, 8}, {0, 8}};
    std::vector<Cand> all;
    int maxFrames = 0;
    for (auto& pf : prefix) {
        for (int pi = 0; pi < SPAM_PAT_N; ++pi) {
            int h = SPAM_PAT[pi][0], r = SPAM_PAT[pi][1], T = h + r;
            int phases[3] = {0, T / 2, T - 1};
            for (int pj = 0; pj < 3; ++pj) {
                if (pj > 0 && phases[pj] == phases[pj - 1]) continue;
                float mc; int tg;
                int fr = rolloutProgram(start, pf[0], pf[1], h, r, phases[pj], H, false, mc, nullptr, &tg);
                all.push_back({pf[0], pf[1], h, r, phases[pj], fr});
                maxFrames = std::max(maxFrames, fr);
            }
        }
    }
    FanResult best;
    float bestScore = -1e30f;
    for (const Cand& c : all) {
        if (c.frames < maxFrames - 2) continue;
        float mc; int tg; std::vector<CCPoint> path;
        int fr = rolloutProgram(start, c.pAct, c.p0, c.h, c.r, c.phase, H, true, mc, &path, &tg);
        bool firstAct = (c.p0 > 0) ? (c.pAct == 1) : spamHold(0, c.h, c.r, c.phase);
        float pen = patPenalty(start.mode, start.x, c.h, c.r, c.phase);
        float score = (float)fr * 1000.f + mc * 10.f - (float)tg * 0.5f - pen * 10.f + (firstAct == curHold ? 5.f : 0.f);
        if (score > bestScore) {
            bestScore = score;
            best.ok = true; best.hold = firstAct; best.frames = fr; best.clear = mc;
            best.h = c.h; best.r = c.r; best.phase = c.phase;
            best.patCode = (c.p0 == 0) ? 1 + ((c.h << 8) | (c.r << 4) | c.phase) : 0;
            best.path = std::move(path);
        }
    }
    return best;
}
}
