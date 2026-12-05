// Look-ahead simulation.
//
// The buffer needs to know whether an input made right now would crash you a
// few frames later, and whether the same input made a little later would not.
// To find out, it copies the player's physics state onto an invisible second
// PlayerObject and steps that copy forward with the game's own movement and
// collision code. Anything the copy touches that could change the real game
// (triggers, orbs, portals, pads, coins, checkpoints...) is blocked in
// SimGuards.cpp, and touching an orb/pad/portal marks the run "uncertain" so the
// buffer leaves that input alone.
//
// Searching later frames: a second hidden copy per player ("waiting" copy)
// keeps the state you'd be in if the input waited N frames. Each try steps it
// one more frame, copies it to the runner and plays the input from there, so a
// search over a long window costs one look-ahead per frame tried instead of
// re-simulating the wait every time. A search that doesn't finish within its
// time slice continues on the next physics step.

#include "Shared.hpp"

#include <chrono>

namespace fb::sim {

namespace {
    using Clock = std::chrono::steady_clock;

    PlayLayer* s_owner = nullptr;                       // layer the copies belong to
    cocos2d::CCNode* s_holder = nullptr;                // invisible node, child of the layer
    PlayerObject* s_runner = nullptr;                   // runs every look-ahead
    PlayerObject* s_waiting[2] = { nullptr, nullptr };  // per player, used by long searches
    bool s_createFailed = false;                        // don't retry every frame if creation failed

    bool s_active = false;
    bool s_died = false;
    bool s_uncertain = false;

    struct ActiveScope {
        ActiveScope() {
            s_active = true;
            s_died = false;
            s_uncertain = false;
        }
        ~ActiveScope() { s_active = false; }
        ActiveScope(ActiveScope const&) = delete;
        ActiveScope& operator=(ActiveScope const&) = delete;
    };

    struct ScanData {
        bool active = false;
        int baseTick = 0;              // step the search started on
        int limit = 0;                 // latest delay allowed
        int waited = 0;                // frames of waiting simulated; s_waiting[slot] is in that state
        bool firstReset = false;
        Mode mode = Mode::Cube;
        std::vector<SimEvent> events;  // the input and any followers, relative to when it goes through
        int lookahead = 0;
        StepTiming timing;
    };
    ScanData s_scans[2];

    template <class A, class B>
    bool missing(A* real, B* copy) {
        return real != nullptr && copy == nullptr;
    }

    bool hasEntries(cocos2d::CCDictionary* dict) {
        return dict && dict->count() > 0;
    }

    // Whether the player's per-step collision log still holds the previous
    // step's entries (the game clears it once per step).
    bool logHasData(PlayerObject* p) {
        return hasEntries(p->m_collisionLogTop) || hasEntries(p->m_collisionLogBottom) ||
               hasEntries(p->m_collisionLogLeft) || hasEntries(p->m_collisionLogRight) ||
               p->m_lastCollisionBottom != -1 || p->m_lastCollisionTop != -1 ||
               p->m_lastCollisionLeft != -1 || p->m_lastCollisionRight != -1;
    }

    void clearLog(PlayerObject* p) {
        if (p->m_collisionLogTop) p->m_collisionLogTop->removeAllObjects();
        if (p->m_collisionLogBottom) p->m_collisionLogBottom->removeAllObjects();
        if (p->m_collisionLogLeft) p->m_collisionLogLeft->removeAllObjects();
        if (p->m_collisionLogRight) p->m_collisionLogRight->removeAllObjects();
    }

    // Keep a copy's trails and particles hidden and idle.
    void quiet(PlayerObject* c) {
        if (!c) return;
        if (c->m_regularTrail) c->m_regularTrail->setVisible(false);
        if (c->m_shipStreak) c->m_shipStreak->setVisible(false);
        if (c->m_waveTrail) c->m_waveTrail->setVisible(false);
        if (c->m_particleSystems) {
            for (unsigned int i = 0; i < c->m_particleSystems->count(); ++i) {
                if (auto particle = typeinfo_cast<cocos2d::CCParticleSystem*>(c->m_particleSystems->objectAtIndex(i))) {
                    particle->stopSystem();
                    particle->setVisible(false);
                }
            }
        }
    }

    void resetFor(PlayLayer* layer) {
        // Old pointers belonged to the previous layer, which owns (and frees) them.
        s_owner = layer;
        s_holder = nullptr;
        s_runner = nullptr;
        s_waiting[0] = s_waiting[1] = nullptr;
        s_createFailed = false;
        for (auto& scan : s_scans) scan.active = false;
    }

