// coop/world/flight23_entity.h -- Flight23, a hostile night entity (Kam 12-12/12-13): "Make this a Entitiy that will
// come for you, dancing and Hit you for half health and vanish.. he will Break doors down and play a song ill provide
// on loop when hes close" + "EVENT So it wakes you up and normal event stuff.. Kaboom sound when he hits you to
// ragdoll.. Sleep.Phonk on loop when hes chasing. when he hits you he vanishes... starts out fast walking then slowly
// starts SPRINTING".
//
// When (host): at night (21:00-23:59) from game day 3, one roll per night at a 1 in 6 chance; he comes at the rolled
// hour when no other story event runs (Perfect Cell, Buu, Vegeta/PK, Teto, Yamcha, a Jack call, a hero_voice story).
// The visit: he appears out of every player's sight 60-80 m from a player, on the NavMesh, and every sleeper is woken
// (the gamemode's own wakeup(), on every peer) and the game's event state is on (lib_C::setEvent on his copy). He
// dances (flight23.pak's A_Flight23_Dance, faster as he speeds up) after the nearest living player along an engine_nav
// path: a fast walk (kSpeedStart) rising over kRampMs to a sprint (kSpeedEnd), past a player's run. A closed door
// within reach is broken open the way the game's murderKerfur does (the door's own addDamage + doorOpen; the mod's door
// lane carries it). On reaching his target (~120 cm) he hits once: the game's punch (the ragdoll knock-down) for HALF
// the victim's own max health, run on the victim's machine (player_hit, kPlayerHitCueHalfMax), a Kaboom at the victim
// on every peer, and he vanishes in a warp poof. He cannot be harmed; after kGiveUpMs without a hit he poofs away.
// Perfect Cell or Majin Buu coming ends him at once (they beat everything).
// His song: Kam's "Sleep Phonk", flight23.sleeploop1.wav beside the paks (LogicMods\multivoid), looped at him on every
// peer from the hero_voice world channel kSongChannel, heard from ~30 m and full at ~10 m; the Kaboom is
// flight23.punch1.wav (hero_voice world clips; the folder is listed once a session).
// Every peer shows its own copy (a SkeletalMeshActor wearing flight23.pak's SK_Flight23, no collision) placed by the
// host's StoryEvent cues (event kStoryEventFlight23); a joiner mid-visit is sent the start and the pose.
// Testing: VOTVCOOP_FLIGHT23_TEST=1 on the host brings him 20 s after a world loads (once per load), whatever the day,
// hour or roll. Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
}  // namespace coop::net

namespace coop::flight23_entity {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);   // a client: the host's cue (event kStoryEventFlight23)
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();

}  // namespace coop::flight23_entity
