// While the copy is being simulated, nothing it touches may change the real
// game: no triggers, orbs, pads, portals, coins, events or checkpoints. The
// hooks below block those side effects. Anything that would have changed the
// copy's movement in a way the simulation can't follow (orbs, pads, portals,
// teleports, speed changes) marks the run uncertain, and the buffer then
// leaves that input alone.

#include "Shared.hpp"

#include <Geode/ObjectIDs.hpp>

#include <algorithm>

#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

namespace sim = fb::sim;

namespace {
    bool isSimCopy(PlayerObject* player) {
        return sim::active() && sim::isCopy(player);
    }

    // Objects whose effect on movement the simulation doesn't reproduce.
    bool changesMovement(GameObject* obj) {
        switch (obj->m_objectType) {
            case GameObjectType::InverseGravityPortal:
            case GameObjectType::NormalGravityPortal:
            case GameObjectType::GravityTogglePortal:
            case GameObjectType::ShipPortal:
            case GameObjectType::CubePortal:
            case GameObjectType::BallPortal:
            case GameObjectType::UfoPortal:
            case GameObjectType::WavePortal:
            case GameObjectType::RobotPortal:
            case GameObjectType::SpiderPortal:
            case GameObjectType::SwingPortal:
            case GameObjectType::RegularSizePortal:
            case GameObjectType::MiniSizePortal:
            case GameObjectType::DualPortal:
            case GameObjectType::SoloPortal:
            case GameObjectType::TeleportPortal:
            case GameObjectType::YellowJumpPad:
            case GameObjectType::PinkJumpPad:
            case GameObjectType::GravityPad:
            case GameObjectType::RedJumpPad:
            case GameObjectType::SpiderPad:
            case GameObjectType::YellowJumpRing:
            case GameObjectType::PinkJumpRing:
            case GameObjectType::GravityRing:
            case GameObjectType::GreenRing:
            case GameObjectType::DropRing:
            case GameObjectType::RedJumpRing:
            case GameObjectType::CustomRing:
            case GameObjectType::DashRing:
            case GameObjectType::GravityDashRing:
            case GameObjectType::SpiderOrb:
            case GameObjectType::TeleportOrb:
            case GameObjectType::Breakable:
            case GameObjectType::Special:
                return true;
            default:
                break;
        }
        switch (obj->m_objectID) {
            case 200:  // speed portals
            case 201:
            case 202:
            case 203:
            case 1334:
                return true;
            default:
                return false;
        }
    }

    // Modifier blocks that only change the player's own state (D, J, S, H, F and G blocks).
    bool isMovementModifier(GameObject* obj) {
        switch (obj->m_objectID) {
            case ObjectID::AllowWaveDragModifier:
            case ObjectID::StopJumpBufferModifier:
            case ObjectID::StopDashModifier:
            case ObjectID::AllowHeadCollisionModifier:
            case ObjectID::ForceBlock:
            case ObjectID::GravityFlipModifier:
            case ObjectID::ForceCircle:
                return true;
            default:
                return false;
        }
    }

    bool overlaps(PlayerObject* player, GameObject* obj) {
        auto rect = player->getObjectRect();
        // a little slack so near-misses also count
        rect.origin.x -= 2.f;
        rect.origin.y -= 2.f;
        rect.size.width += 4.f;
        rect.size.height += 4.f;
        return rect.intersectsRect(obj->getObjectRect());
    }
}

class $modify(FBSimGuardLayer, GJBaseGameLayer) {
    // Only solid blocks, hazards, slopes and the D/J/S/H/F/G modifier blocks
    // reach the copy. Everything else is skipped, and touching an
    // object that would change its movement marks the run uncertain.
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        if (!isSimCopy(player) || !objects) {
            GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
            return;
        }