    PlayerObject* makeCopy(PlayLayer* layer, char const* id) {
        if (!s_holder) {
            auto holder = cocos2d::CCNode::create();
            holder->setVisible(false);
            holder->setID("simulation"_spr);
            layer->addChild(holder);
            s_holder = holder;
        }

        // The copy's particles and trails get added to this layer, which sits
        // inside the invisible holder, so nothing it does is ever drawn.
        auto sink = cocos2d::CCLayer::create();
        sink->setVisible(false);
        s_holder->addChild(sink);

        auto gm = GameManager::get();
        auto copy = PlayerObject::create(gm->getPlayerFrame(), gm->getPlayerShip(), layer, sink, true);
        if (!copy) return nullptr;
        copy->setID(id);
        sink->addChild(copy);
        copy->setVisible(false);
        quiet(copy);
        return copy;
    }

    PlayerObject* getRunner(PlayLayer* layer) {
        if (s_owner != layer) resetFor(layer);
        if (!s_runner && !s_createFailed) {
            s_runner = makeCopy(layer, "simulated-player"_spr);
            if (!s_runner) s_createFailed = true;
        }
        return s_runner;
    }

    PlayerObject* getWaiting(PlayLayer* layer, int slot) {
        if (s_owner != layer) resetFor(layer);
        if (!s_waiting[slot] && !s_createFailed) {
            s_waiting[slot] = makeCopy(layer, slot == 0 ? "simulated-wait-p1"_spr : "simulated-wait-p2"_spr);
            if (!s_waiting[slot]) s_createFailed = true;
        }
        return s_waiting[slot];
    }

    // Put copy `c` in the same gamemode/size/orientation as `r` (the game sets
    // up the vehicle sprites), and make sure every helper object `r` uses in
    // that mode exists on `c`, so the game's update code can't hit a null pointer.
    bool prepareMode(PlayerObject* c, PlayerObject* r) {
        if (modeOf(c) != modeOf(r) || c->m_vehicleSize != r->m_vehicleSize ||
            c->m_isPlatformer != r->m_isPlatformer || c->m_isUpsideDown != r->m_isUpsideDown ||
            c->m_isSideways != r->m_isSideways || c->m_isGoingLeft != r->m_isGoingLeft) {
            c->copyAttributes(r);
        }

        if (!c->m_collisionLogTop || !c->m_collisionLogBottom || !c->m_collisionLogLeft ||
            !c->m_collisionLogRight || !c->m_touchingRings || !c->m_particleSystems)
            return false;
        if (missing(r->m_regularTrail, c->m_regularTrail) || missing(r->m_shipStreak, c->m_shipStreak) ||
            missing(r->m_waveTrail, c->m_waveTrail) || missing(r->m_vehicleSprite, c->m_vehicleSprite) ||
            missing(r->m_birdVehicle, c->m_birdVehicle) || missing(r->m_iconSprite, c->m_iconSprite) ||
            missing(r->m_mainLayer, c->m_mainLayer) || missing(r->m_actionManager, c->m_actionManager))
            return false;
        if (r->m_isRobot && (missing(r->m_robotSprite, c->m_robotSprite) ||
                             missing(r->m_robotBatchNode, c->m_robotBatchNode) ||
                             missing(r->m_robotFire, c->m_robotFire)))
            return false;
        if (r->m_isSpider && (missing(r->m_spiderSprite, c->m_spiderSprite) ||
                              missing(r->m_spiderBatchNode, c->m_spiderBatchNode)))
            return false;
        if (r->m_isSwing && (missing(r->m_swingFireMiddle, c->m_swingFireMiddle) ||
                             missing(r->m_swingFireBottom, c->m_swingFireBottom) ||
                             missing(r->m_swingFireTop, c->m_swingFireTop)))
            return false;
        return true;
    }

