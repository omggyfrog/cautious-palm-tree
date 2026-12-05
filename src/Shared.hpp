#pragma once

#include <Geode/Geode.hpp>

#include <deque>
#include <vector>

using namespace geode::prelude;

namespace fb {

// ---------------------------------------------------------------------------
// Settings (cached, refreshed whenever a setting changes)
// ---------------------------------------------------------------------------

enum class Mode { Cube = 0, Ship, Ball, Ufo, Wave, Robot, Spider, Swing, Count };

struct Settings {
    bool enabled = true;
    int window = 6;
    int lookahead = 24;
    bool autoLookahead = true;
    bool press[static_cast<int>(Mode::Count)] = { true, true, false, true, true, true, false, false };
    bool releaseWave = true;
    bool releaseShip = true;
    bool releaseRobot = false;
    bool platformer = false;
    bool safeMode = true;
    bool statusLabel = false;
    bool debugLog = false;
};

Settings const& settings();
void reloadSettings();

Mode modeOf(PlayerObject* player);
bool isHeld(PlayerObject* player);

// ---------------------------------------------------------------------------
// Look-ahead simulation of one player on an invisible copy
// ---------------------------------------------------------------------------

// How the real game ran the last normal step for a player. The simulation
// replays steps the same way so its predictions line up with the game.
struct StepTiming {
    float update = 0.25f;
    float collision = 0.25f;
    bool collisionFlag = false;
    float rotation = 0.25f;
    bool rotationInsideUpdate = false;
};

struct SimEvent {
    int tick;
    bool push;
};

struct SimResult {
    bool survived = false;   // reached the end of the horizon alive
    int deathTick = 0;       // step index the copy died in (only if !survived && !uncertain)
    bool uncertain = false;  // touched something the simulation can't model, so don't act on it
};

namespace sim {
    bool active();
    bool isCopy(PlayerObject* player);
    void onCopyDied();
    void markUncertain();

    // Forget the copies and any search (called when a level is entered or left).
    void forget();

    // False when the player is in a state the simulation doesn't handle.
    bool supported(PlayLayer* layer, PlayerObject* real);

    // One step with no input change, for checking the simulation against the real game.
    bool predictStep(PlayLayer* layer, PlayerObject* real, StepTiming const& timing,
                     cocos2d::CCPoint& outPos, double& outYVelocity, bool& outDied);

    enum class Verdict {
        ApplyNow,  // let the input through now
        Hold,      // hold it; `planTick` is the step it should go through on
        Pending,   // still searching; keep holding and call scanContinue next step
    };

    struct ScanRequest {
        bool push = true;
        int lookahead = 24;
        int limit = 6;                    // latest step (counted from now) the input may move to
        std::vector<SimEvent> followers;  // inputs that came after this one, relative to it (ticks >= 1)
        StepTiming timing;
    };

    // Decide about an input for player `slot` (0 or 1). Searches for at most
    // `sliceMs` milliseconds per call (the "go now" check always finishes).
    Verdict scanStart(int slot, PlayLayer* layer, PlayerObject* real, ScanRequest const& request,
                      int nowTick, double sliceMs, int& planTick);
    Verdict scanContinue(int slot, PlayLayer* layer, PlayerObject* real, int nowTick,
                         double sliceMs, int& planTick);
    void scanCancel(int slot);
}

// ---------------------------------------------------------------------------
// Buffer state shared between hook files
// ---------------------------------------------------------------------------

namespace buffer {
    // Called from the PlayLayer hooks.
    void onLevelEnter(PlayLayer* layer);
    void onLevelExit();
    void onAttemptReset();

    // True if the buffer moved at least one input this attempt.
    bool attemptWasAssisted();

    // The layer the buffer is running in (nullptr when not in a level).
    PlayLayer* activeLayer();
}

} // namespace fb

#define FB_LOG(...)                                                   \
    do {                                                              \
        if (::fb::settings().debugLog) geode::log::info(__VA_ARGS__); \
    } while (0)