        static std::vector<GameObject*> kept;
        kept.clear();
        int total = std::min(count, static_cast<int>(objects->size()));
        for (int i = 0; i < total; ++i) {
            GameObject* obj = (*objects)[i];
            if (!obj) continue;
            switch (obj->m_objectType) {
                case GameObjectType::Solid:
                case GameObjectType::Hazard:
                case GameObjectType::AnimatedHazard:
                case GameObjectType::Slope:
                    kept.push_back(obj);
                    break;
                case GameObjectType::Modifier:
                    // Other modifier-type objects (touch triggers and such) are
                    // skipped; touching one means the run can't be trusted.
                    if (isMovementModifier(obj)) kept.push_back(obj);
                    else if (overlaps(player, obj)) sim::markUncertain();
                    break;
                default:
                    if (changesMovement(obj) && overlaps(player, obj)) sim::markUncertain();
                    break;
            }
        }
        GJBaseGameLayer::collisionCheckObjects(player, &kept, static_cast<int>(kept.size()), dt);
    }

    bool canBeActivatedByPlayer(PlayerObject* player, EffectGameObject* obj) {
        if (sim::active()) return false;
        return GJBaseGameLayer::canBeActivatedByPlayer(player, obj);
    }

    void playerTouchedRing(PlayerObject* player, RingObject* ring) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        GJBaseGameLayer::playerTouchedRing(player, ring);
    }

    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* obj) {
        if (sim::active()) return;
        GJBaseGameLayer::playerTouchedTrigger(player, obj);
    }

    void gameEventTriggered(GJGameEvent event, int material, int playerID) {
        if (sim::active()) return;
        GJBaseGameLayer::gameEventTriggered(event, material, playerID);
    }

    // Ball, swing and spider flip gravity through the game layer, which also
    // handles dual mode and effects. For the copy, only flip the copy.
    void flipGravity(PlayerObject* player, bool flip, bool noEffects) {
        if (sim::active()) {
            static bool inFlip = false;
            if (sim::isCopy(player) && !inFlip) {
                inFlip = true;
                player->flipGravity(flip, true);
                inFlip = false;
            }
            else {
                sim::markUncertain();
            }
            return;
        }
        GJBaseGameLayer::flipGravity(player, flip, noEffects);
    }

    void bumpPlayer(PlayerObject* player, EffectGameObject* obj) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        GJBaseGameLayer::bumpPlayer(player, obj);
    }

    void playerWillSwitchMode(PlayerObject* player, GameObject* obj) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        GJBaseGameLayer::playerWillSwitchMode(player, obj);
    }

    void destroyObject(GameObject* obj) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        GJBaseGameLayer::destroyObject(obj);
    }

    void pickupItem(EffectGameObject* obj) {
        if (sim::active()) return;
        GJBaseGameLayer::pickupItem(obj);
    }

    void teleportPlayer(TeleportPortalObject* obj, PlayerObject* player) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        GJBaseGameLayer::teleportPlayer(obj, player);
    }
};

class $modify(FBSimGuardPlayLayer, PlayLayer) {
    // The copy "dying" is how the simulation detects a crash. It must never
    // reach the real death handling.
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (sim::isCopy(player)) {
            if (sim::active()) {
                sim::onCopyDied();
                player->m_isDead = true;
            }
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void playEndAnimationToPos(cocos2d::CCPoint pos) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        PlayLayer::playEndAnimationToPos(pos);
    }
};

class $modify(FBSimGuardPlayer, PlayerObject) {
    void ringJump(RingObject* ring, bool skipCheck) {
        if (sim::active()) {
            sim::markUncertain();
            return;
        }
        PlayerObject::ringJump(ring, skipCheck);
    }

    void incrementJumps() {
        if (sim::active()) return;
        PlayerObject::incrementJumps();
    }

    void playSpiderDashEffect(cocos2d::CCPoint from, cocos2d::CCPoint to) {
        if (sim::active()) return;
        PlayerObject::playSpiderDashEffect(from, to);
    }

    void tryPlaceCheckpoint() {
        if (sim::active()) return;
        PlayerObject::tryPlaceCheckpoint();
    }

    // Speed changes aren't modelled. Let it happen to the copy, but don't trust the run.
    void updateTimeMod(float speed, bool noEffects) {
        if (sim::active()) sim::markUncertain();
        PlayerObject::updateTimeMod(speed, noEffects);
    }
};

class $modify(FBSimGuardStreak, HardStreak) {
    // Keeps the copy's wave trail from collecting points forever.
    void addPoint(cocos2d::CCPoint point) {
        if (sim::active()) return;
        HardStreak::addPoint(point);
    }
};
