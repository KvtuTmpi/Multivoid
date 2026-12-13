// coop/world/ls_entity.h -- LIGHT SWITCH ("LS"), a serious horror menace (Kam 12-13, Update 8).
//
// The box (host): from in-game day 10, a box the game neither locks nor breaks (prop_container_suitcase_C) is placed in
// the room behind the game's own basement fake wall (prop_basementSecretWall_C), beside the existing note there. It
// holds 5000 points of small, safe valuables (3 gold ingots + a gravity gun; nothing radioactive, nothing too big) and
// a sheet of paper (prop_notebook_paper_C) with her warning. If it is broken anyway, no second one comes: the loss arms
// her and a battery left where it stood cures her. The host reads the box's contents every few seconds: a valuable gone ARMS her; selling one of them
// (lib_C::sellObject on the host, which the coin gun's arbiter and the drone's sell location both run) while armed
// TRIGGERS her. ANY battery (a row naming "batt") put into the crate CURES her for good.
// The trigger: ls.lament1 plays for everyone; when it ends the base power is cut by the game's own blackout
// (powerControl_C::solar, the panel lane carries it), ls.lullaby1 plays and the cycle starts (tonight is night 1).
// She stands beside her crate, staring, until a player comes near or the power is back on.
// Sanity (each peer its own player's, the value before kept and gone back to): her power cut holds it at 0 with the
// game's heartbeat (/Game/audio/effects/heartbeat1) until the breakers are on again, then it returns over ~15 s; each
// appearance drops it sharply for a player near her or with her in sight, and it returns over ~45 s once she leaves.
// Nights (20:00-06:00 only), escalating night 1 -> 7: she flips the base's light switches (lightswitch use(), the switch
// lane), screams (ls.scream1-4), whispers and breathes close by, most often just behind a player (ls.whisper1-9, ls.breath1-2),
// plays the game's own sounds with nothing behind them (doors, a switch's click, knocks, the fridge, things dropped,
// footsteps walking up behind a player; mostly these on the early nights), pushes props over
// (a RadialForce burst, props are host-owned), opens doors (door doorOpen, the door lane), switches the base PC off
// (laptop power toggle + ls.pc1-3). When she darkens a room she sometimes stands in it as an apparition (Stare clip),
// staring at the nearest player, an occasional scream; she vanishes when a player comes within kVanishNearCm.
// Opacity: night 1 ~20% visible, rising to solid on night 7 (her material's `opacity`, a dithered mask).
// Light weakness: a lit room (the group she darkened back on) or a player's flashlight cone on her for 5 s running makes
// her vanish; a flashlight on her drains its own battery hard meanwhile (each peer its own player's; a client reports
// the light to the host on VegetaEvent kVegOpLsLit).
// Night 7 (no battery in the crate yet): the power is cut again, ls.day7_start plays base-wide and she chases the nearest
// player, ls.day7_1-4 shuffled back to back (no take twice running; scream1-4 when those are missing) until she catches
// someone: that character passes out (mainPlayer ragdollMode(passOut)), not death. Then the cycle starts again the next
// night (a week without an attack).
// The game's event state (votv_lib::SetEvent) is on while her copy stands on a peer, and cleared before it goes.
// Host-authoritative; every peer shows its own copy (ls.pak SK_LS) from StoryEvent cues (kStoryEventLs), plays the sounds
// (hero_voice world clips ls.*.wav beside the paks) and its own player's effects. Per save (<mod data dir>\ls_state.txt):
// the crate, its valuables, armed, the cycle's first night, the last attack, cured.
// Testing (host): VOTVCOOP_LS_TEST=1 places the box 20 s after a world loads whatever the day, and selling one of its
// valuables wakes her even before the box was robbed (taking never wakes her, only a sale). VOTVCOOP_LS_NIGHT=<1..7> starts her cycle at that night and lets her act at any hour.
// Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
struct VegetaEventPayload;
}  // namespace coop::net

namespace coop::ls_entity {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);    // CLIENT: the host's StoryEvent kStoryEventLs
// HOST: a client's VegetaEvent kVegOpLsLit, its own flashlight on her (`senderSlot` its peer slot, 0xFF unknown).
void OnLitRequest(const coop::net::VegetaEventPayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a manifestation in progress
void OnDisconnect();
bool Active();                                // a manifestation (her copy) is up on this peer

}  // namespace coop::ls_entity