    // Copy everything that affects movement and collisions from `r` to `c`.
    // `r` can be the real player or another copy.
    void copyState(PlayerObject* c, PlayerObject* r) {
        // Node transform. The base implementations are used on purpose:
        // PlayerObject's own setters also move sprites and effects around.
        c->cocos2d::CCNode::setPosition(r->getPosition());
        c->cocos2d::CCNode::setRotationX(r->getRotationX());
        c->cocos2d::CCNode::setRotationY(r->getRotationY());
        c->cocos2d::CCNode::setScaleX(r->getScaleX());
        c->cocos2d::CCNode::setScaleY(r->getScaleY());
        c->cocos2d::CCNode::setContentSize(r->getContentSize());

        // GameObject state used for movement and hitboxes.
        c->m_positionX = r->m_positionX;
        c->m_positionY = r->m_positionY;
        c->m_lastPosition = r->m_lastPosition;
        c->m_unmodifiedPositionX = r->m_unmodifiedPositionX;
        c->m_unmodifiedPositionY = r->m_unmodifiedPositionY;
        c->m_startPosition = r->m_startPosition;
        c->m_width = r->m_width;
        c->m_height = r->m_height;
        c->m_scaleX = r->m_scaleX;
        c->m_scaleY = r->m_scaleY;
        c->m_isFlipX = r->m_isFlipX;
        c->m_isFlipY = r->m_isFlipY;
        c->m_customBoxOffset = r->m_customBoxOffset;
        c->m_boxOffset = r->m_boxOffset;
        c->m_boxOffsetCalculated = r->m_boxOffsetCalculated;
        c->m_objectRadius = r->m_objectRadius;
        c->m_objectRect = r->m_objectRect;
        c->m_isObjectRectDirty = r->m_isObjectRectDirty;
        c->m_isOrientedBoxDirty = true;

        // PlayerObject state (generated list).
#define COPY(field) c->field = r->field
#include "CopyFields.inl"
#undef COPY

        // Things a copy must never do or carry over.
        c->m_playEffects = false;
        c->m_pendingCheckpoint = nullptr;
        c->m_quickCheckpointMode = false;
        c->m_shouldTryPlacingCheckpoint = false;
        c->m_checkpointTimeout = false;
        c->m_canPlaceCheckpoint = false;
        c->m_touchingRings->removeAllObjects();
        clearLog(c);
        c->stopAllActions();
    }

    bool sync(PlayerObject* c, PlayerObject* r) {
        if (!prepareMode(c, r)) return false;
        copyState(c, r);
        c->m_isDead = false;
        return true;
    }

    enum class Outcome { Alive, Died, Uncertain };

    // One physics step, done the way the game does it for real players.
    Outcome stepOnce(PlayLayer* layer, PlayerObject* c, StepTiming const& t, bool resetLog) {
        if (resetLog) c->resetCollisionLog(false);
        c->update(t.update);
        if (!s_died && !c->m_isDead) {
            layer->checkCollisions(c, t.collision, t.collisionFlag);
        }
        if (!s_died && !c->m_isDead && !t.rotationInsideUpdate) {
            c->updateRotation(t.rotation);
        }
        if (s_uncertain) return Outcome::Uncertain;
        if (s_died || c->m_isDead) return Outcome::Died;
        return Outcome::Alive;
    }

    // Run copy `c` from its current state for `horizon` steps, applying
    // `events` (jump presses/releases) at the start of the given steps.
    SimResult runFrom(PlayLayer* layer, PlayerObject* c, StepTiming const& t,
                      std::vector<SimEvent> const& events, int horizon, bool firstReset) {
        SimResult result;
        s_died = false;
        s_uncertain = false;
        size_t next = 0;
        for (int step = 0; step < horizon; ++step) {
            while (next < events.size() && events[next].tick <= step) {
                if (events[next].tick == step) {
                    if (events[next].push) c->pushButton(PlayerButton::Jump);
                    else c->releaseButton(PlayerButton::Jump);
                }
                ++next;
            }
            auto outcome = stepOnce(layer, c, t, step > 0 || firstReset);
            if (outcome == Outcome::Uncertain) {
                result.uncertain = true;
                return result;
            }
            if (outcome == Outcome::Died) {
                result.deathTick = step;
                return result;
            }
        }
        result.survived = true;
        return result;
    }

    Clock::time_point deadlineIn(double ms) {
        return Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms));
    }

    // Try the input one frame later at a time, until a frame works, waiting any
    // longer would crash, the window runs out, or the time slice is used up.
    Verdict advance(int slot, PlayLayer* layer, PlayerObject* runner, PlayerObject* waiting,
                    Clock::time_point until, int& planTick) {
        auto& scan = s_scans[slot];
        while (scan.waited < scan.limit) {
            // one more frame of waiting
            s_died = false;
            s_uncertain = false;
            auto outcome = stepOnce(layer, waiting, scan.timing, scan.waited > 0 || scan.firstReset);
            if (outcome != Outcome::Alive) {
                // Waiting any longer crashes (or can't be predicted): nothing later can help.
                scan.active = false;
                return Verdict::ApplyNow;
            }
            scan.waited++;

            // the input on that frame
            copyState(runner, waiting);
            auto result = runFrom(layer, runner, scan.timing, scan.events, scan.lookahead, true);
            if (result.uncertain) {
                scan.active = false;
                return Verdict::ApplyNow;
            }
            if (result.survived) {
                scan.active = false;
                planTick = scan.baseTick + scan.waited;
                return Verdict::Hold;
            }
            if (Clock::now() >= until) return Verdict::Pending;
        }
        scan.active = false;
        return Verdict::ApplyNow;
    }
}

