// Safe mode: when the buffer moved at least one input during an attempt, don't
// save that attempt's progress or completion. Attempts where the buffer never
// stepped in are saved normally.

#include "Shared.hpp"

#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/PlayLayer.hpp>

namespace {
    bool blockSaving() {
        return fb::settings().safeMode && fb::buffer::attemptWasAssisted();
    }
}

class $modify(FBSafePlayLayer, PlayLayer) {
    void levelComplete() {
        bool wasTestMode = m_isTestMode;
        if (blockSaving()) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = wasTestMode;
    }

    void showNewBest(bool newReward, int orbs, int diamonds, bool demonKey, bool noRetry, bool noTitle) {
        if (blockSaving()) return;
        PlayLayer::showNewBest(newReward, orbs, diamonds, demonKey, noRetry, noTitle);
    }
};

class $modify(FBSafeLevel, GJGameLevel) {
    void savePercentage(int percent, bool isPracticeMode, int clicks, int attempts, bool isChkValid) {
        if (blockSaving()) return;
        GJGameLevel::savePercentage(percent, isPracticeMode, clicks, attempts, isChkValid);
    }
};
