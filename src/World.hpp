#pragma once
// Level snapshot: boxes, merged hazard spans, orbs, coins, portals, direction triggers,
// moving / animated objects. Dense column grid for O(1) spatial lookups.
#include <Geode/Geode.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include "Config.hpp"

namespace tb {
using namespace geode::prelude;

struct Box {
    float x1, y1, x2, y2;
    bool hazard = false;
    int id = 0;
    int slope = 0;       // 0 none, else the EMPTY corner (1 TL, 2 TR, 3 BR, 4 BL)
    float tan = 0.f;
    bool pad = false;
    int padKind = -1;    // 0 yellow 1 pink 2 red 3 blue
    int padDir = 1;      // +1 pushes up, -1 pushes down
    bool angled = false; // rotated hazard (not a multiple of 90 degrees)
    bool dead = false;   // replaced by a dynamic copy
};
enum OrbKind { OK_YELLOW = 0, OK_PINK, OK_RED, OK_BLUE, OK_GREEN, OK_BLACK, OK_DASH, OK_DASHPINK };
struct Orb { float x, y; int kind; float ang; GameObject* obj; };
struct Coin { float x, y; GameObject* obj; };
struct Portal { float x, y; int id; };
struct Span { float x1, y1, x2, y2; int count; };
struct Tracked { GameObject* obj; int box; };
struct DynBox { GameObject* obj; Box box; float vx, vy; float cx, cy; int idx; };

inline std::vector<Box> g_boxes;
inline std::vector<std::vector<int>> g_cols;
inline int g_colMin = 0;
inline std::vector<Orb> g_orbs;
inline std::vector<Coin> g_coins;
inline std::vector<Coin> g_planCoins;           // uncollected coins ahead (<= PLAN_COINS_MAX)
inline std::vector<Portal> g_portals;
inline std::vector<float> g_dirX;               // direction-change trigger positions
inline std::vector<Span> g_spans;               // merged connected hazards
inline std::vector<int> g_spanOf;               // box index -> span index (-1)
inline std::vector<Tracked> g_tracked;
inline std::vector<DynBox> g_dyn;
inline size_t g_scanCursor = 0;
inline float g_levelEnd = 1.f;

inline int orbKindFor(int id) {
    switch (id) {
        case 36: return OK_YELLOW;   case 141: return OK_PINK;  case 1333: return OK_RED;
        case 84: return OK_BLUE;     case 1022: return OK_GREEN; case 1330: return OK_BLACK;
        case 1704: return OK_DASH;   case 1751: return OK_DASHPINK;
        default: return -1;
    }
}
inline int padKindFor(int id) {
    switch (id) { case 35: return 0; case 140: return 1; case 1332: return 2; case 67: return 3; default: return -1; }
}
inline bool isPortalId(int id) {
    switch (id) {
        case 10: case 11: case 12: case 13: case 45: case 46: case 47: case 99: case 101: case 111:
        case 200: case 201: case 202: case 203: case 286: case 287: case 660: case 745: case 747:
        case 1331: case 1334: case 1933: return true;
        default: return false;
    }
}
inline bool isDirTriggerId(int id) { return id == 1917; }
inline bool isAnimatedHazardId(int id) { return id == 918 || id == 919 || id == 920; }

inline void clearWorld() {
    g_boxes.clear(); g_cols.clear(); g_orbs.clear(); g_coins.clear(); g_planCoins.clear();
    g_portals.clear(); g_dirX.clear(); g_spans.clear(); g_spanOf.clear(); g_tracked.clear();
    g_dyn.clear(); g_colMin = 0; g_scanCursor = 0; g_levelEnd = 1.f;
}

template <class F>
bool query(float x1, float y1, float x2, float y2, F f) {
    int n = (int)g_cols.size();
    if (n == 0) return false;
    int c1 = (int)std::floor(x1 / cfg::COL) - g_colMin, c2 = (int)std::floor(x2 / cfg::COL) - g_colMin;
    if (c2 < 0 || c1 >= n) return false;
    c1 = std::max(c1, 0); c2 = std::min(c2, n - 1);
    for (int c = c1; c <= c2; ++c) {
        for (int i : g_cols[c]) {
            const Box& b = g_boxes[i];
            if (b.dead) continue;
            if (b.x2 <= x1 || b.x1 >= x2 || b.y2 <= y1 || b.y1 >= y2) continue;
            if (f(b)) return true;
        }
    }
    return false;
}

// Static grid plus dynamic boxes predicted `t` frames into the future.
template <class F>
bool queryAll(float t, float x1, float y1, float x2, float y2, F f) {
    if (query(x1, y1, x2, y2, f)) return true;
    for (const DynBox& d : g_dyn) {
        Box b = d.box;
        float ox = d.vx * t, oy = d.vy * t;
        b.x1 += ox; b.x2 += ox; b.y1 += oy; b.y2 += oy;
        if (b.x2 <= x1 || b.x1 >= x2 || b.y2 <= y1 || b.y1 >= y2) continue;
        if (f(b)) return true;
    }
    return false;
}

inline int dirCrossings(float x0, float x1) {
    if (g_dirX.empty()) return 0;
    float lo = std::min(x0, x1), hi = std::max(x0, x1);
    auto it = std::upper_bound(g_dirX.begin(), g_dirX.end(), lo);
    int n = 0;
    for (; it != g_dirX.end() && *it <= hi; ++it) ++n;
    return n;
}

inline int slopeCodeFor(GameObject* obj) {
    float rot = std::fmod(std::fmod(obj->getRotation(), 360.f) + 360.f, 360.f);
    float q = rot / 90.f;
    int k = (int)std::lround(q);
    if (std::fabs(q - (float)k) > 0.05f) return 0;
    k %= 4;
    int c = 1;
    if (obj->m_isFlipX) c = (c == 1) ? 2 : (c == 2) ? 1 : (c == 3) ? 4 : 3;
    if (obj->m_isFlipY) c = (c == 1) ? 4 : (c == 4) ? 1 : (c == 2) ? 3 : 2;
    return (c - 1 + k) % 4 + 1;
}

inline void makeDynamic(int boxIdx, GameObject* obj) {
    for (auto& d : g_dyn) if (d.idx == boxIdx) return;
    g_boxes[boxIdx].dead = true;
    Box b = g_boxes[boxIdx];
    b.dead = false;
    CCRect r = obj->getObjectRect();
    g_dyn.push_back({obj, b, 0.f, 0.f, r.getMidX(), r.getMidY(), boxIdx});
}

// Union connected / adjacent hazards into unified spans.
inline void buildSpans() {
    int n = (int)g_boxes.size();
    g_spanOf.assign(n, -1);
    std::vector<int> par(n);
    for (int i = 0; i < n; ++i) par[i] = i;
    auto find = [&](int a) { while (par[a] != a) { par[a] = par[par[a]]; a = par[a]; } return a; };
    for (int i = 0; i < n; ++i) {
        const Box& b = g_boxes[i];
        if (!b.hazard) continue;
        query(b.x1 - 2.f, b.y1 - 2.f, b.x2 + 2.f, b.y2 + 2.f, [&](const Box& o) {
            if (o.hazard && o.id != b.id) { int a = find(i), c = find(o.id); if (a != c) par[a] = c; }
            return false;
        });
    }
    std::vector<int> map(n, -1);
    for (int i = 0; i < n; ++i) {
        if (!g_boxes[i].hazard) continue;
        int r = find(i);
        if (map[r] < 0) {
            map[r] = (int)g_spans.size();
            g_spans.push_back({g_boxes[i].x1, g_boxes[i].y1, g_boxes[i].x2, g_boxes[i].y2, 0});
        }
        Span& s = g_spans[map[r]];
        s.x1 = std::min(s.x1, g_boxes[i].x1); s.y1 = std::min(s.y1, g_boxes[i].y1);
        s.x2 = std::max(s.x2, g_boxes[i].x2); s.y2 = std::max(s.y2, g_boxes[i].y2);
        ++s.count;
        g_spanOf[i] = map[r];
    }
}

inline void buildWorld(PlayLayer* pl) {
    clearWorld();
    if (!pl || !pl->m_objects) return;
    struct Tmp { Box b; GameObject* obj; };
    std::vector<Tmp> tmp;
    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!obj) continue;
        int id = obj->m_objectID;
        CCPoint pos = obj->getPosition();
        int ok = orbKindFor(id);
        if (ok >= 0) {
            g_orbs.push_back({pos.x, pos.y, ok, -obj->getRotation() * 3.14159265f / 180.f, obj});
            continue;
        }
        if (id == 142 || id == 1329) { g_coins.push_back({pos.x, pos.y, obj}); continue; }
        if (isPortalId(id)) g_portals.push_back({pos.x, pos.y, id});
        if (isDirTriggerId(id)) g_dirX.push_back(pos.x);

