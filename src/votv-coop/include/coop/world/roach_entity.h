// coop/world/roach_entity.h -- the BIG ROACH, a hostile visitor (Kam 12-13, Update 8): "Like Buu but actually is a
// Natural Consequence for being dirty with too much food rotting."
//
// When (host): the dirt brings him, never a clock or a plain roll. Every kPollMs the host measures the base's mess --
// spoiled food lying in the world near the base (ue_wrap::food isSpoiled; a food on its last freshness stage counts
// half) and the game's own small roaches (cockroachMaster_C's roaches array, roach_sync::LiveCount) -- into a dirt
// score, and logs it. Under kDirtMin he never comes; above it each check rolls a chance that grows with the score, at
// most once per in-game day or night (a 12 h half), and never while another story event runs. After he DIES he cannot
// come for kDeathLockDays game days (kept per save in <mod data dir>\roach_days.txt with the last half he came in);
// leaving gets no lockout.
// The visit: he appears OUTSIDE the base on the NavMesh (out of sight when it can), roach.appear1 plays for everyone,
// and the game's event state is on (lib_C::setEvent(true) on his copy, the game's own event music) until he leaves or
// dies. Outside he crawls round the base looking for a way in (a NavMesh path to the lobby through an OPEN door; a
// closed door or wall straight ahead is no way); with none in kSeekMs he crawls off and fades. Seeing a player he
// barks (roach.bark1-3) and chases; in reach he bites (roach.attack1/2) for a tenth of that player's own max health
// every kBiteEveryMs, never a kill (player_hit kPlayerHitCueTenthMax). Inside he goes for the food (prop_food_C and
// its children, majin_buu's walk) and eats it (roach.eat1, the food destroyed by the host, prop sync carries it), and
// the floors he crawls over get the game's own grime decals (grime_poo / grime_dusty / grime_oil), made by the host and
// shared through spill_sync so they clean as any spill does.
// Hits: HP kHp in crowbar swings -- any player's swing within reach (perfect_cell's shared attack() watch; a Super
// Saiyan's counts 2), a Goku's ki (scare_fights' ki hooks, clamped), a Miku Beam on the line (HostBeam, per 0.5 s by
// its power). Each hit plays roach.hurt1-4. A client's blow is a request (VegetaEvent kVegOpRoachHit); the host holds
// the HP. At zero: roach.death1, he bursts -- the game's gore clumps (prop_garbageClump_flesh_C, which land as gore
// piles the broom and the trash pick clean), blood and poo grime, and lots of the game's small roaches (addRoach) --
// and his body goes, the event ends.
// Size (Kam: "Biggest he can get to be able to fit into the base doors"): the host measures the base's doors (door_C
// bounds near the base) and scales him so his width and height just fit the narrowest one with a margin; logged.
// Every peer shows its own copy (a SkeletalMeshActor wearing roach.pak's SK_Roach, his own walk A_Roach_Walk at a rate
// that follows his speed, no collision) placed by the host's StoryEvent cues (kStoryEventRoach); a joiner mid-visit is
// sent the start and the pose. His sounds are hero_voice world clips roach.*.wav beside the paks (LogicMods\multivoid).
// Testing: VOTVCOOP_ROACH_TEST=1 on the host brings him 20 s after a world loads (once per load), whatever the dirt,
// the hour or the lockout. Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
struct VegetaEventPayload;
}  // namespace coop::net

namespace ue_wrap {
struct FVector;
}

namespace coop::roach_entity {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);   // a client: the host's cue (event kStoryEventRoach)
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();

// The local player's swing (perfect_cell's attack() post watch, every peer).
void OnLocalSwing(void* player);
// The local Goku's ki (scare_fights' OnLocalKiHit / OnLocalKiBeam): `damage` in punches.
void OnLocalKiHit(float x, float y, float z, float radiusCm, float damage);
void OnLocalKiBeam(float ax, float ay, float az, float bx, float by, float bz, float radiusCm, float damage);
// HOST: a Miku Beam from `eye` to `end` at `power` (0..1), every beam tick (miku_beam BeamWorld).
void HostBeam(const ue_wrap::FVector& eye, const ue_wrap::FVector& end, float power);
// HOST: a client's blow (VegetaEvent kVegOpRoachHit).
void OnHitRequest(const coop::net::VegetaEventPayload& p, uint8_t senderSlot);

}  // namespace coop::roach_entity
