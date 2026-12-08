#pragma once
// Lookahead analysis for flying modes: walls and gaps, spike towers, portals,
// tight alternating-spike tunnels and wave spam patterns.
#include "Sim.hpp"

namespace tb {
struct Guide { float x; float lo, hi; float w; };      // be inside [lo, hi] when passing x
struct Tunnel { bool tight = false; float x0 = 0.f, x1 = 0.f; float minH = 1e9f; int spans = 0; };

// Free vertical intervals at column xc that are at least minH tall.
inline void freeBandsAt(float xc, float lo, float hi, float minH, std::vector<std::pair<float, float>>& out, float t) {
    std::vector<std::pair<float, float>> blocked;
    queryAll(t, xc - 8.f, lo - 2000.f, xc + 8.f, hi + 2000.f, [&](const Box& b) {
        if (b.pad) return false;
        blocked.push_back({b.y1 - (b.hazard ? 3.f : 0.f), b.y2 + (b.hazard ? 3.f : 0.f)});
        return false;
    });
    std::sort(blocked.begin(), blocked.end());
    float cur = lo;
    for (auto& iv : blocked) {
        if (iv.second <= cur) continue;
        if (iv.first - cur >= minH) out.push_back({cur, iv.first});
        cur = std::max(cur, iv.second);
        if (cur >= hi) break;
    }
    if (hi - cur >= minH) out.push_back({cur, hi});
}

inline void boundsFor(const S& s, float& lo, float& hi) {
    lo = g_floorY;
    hi = g_ceilY > cfg::NO_BOUND * 0.5f ? s.y + 420.f : g_ceilY;
}

// First wall / tower / pillar the player band would hit, with the nearest open gap.
inline void wallGuides(const S& s, float range, std::vector<Guide>& out) {
    float lo, hi;
    boundsFor(s, lo, hi);
    float need = 2.f * s.half + 6.f;
    for (float d = 30.f; d <= range; d += 30.f) {
        float xc = s.x + d * (float)s.dir;
        bool hit = queryAll(s.t + d / std::max(s.speed, 1.f), xc - 8.f, s.y - s.half - 2.f, xc + 8.f, s.y + s.half + 2.f,
            [](const Box& b) { return !b.pad; });
        if (!hit) continue;
        std::vector<std::pair<float, float>> bands;
        freeBandsAt(xc, lo, hi, need, bands, s.t + d / std::max(s.speed, 1.f));
        if (bands.empty()) return;                        // fully closed: nothing to steer to
        float bestD = 1e30f; std::pair<float, float> best = bands[0];
        for (auto& b : bands) {
            float c = (b.first + b.second) * 0.5f, dd = std::fabs(c - s.y);
            if (dd < bestD) { bestD = dd; best = b; }
        }
        out.push_back({xc, best.first + s.half + 3.f, best.second - s.half - 3.f, 2.0f});
        return;                                           // only the nearest wall
    }
}

// Upcoming portals: line the player up with the portal hitbox before reaching it.
inline void portalGuides(const S& s, float range, std::vector<Guide>& out) {
    for (const Portal& p : g_portals) {
        float dx = (p.x - s.x) * (float)s.dir;
        if (dx < 0.f || dx > range) continue;
        if (p.id == 10 || p.id == 11 || p.id == 99 || p.id == 101 || (p.id >= 200 && p.id <= 203) || p.id == 1334) {
            if (!(p.id == 10 || p.id == 11)) continue;    // only gravity portals need alignment
        }
        out.push_back({p.x, p.y - 32.f, p.y + 32.f, 1.5f});
    }
}

// Tight tunnel of alternating floor / ceiling hazards ahead.
inline Tunnel tunnelAhead(const S& s, float range) {
    Tunnel t;
    float lo, hi;
    boundsFor(s, lo, hi);
    int tightCols = 0;
    std::vector<float> cx;
    for (const Span& sp : g_spans) {
        float dx = ((sp.x1 + sp.x2) * 0.5f - s.x) * (float)s.dir;
        if (dx >= 0.f && dx <= range) cx.push_back(dx);
    }
    std::sort(cx.begin(), cx.end());
    int spans = 0;
    float lastDx = -1e9f;
    for (float dx : cx) { if (dx - lastDx > 4.f) { ++spans; lastDx = dx; } }
    t.spans = spans;
    // alternating floor / ceiling hazards: spans on opposite sides of the player, in x order
    struct SP { float dx, cy, y1, y2; };
    std::vector<SP> list;
    for (const Span& sp : g_spans) {
        float dx = ((sp.x1 + sp.x2) * 0.5f - s.x) * (float)s.dir;
        if (dx >= 0.f && dx <= range) list.push_back({dx, (sp.y1 + sp.y2) * 0.5f, sp.y1, sp.y2});
    }
    std::sort(list.begin(), list.end(), [](const SP& a, const SP& b) { return a.dx < b.dx; });
    int transitions = 0;
    int lastType = -1;
    float floorTop = -1e9f, ceilBot = 1e9f;
    for (const SP& q : list) {
        int type = q.cy < s.y ? 0 : 1;
        if (lastType >= 0 && type != lastType) ++transitions;
        lastType = type;
        if (type == 0) floorTop = std::max(floorTop, q.y2); else ceilBot = std::min(ceilBot, q.y1);
        if (t.x0 == 0.f) t.x0 = s.x + q.dx * (float)s.dir;
        t.x1 = s.x + q.dx * (float)s.dir;
    }
    bool narrow = (ceilBot < 1e8f && floorTop > -1e8f) ? (ceilBot - floorTop) < 240.f : tightCols >= 3;
    t.tight = spans >= 3 && ((transitions >= 2 && narrow) || tightCols >= 3);
    if (ceilBot < 1e8f && floorTop > -1e8f) t.minH = std::min(t.minH, ceilBot - floorTop);
    return t;
}

// Smallest margin at which an obstacle touches the (inflated) player box.
inline float clearance(const S& s) {
    static const float m[] = {3.f, 6.f, 10.f, 16.f, 26.f};
    for (float k : m) {
        bool hit = queryAll(s.t, s.x - s.half - k, s.y - s.half - k, s.x + s.half + k, s.y + s.half + k,
            [](const Box& b) { return !b.pad; });
        if (hit) return k;
    }
    return 40.f;
}

inline const int SPAM_PAT[][2] = {{1, 1}, {1, 2}, {2, 1}, {2, 2}, {1, 3}, {3, 1}, {2, 3}, {3, 2}, {1, 4}, {4, 1}};
inline constexpr int SPAM_PAT_N = 10;
inline bool spamHold(int k, int h, int r, int phase) { return ((k + phase) % (h + r)) < h; }
}
