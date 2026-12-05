// The input buffer.
//
// Every jump-button press or release that reaches a player passes through
// pushButton/releaseButton. Before letting it through, the buffer asks the
// simulation: "if this input happens now, do you crash within the lookahead?"
// If yes, and the same input a few frames later would NOT crash, the input is
// held and applied on that later frame instead. Inputs are never dropped: if
// no later frame works, or the buffer window runs out, the input goes through.
// Long windows are searched a slice at a time so the game never freezes.
//
// The simulation is checked against the real game every frame. Until its
// one-frame predictions have matched the real player for a while, nothing is
// held, so the buffer can only step in when its predictions are trustworthy.

#include "Shared.hpp"

#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace fb {

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

namespace {
    Settings s_settings;

    int intSetting(char const* key, int lo, int hi) {
        auto value = Mod::get()->getSettingValue<int64_t>(key);
        return static_cast<int>(std::clamp<int64_t>(value, lo, hi));
    }
}

Settings const& settings() { return s_settings; }

void reloadSettings() {
    auto mod = Mod::get();
    Settings s;
    s.enabled = mod->getSettingValue<bool>("enabled");
    s.window = intSetting("window", 1, 360);
    s.lookahead = intSetting("lookahead", 6, 360);
    s.autoLookahead = mod->getSettingValue<bool>("auto-lookahead");
    static constexpr char const* pressKeys[] = {
        "press-cube", "press-ship", "press-ball", "press-ufo",
        "press-wave", "press-robot", "press-spider", "press-swing",
    };
    for (int i = 0; i < static_cast<int>(Mode::Count); ++i) {
        s.press[i] = mod->getSettingValue<bool>(pressKeys[i]);
    }
    s.releaseWave = mod->getSettingValue<bool>("release-wave");
    s.releaseShip = mod->getSettingValue<bool>("release-ship");
    s.releaseRobot = mod->getSettingValue<bool>("release-robot");
    s.platformer = mod->getSettingValue<bool>("platformer");
    s.safeMode = mod->getSettingValue<bool>("safe-mode");
    s.statusLabel = mod->getSettingValue<bool>("status-label");
    s.debugLog = mod->getSettingValue<bool>("debug-log");
    s_settings = s;
}

Mode modeOf(PlayerObject* p) {
    if (p->m_isShip) return Mode::Ship;
    if (p->m_isBall) return Mode::Ball;
    if (p->m_isBird) return Mode::Ufo;
    if (p->m_isDart) return Mode::Wave;
    if (p->m_isRobot) return Mode::Robot;
    if (p->m_isSpider) return Mode::Spider;
    if (p->m_isSwing) return Mode::Swing;
    return Mode::Cube;
}

bool isHeld(PlayerObject* p) {
    auto it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
    return it != p->m_holdingButtons.end() && it->second;
}

// ---------------------------------------------------------------------------
// Buffer state
// ---------------------------------------------------------------------------

namespace buffer {

namespace {
    constexpr int kTrustNeeded = 8;     // matching predictions needed before holding inputs
    constexpr int kMinLookahead = 6;    // shortest lookahead the rhythm estimate may pick
    constexpr double kFirstSliceMs = 3.0;  // search time when an input happens
    constexpr double kStepSliceMs = 1.0;   // search time per step while an input is held
    constexpr int kRhythmWindow = 480;  // only rhythm from the last ~2 seconds counts
    constexpr int kHistorySize = 9;

    struct Pending {
        bool push;
        int arrival;   // step the input happened on
        int earliest;  // first step it may be applied on (keeps order and spacing)
        int deadline;  // step it gets applied on no matter what
    };

    struct PlayerBuffer {
        std::deque<Pending> queue;
        int planTick = -1;       // step a held input goes through on (-1: none planned)
        bool searching = false;  // a search for that step is still running

        // simulation checking
        int trust = 0;
        bool hasPrediction = false;
        cocos2d::CCPoint predictedPos;
        double predictedYVel = 0.0;
        bool predictedDeath = false;
        bool changedThisStep = false;