        int pk = padKindFor(id);
        bool haz = obj->m_objectType == GameObjectType::Hazard;
        bool isSlope = obj->m_objectType == GameObjectType::Slope;
        bool sol = obj->m_objectType == GameObjectType::Solid || isSlope;
        if (pk < 0 && !haz && !sol) continue;

        CCRect r = obj->getObjectRect();
        Box b{};
        float rot = std::fmod(std::fabs(obj->getRotation()), 90.f);
        b.angled = haz && rot > 8.f && rot < 82.f;
        float pad = haz ? (b.angled ? 4.f : 2.f) : 0.f;       // safety margin around hazards
        b.x1 = r.getMinX() - pad; b.y1 = r.getMinY() - pad;
        b.x2 = r.getMaxX() + pad; b.y2 = r.getMaxY() + pad;
        b.hazard = haz && pk < 0;
        b.pad = pk >= 0;
        b.padKind = pk;
        if (pk >= 0) {
            float pr = std::fmod(std::fmod(obj->getRotation(), 360.f) + 360.f, 360.f);
            b.padDir = std::fabs(pr - 180.f) < 45.f ? -1 : 1;
        }
        if (isSlope) {
            b.slope = slopeCodeFor(obj);
            if ((b.slope == 1 || b.slope == 2) && (b.x2 - b.x1) > 1.f) b.tan = (b.y2 - b.y1) / (b.x2 - b.x1);
            else if (b.slope == 1 || b.slope == 2) b.slope = 0;
        }
        tmp.push_back({b, obj});
    }
    if (!tmp.empty()) {
        float lo = 1e30f, hi = -1e30f;
        for (auto& t : tmp) { lo = std::min(lo, t.b.x1); hi = std::max(hi, t.b.x2); }
        g_colMin = (int)std::floor(lo / cfg::COL);
        int maxC = (int)std::floor(hi / cfg::COL);
        int n = std::clamp(maxC - g_colMin + 1, 1, 400000);
        g_cols.assign(n, {});
        for (auto& t : tmp) {
            int idx = (int)g_boxes.size();
            t.b.id = idx;
            g_boxes.push_back(t.b);
            g_tracked.push_back({t.obj, idx});
            int c1 = (int)std::floor(t.b.x1 / cfg::COL) - g_colMin;
            int c2 = std::min(c1 + 400, (int)std::floor(t.b.x2 / cfg::COL) - g_colMin);
            for (int c = std::max(c1, 0); c <= c2 && c < n; ++c) g_cols[c].push_back(idx);
        }
    }
    for (auto& b : g_boxes) g_levelEnd = std::max(g_levelEnd, b.x2);
    for (auto& o : g_orbs) g_levelEnd = std::max(g_levelEnd, o.x);
    auto byX = [](const auto& a, const auto& b) { return a.x < b.x; };
    std::sort(g_orbs.begin(), g_orbs.end(), byX);
    std::sort(g_coins.begin(), g_coins.end(), byX);
    std::sort(g_portals.begin(), g_portals.end(), byX);
    std::sort(g_dirX.begin(), g_dirX.end());
    buildSpans();
    for (auto& t : g_tracked)
        if (isAnimatedHazardId(t.obj->m_objectID)) makeDynamic(t.box, t.obj);   // known animated hazards
}

