#pragma once
// Post-death adaptation (penalty maps) and the per-level validated input cache.
#include <Geode/Geode.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>
#include "Config.hpp"

namespace tb {
using namespace geode::prelude;

inline std::vector<CCPoint> g_deaths;                 // failed X points (preview)
inline void drawX(CCDrawNode* d, CCPoint p, ccColor4F col, float size = 7.f) {
    d->drawSegment({p.x - size, p.y - size}, {p.x + size, p.y + size}, 1.5f, col);
    d->drawSegment({p.x - size, p.y + size}, {p.x + size, p.y - size}, 1.5f, col);
}

// ---------------------------------------------------------------- death penalties
struct Hist { float x, y; bool act; int mode; int pat; };
inline std::vector<Hist> g_hist;                      // newest last
inline std::unordered_map<uint64_t, float> g_pen;     // (mode, x cell, y cell, action) -> weight
inline std::unordered_map<uint64_t, float> g_patPen;  // (mode, x bucket, spam pattern) -> weight
inline int g_deathCount = 0;

inline uint64_t penKey(int mode, int xb, int yb, bool act) {
    return (uint64_t)(mode & 15) | ((uint64_t)(uint32_t)(xb + 200000) << 4) |
           ((uint64_t)(uint32_t)(yb + 200000) << 28) | ((uint64_t)(act ? 1 : 0) << 52);
}
inline uint64_t patKey(int mode, int xb, int h, int r, int phase) {
    return (uint64_t)(mode & 15) | ((uint64_t)(uint32_t)(xb + 200000) << 4) |
           ((uint64_t)(h & 15) << 28) | ((uint64_t)(r & 15) << 32) | ((uint64_t)(phase & 15) << 36);
}

// Penalty of taking action `act` at this spot (strongest of the neighbouring cells).
inline float penalty(int mode, float x, float y, bool act) {
    if (g_pen.empty()) return 0.f;
    int xb = (int)std::floor(x / 9.f), yb = (int)std::floor(y / 12.f);
    float best = 0.f;
    for (int dx = -1; dx <= 1; ++dx) {
        auto it = g_pen.find(penKey(mode, xb + dx, yb, act));
        if (it != g_pen.end()) best = std::max(best, it->second);
    }
    return best;
}
inline float patPenalty(int mode, float x, int h, int r, int phase) {
    if (g_patPen.empty()) return 0.f;
    int xb = (int)std::floor(x / 60.f);
    float best = 0.f;
    for (int dx = -1; dx <= 1; ++dx) {
        auto it = g_patPen.find(patKey(mode, xb + dx, h, r, phase));
        if (it != g_patPen.end()) best = std::max(best, it->second);
    }
    return best;
}

inline void recordHist(float x, float y, bool act, int mode, int pat) {
    g_hist.push_back({x, y, act, mode, pat});
    if ((int)g_hist.size() > cfg::HIST_LEN) g_hist.erase(g_hist.begin());
}

// Log what caused the death and make the same (spot, action) combos and spam
// cadences less attractive on later attempts.
inline void learnFromDeath(int mode) {
    ++g_deathCount;
    int n = (int)g_hist.size();
    for (int i = 0; i < n; ++i) {
        const Hist& h = g_hist[n - 1 - i];                // i = age in frames
        if (h.mode != mode) continue;
        float w = 3.f * std::exp(-(float)i / 10.f);
        float& p = g_pen[penKey(h.mode, (int)std::floor(h.x / 9.f), (int)std::floor(h.y / 12.f), h.act)];
        p = std::min(25.f, p + w);
        if (h.pat > 0 && i < 12) {                        // pat = 1 + (h<<8 | r<<4 | phase)
            int code = h.pat - 1;
            float& q = g_patPen[patKey(h.mode, (int)std::floor(h.x / 60.f), (code >> 8) & 15, (code >> 4) & 15, code & 15)];
            q = std::min(30.f, q + 2.5f);
        }
    }
    g_hist.clear();
}
inline void clearLearning() { g_pen.clear(); g_patPen.clear(); g_hist.clear(); g_deathCount = 0; }

// ---------------------------------------------------------------- per-level cache
struct Change { float x; float y; uint8_t act; uint8_t mode; };
inline std::vector<Change> g_cache;        // validated input changes for this level
inline std::vector<Change> g_trace;        // this attempt
inline float g_cacheEnd = 0.f;             // cache is valid for x <= g_cacheEnd
inline std::string g_cacheKey;
inline bool g_cacheOK = true;              // false after a desync (until next attempt)
inline bool g_traceHold = false;
inline bool g_cacheDirty = false;

inline void traceFrame(float x, float y, bool hold, int mode) {
    if (g_trace.empty() || hold != g_traceHold) {
        g_trace.push_back({x, y, (uint8_t)(hold ? 1 : 0), (uint8_t)mode});
        g_traceHold = hold;
    }
}
inline void traceReset() { g_trace.clear(); g_traceHold = false; }

// Keep the validated prefix of the attempt: everything up to `upToX`.
inline void commitTrace(float upToX) {
    if (g_trace.empty() || g_trace.front().x > 80.f) return;   // attempt did not start at the beginning
    if (upToX <= g_cacheEnd) return;
    g_cache.clear();
    for (const Change& c : g_trace) if (c.x <= upToX) g_cache.push_back(c);
    g_cacheEnd = upToX;
    g_cacheDirty = true;
}
inline void invalidateCacheFrom(float x) {
    while (!g_cache.empty() && g_cache.back().x >= x) g_cache.pop_back();
    g_cacheEnd = std::min(g_cacheEnd, x);
    g_cacheDirty = true;
}

// Cached hold state for position x; false when there is no usable cache (live planning).
inline bool cacheLookup(float x, float y, int mode, bool& hold) {
    if (!g_tun.useCache || !g_cacheOK || g_cache.empty() || x > g_cacheEnd) return false;
    auto it = std::upper_bound(g_cache.begin(), g_cache.end(), x, [](float v, const Change& c) { return v < c.x; });
    if (it == g_cache.begin()) return false;
    --it;
    if (it->mode != mode) { g_cacheOK = false; return false; }
    if (std::fabs(x - it->x) < 6.f && std::fabs(y - it->y) > 14.f) { g_cacheOK = false; return false; }   // desync
    hold = it->act != 0;
    return true;
}
// Same lookup without the desync checks, used to roll the cached inputs forward in the simulator.
inline bool cacheHoldAt(float x, int mode, bool& hold) {
    if (g_cache.empty() || x > g_cacheEnd) return false;
    auto it = std::upper_bound(g_cache.begin(), g_cache.end(), x, [](float v, const Change& c) { return v < c.x; });
    if (it == g_cache.begin()) return false;
    --it;
    if (it->mode != mode) return false;
    hold = it->act != 0;
    return true;
}

inline std::string serializeCache() {
    std::string out;
    char buf[64];
    out.reserve(g_cache.size() * 16 + 16);
    std::snprintf(buf, sizeof buf, "%.1f|", g_cacheEnd);
    out += buf;
    for (const Change& c : g_cache) {
        std::snprintf(buf, sizeof buf, "%.1f,%.1f,%d,%d;", c.x, c.y, (int)c.act, (int)c.mode);
        out += buf;
    }
    return out;
}
inline void deserializeCache(const std::string& s) {
    g_cache.clear();
    g_cacheEnd = 0.f;
    size_t bar = s.find('|');
    if (bar == std::string::npos) return;
    g_cacheEnd = (float)std::atof(s.substr(0, bar).c_str());
    size_t i = bar + 1;
    while (i < s.size()) {
        size_t e = s.find(';', i);
        if (e == std::string::npos) break;
        float x = 0, y = 0; int a = 0, m = 0;
        if (std::sscanf(s.substr(i, e - i).c_str(), "%f,%f,%d,%d", &x, &y, &a, &m) == 4)
            g_cache.push_back({x, y, (uint8_t)a, (uint8_t)m});
        i = e + 1;
    }
    if (g_cache.size() > 40000) g_cache.resize(40000);
}
inline void loadCache(const std::string& key) {
    g_cacheKey = key;
    g_cacheOK = true;
    std::string s = Mod::get()->getSavedValue<std::string>("cache-" + key, "");
    deserializeCache(s);
    g_cacheDirty = false;
}
inline void saveCache() {
    if (g_cacheKey.empty() || !g_cacheDirty) return;
    Mod::get()->setSavedValue<std::string>("cache-" + g_cacheKey, serializeCache());
    g_cacheDirty = false;
}
}