        // how the game steps this player
        int updateCalls = 0;
        int collisionCalls = 0;
        int rotationCalls = 0;
        int nestedRotationCalls = 0;
        float lastUpdateDt = 0.f;
        float lastCollisionDt = 0.f;
        bool lastCollisionFlag = false;
        float lastRotationDt = 0.f;
        StepTiming timing;
        bool timingKnown = false;

        // your recent inputs: (step, push)
        std::deque<std::pair<int, bool>> history;

        int lastHeldFrames = 0;
        int lastHeldTick = -100000;
    };

    PlayLayer* s_layer = nullptr;
    PlayerBuffer s_players[2];
    int s_tick = 0;
    bool s_passthrough = false;
    bool s_inStep = false;
    bool s_assisted = false;
    PlayerObject* s_inUpdate = nullptr;

    cocos2d::CCLabelBMFont* s_label = nullptr;
    std::string s_labelText;

    void resetPlayers(bool keepTiming) {
        for (auto& pb : s_players) {
            auto timing = pb.timing;
            bool known = pb.timingKnown;
            pb = PlayerBuffer{};
            if (keepTiming) {
                pb.timing = timing;
                pb.timingKnown = known;
            }
        }
    }

    int playerIndex(PlayLayer* layer, PlayerObject* player) {
        if (!layer || !player) return -1;
        if (player == layer->m_player1) return 0;
        if (player == layer->m_player2) return 1;
        return -1;
    }

    PlayerObject* playerAt(PlayLayer* layer, int idx) {
        return idx == 0 ? layer->m_player1 : layer->m_player2;
    }

    bool playerActive(PlayLayer* layer, int idx) {
        return idx == 0 || layer->m_gameState.m_isDualMode;
    }

    void remember(PlayerBuffer& pb, bool push) {
        pb.history.emplace_back(s_tick, push);
        while (pb.history.size() > kHistorySize) pb.history.pop_front();
    }

    // How many steps to look ahead after an input. With the rhythm option on,
    // this shrinks to ~80% of how long your recent states of the same kind
    // lasted (holds for a click, releases for a release), so fast spam can
    // still be judged.
    int lookaheadFor(PlayerBuffer const& pb, bool push) {
        auto const& s = settings();
        int lookahead = s.lookahead;
        if (!s.autoLookahead) return lookahead;

        std::vector<int> spans;
        for (size_t i = 1; i < pb.history.size(); ++i) {
            auto const& a = pb.history[i - 1];
            auto const& b = pb.history[i];
            if (a.second == push && b.second != push && s_tick - b.first <= kRhythmWindow) {
                spans.push_back(b.first - a.first);
            }
        }
        if (spans.empty()) return lookahead;
        if (spans.size() > 4) spans.erase(spans.begin(), spans.end() - 4);
        std::sort(spans.begin(), spans.end());
        int estimate = static_cast<int>(spans[spans.size() / 2] * 0.8);
        return std::clamp(estimate, kMinLookahead, lookahead);
    }

    bool modeAllowed(PlayerObject* p, bool push) {
        auto const& s = settings();
        auto mode = modeOf(p);
        if (push) return s.press[static_cast<int>(mode)];
        switch (mode) {
            case Mode::Wave: return s.releaseWave;
            case Mode::Ship: return s.releaseShip;
            case Mode::Robot: return s.releaseRobot;
            default: return false;
        }
    }

    // Everything that has to be true before an input may be held.
    bool canHold(PlayLayer* layer, int idx, PlayerObject* real, bool push) {
        auto const& s = settings();
        auto const& pb = s_players[idx];
        if (!s.enabled) return false;
        if (isHeld(real) == push) return false;
        if (!modeAllowed(real, push)) return false;
        if (layer->m_isPlatformer && !s.platformer) return false;
        if (pb.trust < kTrustNeeded || !pb.timingKnown) return false;
        if (!sim::supported(layer, real)) return false;
        if (real->m_touchingRings && real->m_touchingRings->count() > 0) return false;
        return true;
    }

