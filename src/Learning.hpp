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

inline std::string g_lastDeath = "none";

// Attribute the death to the action edges that preceded it (last press, last let-go) and to
// the inputs of the final frames, so the planner moves that press / release / cadence.
inline void learnFromDeath(int mode, float deathX) {
    ++g_deathCount;
    int n = (int)g_hist.size();
    int pressIdx = -1, releaseIdx = -1;
    for (int i = n - 1; i >= 1; --i) {
        if (g_hist[i].mode != mode) break;
        if (pressIdx < 0 && g_hist[i].act && !g_hist[i - 1].act) pressIdx = i;
        if (releaseIdx < 0 && !g_hist[i].act && g_hist[i - 1].act && (n - 1 - i) < 30) releaseIdx = i;
        if (pressIdx >= 0 && releaseIdx >= 0) break;
    }
    auto add = [&](const Hist& h, bool act, float w) {
        float& p = g_pen[penKey(h.mode, (int)std::floor(h.x / 9.f), (int)std::floor(h.y / 12.f), act)];
        p = std::min(30.f, p + w * g_penGain);
    };
    std::string what = "no recent input";
    if (pressIdx >= 0) { add(g_hist[(size_t)pressIdx], true, 8.f); what = "press @" + std::to_string((int)g_hist[(size_t)pressIdx].x); }
    if (releaseIdx >= 0) {
        add(g_hist[(size_t)releaseIdx], false, 5.f);
        what += " let-go @" + std::to_string((int)g_hist[(size_t)releaseIdx].x);
    }
    for (int i = 0; i < std::min(n, 24); ++i) {                    // i = age in frames
        const Hist& h = g_hist[(size_t)(n - 1 - i)];
        if (h.mode != mode) continue;
        add(h, h.act, 2.f * std::exp(-(float)i / 12.f));          // also penalises WAITING here when we never pressed
        if (h.pat > 0) {                                          // pat = 1 + (h<<8 | r<<4 | phase)
            int code = h.pat - 1;
            float& q = g_patPen[patKey(h.mode, (int)std::floor(h.x / 60.f), (code >> 8) & 15, (code >> 4) & 15, code & 15)];
            q = std::min(30.f, q + 1.5f);
        }
    }
    g_lastDeath = "x" + std::to_string((int)deathX) + " " + what;
    g_hist.clear();
}

// Old mistakes fade a little every attempt so one bad estimate cannot block a spot forever.
inline void decayPenalties(float k) {
    for (auto it = g_pen.begin(); it != g_pen.end();) { it->second *= k; if (it->second < 0.2f) it = g_pen.erase(it); else ++it; }
    for (auto it = g_patPen.begin(); it != g_patPen.end();) { it->second *= k; if (it->second < 0.2f) it = g_patPen.erase(it); else ++it; }
}
inline void clearLearning() { g_pen.clear(); g_patPen.clear(); g_hist.clear(); g_deathCount = 0; g_lastDeath = "none"; }

// ---------------------------------------------------------------- auto-train
struct Train {
    bool active = false;
    int attempts = 0;
    int maxAttempts = 200;
    float bestX = 0.f;
    int sinceBest = 0;
    int boost = 0;            // 0..3: longer horizon, wider beam, stronger learning
    bool finished = false;
};
inline Train g_train;
inline void trainReset() { g_train = Train{}; g_beamW = cfg::BEAM_W; g_penGain = 1.f; }
inline void trainBoostApply() {
    g_beamW = cfg::BEAM_W + (size_t)(20 * g_train.boost);
    g_penGain = 1.f + 0.5f * (float)g_train.boost;
}
// Called on every death while training.
inline void trainOnDeath(float x) {
    ++g_train.attempts;
    if (x > g_train.bestX + 10.f) { g_train.bestX = x; g_train.sinceBest = 0; g_train.boost = std::max(0, g_train.boost - 1); }
    else if (++g_train.sinceBest >= 4) { g_train.sinceBest = 0; g_train.boost = std::min(3, g_train.boost + 1); }
    trainBoostApply();
    if (g_train.attempts >= g_train.maxAttempts) { g_train.active = false; g_train.finished = true; }
}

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
