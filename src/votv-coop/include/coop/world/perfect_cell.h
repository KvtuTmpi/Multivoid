// coop/world/perfect_cell.h -- Perfect Cell's visit, a mod event (Kam 12-10).
//
// The host's music radio plays a track whose name holds "Perfect Cell"; 19 s into it the radio blows up (a small
// explosion, the host's, mirrored by explosion_sync) and Cell comes down outside the signal room's window
// (newbaseWindow_2), stares in and speaks for about a minute (Kam's own recorded speech: the Goku take when any player
// wears a Goku skin), laughs, then spends five minutes as a nuisance: he lands and walks round to the front door, batters it
// open and chases the nearest player inside, light hits of about 10 and now and then a knock-down shove of about 28,
// never taking anyone below 30% health. A player's hit makes him flinch (who can hurt him: below). Then he laughs,
// leaves by the door and flies off. The event music (the theme's 0:20-3:11 loop) plays world-wide from the blast on every peer
// through hero_voice's own output, which the pause menu cannot touch, and lib_C::setEvent holds the game's event
// state (no pause, no save, the generic threat music muted) on every peer for as long as he is here.
// The host runs him: every peer shows its own copy (a SkeletalMeshActor wearing SK_PerfectCell from the
// perfect_cell pak, one AnimSequence at a time) placed by the host's CellEvent cues.
// Kam 12-10 (2): once per in-game WEEK (day / 7), from any radio -- a client's own radio asks the host
// (kCellOpRadioReq), which keeps the rule and blows that radio up. He hovers outside the main 3-pane window
// (newbaseWindow_2). Through the broken door he WALKS on the floor, very slowly (A_Cell_Walk at 0.4, 64 cm/s), any
// closed door in his way broken open, with a ki aura on him the whole time he is inside (ki_fx::KiAura, every peer).
// His hits are non-lethal (the 30% floor) except on a Goku not in Super Saiyan whose near-death save is still there
// today, whom he hits at full force so the save turns him; a Super Saiyan Goku takes exactly 40% less damage and 70%
// less force from him (the 1/50 Super Saiyan cut skipped for his hits; goku_quirks::CellHitScope). Only a Super
// Saiyan Goku hurts him (50 full fist punches); anyone else's hit makes him laugh. Kam 12-10 22:58Z: after the
// speech he lands (FloatDown) in front of the window and walks on the ground (the 0.4 walk, aura on) to the door. Beaten: the knockback, the Super
// Saiyan burst, gone; 5000 points to the shared balance, a line on every peer, the music fades. Scale 1.0 (the mesh
// is his native 230 cm).
// Testing: VOTVCOOP_CELL_TEST=1 on the host starts him 5 s after the world loads, no radio needed.
// Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct CellEventPayload;
}  // namespace coop::net

namespace coop::perfect_cell {

void Install(coop::net::Session* session);   // session start: the attack watch
void Tick();                                 // every frame of a session, both roles
// CellEvent from the wire: on a client the host's cue; on the host a client's request (kCellOpHit, kCellOpRadioReq).
void OnCue(const coop::net::CellEventPayload& p, uint8_t senderSlot);
void QueueConnectBroadcastForSlot(int slot); // HOST: a joiner is told of a visit in progress
void OnDisconnect();                         // the copy, the music and the event state go
// For hero_chatter: a visit is on here, and he has begun to leave (laughing, out of the door, flying off).
bool Active();
bool Leaving();

}  // namespace coop::perfect_cell