    // Returns true to apply the input now.
    bool handleVerdict(int idx, sim::Verdict verdict, int plan, bool push) {
        auto& pb = s_players[idx];
        pb.searching = false;
        pb.planTick = -1;
        switch (verdict) {
            case sim::Verdict::Hold:
                if (plan <= s_tick) return true;
                pb.planTick = plan;
                FB_LOG("Frame Buffer: P{} {} is {} frame(s) early, holding it", idx + 1,
                       push ? "click" : "release", plan - s_tick);
                return false;
            case sim::Verdict::Pending:
                pb.searching = true;
                return false;
            case sim::Verdict::ApplyNow:
            default:
                return true;
        }
    }

    // Decide what to do with an input. Returns true to apply it now; otherwise
    // the input is held, either until `planTick` or while the search continues.
    // `followers` are inputs that came after this one and are still waiting;
    // they are simulated with their original spacing (e.g. a short tap).
    bool decide(PlayLayer* layer, int idx, PlayerObject* real, bool push, int windowLeft,
                std::deque<Pending> const& followers, size_t firstFollower, int arrival, double sliceMs) {
        auto& pb = s_players[idx];
        pb.planTick = -1;
        pb.searching = false;
        if (windowLeft <= 0 || !canHold(layer, idx, real, push)) return true;

        sim::ScanRequest request;
        request.push = push;
        request.lookahead = lookaheadFor(pb, push);
        request.limit = windowLeft;
        request.timing = pb.timing;
        int last = 0;
        for (size_t i = firstFollower; i < followers.size(); ++i) {
            auto const& f = followers[i];
            int at = std::max(last + 1, f.arrival - arrival);
            request.followers.push_back({ at, f.push });
            last = at;
        }

        int plan = -1;
        auto verdict = sim::scanStart(idx, layer, real, request, s_tick, sliceMs, plan);
        return handleVerdict(idx, verdict, plan, push);
    }

    void applyHeld(PlayerObject* real, PlayerBuffer& pb, Pending const& input, int idx) {
        s_passthrough = true;
        if (input.push) real->pushButton(PlayerButton::Jump);
        else real->releaseButton(PlayerButton::Jump);
        s_passthrough = false;

        int held = s_tick - input.arrival;
        if (held > 0) {
            s_assisted = true;
            pb.lastHeldFrames = held;
            pb.lastHeldTick = s_tick;
            FB_LOG("Frame Buffer: P{} {} applied {} frame(s) late", idx + 1, input.push ? "click" : "release", held);
        }
    }

    // Apply the oldest held input if its time has come (at most one per step).
    void processQueue(PlayLayer* layer, int idx, PlayerObject* real) {
        auto& pb = s_players[idx];
        if (pb.queue.empty()) return;

        auto& head = pb.queue.front();
        if (s_tick < head.earliest) return;

        bool apply = s_tick >= head.deadline || isHeld(real) == head.push || !settings().enabled;
        if (!apply) {
            if (pb.searching) {
                if (!canHold(layer, idx, real, head.push)) {
                    apply = true;
                }
                else {
                    int plan = -1;
                    auto verdict = sim::scanContinue(idx, layer, real, s_tick, kStepSliceMs, plan);
                    apply = handleVerdict(idx, verdict, plan, head.push);
                }
            }
            else if (pb.planTick < 0 || s_tick >= pb.planTick) {
                apply = decide(layer, idx, real, head.push, head.deadline - s_tick, pb.queue, 1,
                               head.arrival, kStepSliceMs);
            }
        }
        if (!apply) return;

        sim::scanCancel(idx);
        pb.searching = false;
        pb.planTick = -1;
        Pending done = head;
        pb.queue.pop_front();
        applyHeld(real, pb, done, idx);

        if (!pb.queue.empty()) {
            auto& next = pb.queue.front();
            next.earliest = std::max(next.earliest, s_tick + std::max(1, next.arrival - done.arrival));
            next.deadline = std::max(next.deadline, next.earliest);
        }
    }