// Detect objects that moved or changed hitbox (move triggers, animations) and keep a
// per-frame position / velocity so the simulation can predict them at t + dt.
inline void refreshDynamics(float frames) {
    if (frames < 0.2f) frames = 0.2f;
    size_t n = g_tracked.size();
    if (n) {
        size_t slice = n <= 3000 ? n : n / 4 + 1;
        for (size_t k = 0; k < slice; ++k) {
            size_t i = (g_scanCursor + k) % n;
            const Tracked& t = g_tracked[i];
            const Box& b = g_boxes[t.box];
            if (b.dead) continue;
            CCRect r = t.obj->getObjectRect();
            float pad = b.hazard ? (b.angled ? 4.f : 2.f) : 0.f;
            if (std::fabs((r.getMinX() - pad) - b.x1) > 0.75f || std::fabs((r.getMinY() - pad) - b.y1) > 0.75f ||
                std::fabs((r.getMaxX() + pad) - b.x2) > 0.75f || std::fabs((r.getMaxY() + pad) - b.y2) > 0.75f)
                makeDynamic(t.box, t.obj);
        }
        g_scanCursor = (g_scanCursor + slice) % n;
    }
    for (DynBox& d : g_dyn) {
        CCRect r = d.obj->getObjectRect();
        const Box& base = g_boxes[d.idx];
        float pad = base.hazard ? (base.angled ? 4.f : 2.f) : 0.f;
        float cx = r.getMidX(), cy = r.getMidY();
        float nvx = (cx - d.cx) / frames, nvy = (cy - d.cy) / frames;
        d.vx = d.vx * 0.5f + nvx * 0.5f;
        d.vy = d.vy * 0.5f + nvy * 0.5f;
        d.cx = cx; d.cy = cy;
        d.box.x1 = r.getMinX() - pad; d.box.y1 = r.getMinY() - pad;
        d.box.x2 = r.getMaxX() + pad; d.box.y2 = r.getMaxY() + pad;
    }
}

// Uncollected coins ahead of the player (collected coins are hidden by the game).
inline void gatherPlanCoins(float x, int dir, float range) {
    g_planCoins.clear();
    for (const Coin& c : g_coins) {
        float dx = (c.x - x) * (float)dir;
        if (dx < -40.f || dx > range) continue;
        if (!c.obj->isVisible()) continue;
        g_planCoins.push_back(c);
        if ((int)g_planCoins.size() >= cfg::PLAN_COINS_MAX) break;
    }
}
}
