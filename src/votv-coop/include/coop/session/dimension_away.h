// coop/session/dimension_away.h -- a peer in another dimension stays in the session.
//
// VotV sends a player to a sub-level with the game's own lib_C::loadLevel: the backrooms (sl_backroomsObsolete, and
// untitled_untitled / untitled_219 from the same clip-through check), sl_woid (insomniac_C), sl_poopDim
// (prop_biotoilet_C), sl_place (prop_shake_C, wellTp_C), sl_goop (puddle_C), sl_alexpdim (skullzone_C), and whatever
// a level-placed trigger_openLevel_C names. Each is a full map load: a new UWorld built from the live save object.
// Before this module a CLIENT taking one was ended by the reaper's RAM-balloon guard ("left gameplay to the menu")
// a few seconds after it arrived, having broadcast its old world's teardown on the way.
//
// The rule, decided by DESTINATION NAME against the home map's name (never by the world kind: untitled_219 and
// untitled_untitled classify as gameplay):
//
//   CLIENT  Home --loadLevel(not home)--> Away --loadLevel(home) or the death return--> Returning --announce--> Home
//     * Away: its world-ready send gate to the host is closed (every world kind dropped at the send seam: intents,
//       props, plants, destroys, hits, voice), its receive drain drops the host's world kinds, the profile stream
//       pauses, the reaper, the gameplay lanes and the puppet drive stand down, the client-only refusals answer
//       "not a client session" so the dimension runs as single player, and its pose stream is a heartbeat of the
//       last home pose with kStateBitAway set.
//     * Before each travel the player's live record, vitals and last standing pose are written into the live save
//       object, since a client never saves and the next level is built from that object.
//     * Return: the home world's re-announce (the existing world-change path: purge, re-seed, ClientWorldReady)
//       re-opens the gate and the host runs the late-join connect replay. A death inside a dimension is revived in
//       place and sent home with the game's own loadLevel, landing at the start point.
//   HOST    a host's own non-menu travel ends the session at the decision (run_end_travel): it owns every
//           authoritative system and its world dying destroys them. Its handling of an away CLIENT: on the away
//           bit's rising edge its world-ready gate and the net-thread relay eligibility to the slot are withdrawn
//           and any snapshot to it is cancelled; the slot's next ClientWorldReady re-opens them and replays, outside
//           the re-announce budget.
//   EVERY PEER  hides an away peer's body, turns its collision off and marks its plate "(in another dimension)".
//
// No timeout is raised for an away peer: the connection lives on the net thread through the level load, the host
// sends it nothing that could back its queue up, and nothing at the application layer times a quiet slot out.

#pragma once

#include <cstdint>
#include <string>

namespace coop::net { class Session; struct PoseSnapshot; }

namespace coop::dimension_away {

enum class State : uint8_t { Home = 0, Away, Returning };

// ---- the client's own travel ----

// lib_C::loadLevel(level) authored on this machine (not by a puppet) while a client session runs: classify the
// destination and begin the away or the return. The travel itself runs. Called from the script gate's watch, inside
// the VM: only atomic stores here, the engine work is posted. Game thread.
void OnClientTravel(coop::net::Session& session, const std::wstring& level);

// The state, any thread. IsAway: Away or Returning (the home world is not in sync with the host). InDimension: Away
// only (the player stands in a dimension's world); on the game thread it is also false once the world is the home
// map, before the next Tick turns the state to Returning.
State Current();
bool IsAway();
bool InDimension();

// The reaper, the gameplay lanes and the puppet drive stand down: Away, or Returning while the world is not yet the
// home map. Game thread.
bool StandDown();

// The home map's short name, recorded at the announce; empty before. Game thread.
const std::wstring& HomeLevel();

// Per pump tick (client): the home name's late record, the heartbeat, a travel that never happened, an arrival home
// that passed no loadLevel. Game thread.
void Tick(coop::net::Session& session);

// The client announced ClientWorldReady: the home name is recorded, and a return completes (the send gate
// re-opens). Game thread.
void OnReAnnounced(coop::net::Session& session);

// The host's snapshot bracket completed on this client: the resync after a return is done. Game thread.
void OnSnapshotComplete();

// A death inside a dimension, revived in place: post the trip home (lib_C::loadLevel(home)) and owe the start point
// on arrival. False when not in a dimension. Game thread.
bool SendHomeAfterDeath();

// A reliable the client's drain dropped while away (counted for the return line). Game thread.
void NoteDroppedWhileAway();

// ---- every peer: the away bit of the others ----

// The latest pose of `slot`, as the puppet drive reads it: tracks the away bit; the host closes or keeps the slot's
// world-ready gate on its edges. Game thread.
void NotePeerPose(coop::net::Session& session, int slot, const coop::net::PoseSnapshot& pose);

// True while `slot`'s pose says it is in another dimension. Game thread.
bool PeerAway(int slot);

// Host: the slot's ClientWorldReady after an away -- true (once) when the gate was closed for an away, so the
// announce is the return's resync rather than a repeated join. Game thread.
bool HostTakeReturn(int slot);

// A slot's occupant left. Game thread.
void OnPeerGone(int slot);

// The session's start and end: everything back to Home. Game thread.
void OnSessionStart();
void OnSessionEnd();

}  // namespace coop::dimension_away