    void updateStatus(PlayLayer* layer) {
        if (!settings().statusLabel) {
            if (s_label) {
                s_label->removeFromParent();
                s_label = nullptr;
                s_labelText.clear();
            }
            return;
        }
        if (!s_label) {
            auto label = cocos2d::CCLabelBMFont::create("", "bigFont.fnt");
            if (!label) return;
            label->setID("status-label"_spr);
            label->setScale(0.3f);
            label->setOpacity(150);
            label->setAnchorPoint({ 0.f, 0.f });
            label->setPosition({ 4.f, 4.f });
            cocos2d::CCNode* parent = layer->m_uiLayer ? static_cast<cocos2d::CCNode*>(layer->m_uiLayer)
                                                       : static_cast<cocos2d::CCNode*>(layer);
            parent->addChild(label, 1000);
            s_label = label;
            s_labelText.clear();
        }

        auto const& p1 = s_players[0];
        std::string text;
        if (!settings().enabled) text = "Buffer: off";
        else if (p1.trust < kTrustNeeded) text = "Buffer: syncing";
        else text = "Buffer: ready";
        if (s_tick - p1.lastHeldTick < 120) text += fmt::format("  held {}f", p1.lastHeldFrames);

        if (text != s_labelText) {
            s_label->setString(text.c_str());
            s_labelText = text;
        }
    }
}

PlayLayer* activeLayer() { return s_layer; }
bool attemptWasAssisted() { return s_assisted; }

void onLevelEnter(PlayLayer* layer) {
    s_layer = layer;
    resetPlayers(false);
    s_tick = 0;
    s_assisted = false;
    s_passthrough = false;
    s_inStep = false;
    s_inUpdate = nullptr;
    s_label = nullptr;
    s_labelText.clear();
    sim::forget();
}

void onLevelExit() {
    onLevelEnter(nullptr);
}

void onAttemptReset() {
    resetPlayers(true);
    sim::scanCancel(0);
    sim::scanCancel(1);
    s_assisted = false;
}

// --- called from hooks -----------------------------------------------------

template <class Original>
bool onButton(PlayerObject* self, PlayerButton button, bool push, Original&& original) {
    if (s_passthrough || sim::active() || button != PlayerButton::Jump) return original();
    auto layer = PlayLayer::get();
    if (!layer || layer != s_layer) return original();
    int idx = playerIndex(layer, self);
    if (idx < 0) return original();

    auto& pb = s_players[idx];
    remember(pb, push);

    // Something is already being held: keep the order, re-plan with this one in mind.
    if (!pb.queue.empty()) {
        pb.queue.push_back({ push, s_tick, s_tick, s_tick + settings().window });
        sim::scanCancel(idx);
        pb.searching = false;
        pb.planTick = -1;
        return false;
    }

    if (decide(layer, idx, self, push, settings().window, pb.queue, 0, s_tick, kFirstSliceMs)) {
        if (s_inStep) pb.changedThisStep = true;
        return original();
    }
    pb.queue.push_back({ push, s_tick, s_tick, s_tick + settings().window });
    return false;
}

int observedIndex(PlayerObject* player) {
    if (!s_inStep || sim::active()) return -1;
    return playerIndex(s_layer, player);
}

void beforeStep(PlayLayer* layer) {
    ++s_tick;
    for (int idx = 0; idx < 2; ++idx) {
        auto& pb = s_players[idx];
        pb.updateCalls = pb.collisionCalls = pb.rotationCalls = pb.nestedRotationCalls = 0;
        pb.changedThisStep = false;
        pb.hasPrediction = false;

        auto real = playerAt(layer, idx);
        if (!real) continue;
        processQueue(layer, idx, real);

        if (!settings().enabled || !playerActive(layer, idx)) continue;
        if (!sim::supported(layer, real)) {
            // e.g. dashing or dead: start over once it's back to normal
            pb.trust = 0;
            continue;
        }
        if (pb.timingKnown) {
            pb.hasPrediction = sim::predictStep(layer, real, pb.timing, pb.predictedPos, pb.predictedYVel, pb.predictedDeath);
        }
    }
}

void afterStep(PlayLayer* layer) {
    for (int idx = 0; idx < 2; ++idx) {
        auto& pb = s_players[idx];
        auto real = playerAt(layer, idx);

        // Learn how the game steps this player, from steps that weren't split up.
        if (pb.updateCalls == 1) {
            pb.timing.update = pb.lastUpdateDt;
            pb.timing.collision = pb.collisionCalls == 1 ? pb.lastCollisionDt : pb.lastUpdateDt;
            pb.timing.collisionFlag = pb.collisionCalls == 1 ? pb.lastCollisionFlag : false;
            pb.timing.rotationInsideUpdate = pb.nestedRotationCalls > 0 && pb.rotationCalls == pb.nestedRotationCalls;
            pb.timing.rotation = pb.rotationCalls > 0 ? pb.lastRotationDt : pb.lastUpdateDt;
            pb.timingKnown = true;
        }

        // Did the one-step prediction match what really happened?
        if (pb.hasPrediction && real && !pb.changedThisStep) {
            auto pos = real->getPosition();
            bool same = std::fabs(pos.x - pb.predictedPos.x) <= 0.05f &&
                        std::fabs(pos.y - pb.predictedPos.y) <= 0.05f &&
                        std::fabs(real->m_yVelocity - pb.predictedYVel) <= 0.01 &&
                        real->m_isDead == pb.predictedDeath;
            if (same) {
                pb.trust = std::min(pb.trust + 1, 1 << 20);
            }
            else {
                if (pb.trust >= kTrustNeeded) {
                    FB_LOG("Frame Buffer: P{} prediction off by ({:.3f}, {:.3f}), vy {:.4f} vs {:.4f}; pausing",
                           idx + 1, pos.x - pb.predictedPos.x, pos.y - pb.predictedPos.y,
                           real->m_yVelocity, pb.predictedYVel);
                }
                pb.trust = 0;
            }
        }
        pb.hasPrediction = false;
    }
    updateStatus(layer);
}

} // namespace buffer
} // namespace fb