bool active() { return s_active; }

bool isCopy(PlayerObject* player) {
    return player && (player == s_runner || player == s_waiting[0] || player == s_waiting[1]);
}

void onCopyDied() { s_died = true; }
void markUncertain() { s_uncertain = true; }

void forget() {
    resetFor(nullptr);
    s_active = false;
}

bool supported(PlayLayer* layer, PlayerObject* real) {
    if (!layer || !real) return false;
    if (real->m_isDead || real->m_isDashing || real->m_isLocked) return false;
    if (layer->m_playerDied || layer->m_hasCompletedLevel || layer->m_levelEndAnimationStarted) return false;
    return true;
}

bool predictStep(PlayLayer* layer, PlayerObject* real, StepTiming const& timing,
                 cocos2d::CCPoint& outPos, double& outYVelocity, bool& outDied) {
    auto runner = getRunner(layer);
    if (!runner) return false;
    bool firstReset = logHasData(real);

    ActiveScope scope;
    if (!sync(runner, real)) {
        quiet(runner);
        return false;
    }
    auto result = runFrom(layer, runner, timing, {}, 1, firstReset);
    quiet(runner);
    if (result.uncertain) return false;
    outPos = runner->getPosition();
    outYVelocity = runner->m_yVelocity;
    outDied = !result.survived;
    return true;
}

Verdict scanStart(int slot, PlayLayer* layer, PlayerObject* real, ScanRequest const& request,
                  int nowTick, double sliceMs, int& planTick) {
    scanCancel(slot);
    auto until = deadlineIn(sliceMs);

    // Create the copies before the simulation starts.
    auto runner = getRunner(layer);
    auto waiting = request.limit > 0 ? getWaiting(layer, slot) : nullptr;
    if (!runner) return Verdict::ApplyNow;

    bool firstReset = logHasData(real);
    std::vector<SimEvent> events;
    events.push_back({ 0, request.push });
    events.insert(events.end(), request.followers.begin(), request.followers.end());

    ActiveScope scope;

    // Fine to go now?
    if (!sync(runner, real)) {
        quiet(runner);
        return Verdict::ApplyNow;
    }
    auto now = runFrom(layer, runner, request.timing, events, request.lookahead, firstReset);
    if (now.uncertain || now.survived || request.limit <= 0 || !waiting) {
        quiet(runner);
        return Verdict::ApplyNow;
    }

    // No: look for the first later frame that works, starting from now.
    if (!sync(waiting, real) || !prepareMode(runner, real)) {
        quiet(runner);
        quiet(waiting);
        return Verdict::ApplyNow;
    }
    auto& scan = s_scans[slot];
    scan.active = true;
    scan.baseTick = nowTick;
    scan.limit = request.limit;
    scan.waited = 0;
    scan.firstReset = firstReset;
    scan.mode = modeOf(real);
    scan.events = std::move(events);
    scan.lookahead = request.lookahead;
    scan.timing = request.timing;

    auto verdict = advance(slot, layer, runner, waiting, until, planTick);
    quiet(runner);
    quiet(waiting);
    return verdict;
}

Verdict scanContinue(int slot, PlayLayer* layer, PlayerObject* real, int nowTick, double sliceMs, int& planTick) {
    auto& scan = s_scans[slot];
    if (!scan.active) return Verdict::ApplyNow;

    // The next frame to try is baseTick + waited + 1. If that's already in the
    // past, the search is too slow to keep up: let the input through.
    if (scan.baseTick + scan.waited + 1 < nowTick || modeOf(real) != scan.mode) {
        scan.active = false;
        return Verdict::ApplyNow;
    }

    auto until = deadlineIn(sliceMs);
    auto runner = getRunner(layer);
    auto waiting = getWaiting(layer, slot);
    if (!runner || !waiting) {
        scan.active = false;
        return Verdict::ApplyNow;
    }

    ActiveScope scope;
    // Other simulations may have used the runner since; set its mode up again.
    if (!prepareMode(runner, real)) {
        scan.active = false;
        quiet(runner);
        return Verdict::ApplyNow;
    }
    auto verdict = advance(slot, layer, runner, waiting, until, planTick);
    quiet(runner);
    quiet(waiting);
    return verdict;
}

void scanCancel(int slot) {
    if (slot >= 0 && slot < 2) s_scans[slot].active = false;
}

} // namespace fb::sim
