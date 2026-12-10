#pragma once
// Central tuning file. Everything the bot assumes about the game lives here.
#include <cstddef>
#include <cstdint>

namespace tb {
namespace cfg {
    // --- cube physics (units per 60 Hz frame) ---
    constexpr float JUMP_V = 11.180032f;
    constexpr float GRAV = 0.958199f;
    constexpr float MAX_FALL = 15.f;
    constexpr float DEFAULT_FLOOR = 90.f;
    constexpr float NO_BOUND = 1e9f;
    constexpr float SPEED_UNIT = 346.2f / 60.f;   // m_playerSpeed 0.9 == 311.58 u/s
    constexpr float COL = 30.f;                   // spatial grid column width

    // --- orbs / pads (impulse in the gravity frame, units per frame) ---
    constexpr float ORB_YELLOW = 11.18f, ORB_PINK = 7.3f, ORB_RED = 15.f, ORB_BLACK = 18.f;
    constexpr float ORB_BLUE_PUSH = 2.f, ORB_GREEN = 7.f;
    constexpr float PAD_YELLOW = 16.f, PAD_PINK = 10.4f, PAD_RED = 20.f, PAD_BLUE_PUSH = 2.f;
    constexpr float ORB_RX = 18.f, ORB_RY = 18.f; // activation reach beyond the player's half-size
    constexpr float DASH_MULT = 2.f;              // dash speed / run speed (re-learned at runtime)
    constexpr int DASH_MAX = 40;                  // frames a dash can be held
    constexpr float COIN_R = 15.f;
    constexpr int ORB_SETTLE = 12;                // frames to stay alive on a landing to call it safe

    // --- search scoring ---
    constexpr float COIN_REWARD = 4000.f;         // only counted on fully surviving plans
    constexpr float ORB_ARC_BONUS = 60.f;         // prefers jump arcs that pass orbs
    constexpr float PEN_WEIGHT = 40.f;
    constexpr float ORB_FIRE_BONUS = 120.f;       // plans that actually fire a validated orb            // learned death penalties
    constexpr size_t BEAM_W = 32;
    constexpr int PLAN_COINS_MAX = 32;
    constexpr int HIST_LEN = 120;                  // frames of input history kept for death analysis
}

struct Tunables {
    int startGuardTicks = 12;     // warm-up ticks after every (re)start
    bool coinRouting = true;
    bool useCache = true;
    bool learning = true;
    int longHorizon = 180;        // 5th / 6th trajectories
    float closeOverhead = 24.f;   // cube: no jump if an object is this close above
    float coinRange = 520.f;
    bool orbThinking = true;
    int pathWindows = 3;          // long trajectory = this many chained planning windows
    bool showAll = true;
    int replanEvery = 2;          // flying modes: full re-plan every N ticks, the plan's own inputs in between
};
inline Tunables g_tun;
inline size_t g_beamW = cfg::BEAM_W;           // widened by auto-train when it keeps failing
inline float g_penGain = 1.f;                  // penalty strength (auto-train raises it)
inline float g_dashMult = cfg::DASH_MULT;
}