namespace buffer = fb::buffer;

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------

$on_mod(Loaded) {
    fb::reloadSettings();
    listenForAllSettingChanges([](std::string_view, std::shared_ptr<SettingV3>) {
        fb::reloadSettings();
    });
}

class $modify(FBPlayer, PlayerObject) {
    bool pushButton(PlayerButton button) {
        return buffer::onButton(this, button, true, [&] { return PlayerObject::pushButton(button); });
    }

    bool releaseButton(PlayerButton button) {
        return buffer::onButton(this, button, false, [&] { return PlayerObject::releaseButton(button); });
    }

    void update(float dt) {
        int idx = buffer::observedIndex(this);
        if (idx < 0) {
            PlayerObject::update(dt);
            return;
        }
        auto& pb = buffer::s_players[idx];
        pb.updateCalls++;
        pb.lastUpdateDt = dt;
        auto previous = buffer::s_inUpdate;
        buffer::s_inUpdate = this;
        PlayerObject::update(dt);
        buffer::s_inUpdate = previous;
    }

    void updateRotation(float dt) {
        int idx = buffer::observedIndex(this);
        if (idx >= 0) {
            auto& pb = buffer::s_players[idx];
            pb.rotationCalls++;
            pb.lastRotationDt = dt;
            if (buffer::s_inUpdate == this) pb.nestedRotationCalls++;
        }
        PlayerObject::updateRotation(dt);
    }
};

class $modify(FBBaseLayer, GJBaseGameLayer) {
    // Called once per physics step (240 per second at normal speed).
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto layer = PlayLayer::get();
        if (!layer || layer != buffer::s_layer || static_cast<GJBaseGameLayer*>(layer) != this) {
            GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
            return;
        }
        buffer::beforeStep(layer);
        buffer::s_inStep = true;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        buffer::s_inStep = false;
        buffer::afterStep(layer);
    }

    int checkCollisions(PlayerObject* player, float dt, bool flag) {
        int idx = buffer::observedIndex(player);
        if (idx >= 0 && static_cast<GJBaseGameLayer*>(buffer::s_layer) == this) {
            auto& pb = buffer::s_players[idx];
            pb.collisionCalls++;
            pb.lastCollisionDt = dt;
            pb.lastCollisionFlag = flag;
        }
        return GJBaseGameLayer::checkCollisions(player, dt, flag);
    }
};

class $modify(FBPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        buffer::onLevelEnter(nullptr);
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        buffer::onLevelEnter(this);
        return true;
    }

    void resetLevel() {
        buffer::onAttemptReset();
        PlayLayer::resetLevel();
        buffer::onAttemptReset();
    }

    void onQuit() {
        buffer::onLevelExit();
        PlayLayer::onQuit();
    }
};
