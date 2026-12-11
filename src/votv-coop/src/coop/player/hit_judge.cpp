// coop/player/hit_judge.cpp -- see coop/player/hit_judge.h.

#include "coop/player/hit_judge.h"

#include "coop/player/hand_item.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"

#include "ue_wrap/core/trace.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/weapon_catalog.h"

#include <cmath>
#include <cstdint>
#include <string>

namespace coop::hit_judge {
namespace {

namespace E = ue_wrap::engine;
using ue_wrap::FVector;

float Dist(const FVector& a, const FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// An empty hand swings the player's own fist: better_holdItem_mainhand, finding no list_weapons row, sets armLength
// to 200 and weaponData to the StructConst {montage none, damage 10, reload 0.5, length 200, force 1000, attack true,
// no matEff} (capture_0102.txt, mainplayer_c.better_holditem_mainhand, its statements 78-79). No material multiplier,
// so the most it deals is its damage.
constexpr float kFistDamage = 10.f;
constexpr float kFistLength = 200.f;

// Goku's fist (coop/player/goku_quirks.cpp kDamageMul, kSsjMul): his swinger scales the empty hand's damage by 10, and
// Super Saiyan by 50 on top, before addDamage reads it; a held item is not scaled. The skin is the one the slot
// announced (player_handshake::SkinForSlot, as hero_voice reads it): goku_kakarot_skin01, goku_kakarot_ssj_01.
constexpr float kGokuDamageMul = 10.f;
constexpr float kGokuSsjMul    = 50.f;

// The fist of `slot`, with the cap its skin's own fist reaches.
ue_wrap::weapon_catalog::Swing FistSwing(int slot) {
    ue_wrap::weapon_catalog::Swing fist;
    fist.canSwing = true;
    fist.length = kFistLength;
    fist.maxDamage = kFistDamage;
    const std::string& skin = coop::player_handshake::SkinForSlot(slot);
    // Any Goku skin gets the Super Saiyan cap: the SSJ boost starts before its skin change reaches the host, and a cap
    // only bounds what his own swinger already scaled.
    if (skin.rfind("goku_kakarot", 0) == 0) fist.maxDamage *= kGokuDamageMul * kGokuSsjMul;
    return fist;
}

}  // namespace

float FacingCosine(const FVector& aim, const FVector& eye, const FVector& hitLoc) {
    const float dx = hitLoc.X - eye.X, dy = hitLoc.Y - eye.Y, dz = hitLoc.Z - eye.Z;
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len <= kFacingMinCm) return 1.f;
    return (aim.X * dx + aim.Y * dy + aim.Z * dz) / len;
}

bool JudgeHit(int slot, const FVector& eye, const FVector& aim, const FVector& hitLoc, void* target,
              float claimedDamage, float& outDamage, const char*& outReason) {
    outDamage = 0.f;
    ue_wrap::weapon_catalog::Swing swing;
    const std::wstring held = coop::hand_item::HeldItem(static_cast<uint8_t>(slot));
    if (held.empty()) {
        swing = FistSwing(slot);
    } else if (!ue_wrap::weapon_catalog::Lookup(held, swing)) {
        outReason = "weapon table unreadable";
        return false;
    }
    // A held item with no list_weapons row swings the fist too (better_holdItem_mainhand's StructConst for any item
    // the table does not name).
    if (!swing.canSwing && !held.empty()) swing = FistSwing(slot);
    if (!swing.canSwing) {
        outReason = "no swinging item";
        return false;
    }
    if (!(swing.length > 0.f)) {
        outReason = "no reach data";
        return false;
    }

    // Players are Pawns and so stand outside the {WorldStatic, WorldDynamic} set: a body between the eye and the point
    // is not cover. The puppet is the trace's world context and is ignored as its own actor.
    // Alive: the health the puppet's pose stream last carried is above 0 (Registry::LifeOf). MTA refuses a dead shooter
    // on its server's own death state
    // (reference/mtasa-blue/Server/mods/deathmatch/logic/packets/CBulletsyncPacket.cpp:165).
    const coop::players::PuppetLife life = coop::players::Registry::Get().LifeOf(static_cast<uint8_t>(slot));
    if (life == coop::players::PuppetLife::None) {
        outReason = "puppet unreadable";
        return false;
    }
    if (life == coop::players::PuppetLife::Dead) {
        outReason = "dead";
        return false;
    }
    void* puppet = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(slot))->GetActor();

    // Written so that a NaN fails.
    if (!(Dist(eye, hitLoc) <= swing.length + kReachSlackCm)) {
        outReason = "out of reach";
        return false;
    }
    // Source's melee refuses a struck target the swinger is not "sort of facing" by its aim vector
    // (reference/source-sdk-2013/src/game/shared/hl2mp/weapon_hl2mpbasebasebludgeon.cpp:298, :310-331); the host holds
    // the aim the puppet streamed and the claimed point, and bounds the one against the other in 3-D. Always on, with
    // the aim captured at the intent's arrival beside the eye.
    if (!(FacingCosine(aim, eye, hitLoc) >= kFacingCosine)) {
        outReason = "not facing";
        return false;
    }

    const uint8_t types[2] = {0, 1};   // WorldStatic, WorldDynamic
    ue_wrap::trace::Hit blocker;
    if (!ue_wrap::trace::LineHitForObjects(puppet, eye, hitLoc, types, 2, nullptr, 0, &blocker)) {
        outReason = "sight unreadable";
        return false;
    }
    // A block within kBlockedSlackCm of the point still reaches it: a hit point at a creature's feet sits in the floor.
    // Written so that a NaN blocks.
    if (blocker.blocked && blocker.actor != target &&
        !(Dist(eye, blocker.point) >= Dist(eye, hitLoc) - kBlockedSlackCm)) {
        outReason = "no sight";
        return false;
    }

    FVector at{};
    if (!E::TryGetActorLocation(target, at)) {
        outReason = "target unreadable";
        return false;
    }
    if (!(Dist(hitLoc, at) <= kTargetRadiusCm)) {
        outReason = "not on target";
        return false;
    }

    // A ceiling, not a recomputation: the host does not read the struck material (that needs a trace against the
    // creature's mesh, and the host's row holds the multipliers), so it bounds the claim by the item's most (damage
    // times its largest multiplier). Both precedents compute the damage on the authority: Source from the server's
    // weapon data (weapon_hl2mpbasebasebludgeon.cpp:149-165), MTA's bulletsync damage being only a backup
    // (CClientPlayer.cpp:260 fBackupDamage).
    outDamage = claimedDamage < swing.maxDamage ? claimedDamage : swing.maxDamage;
    outReason = nullptr;
    return true;
}

}  // namespace coop::hit_judge
