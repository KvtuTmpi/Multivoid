// coop/world/vegeta_drop.h -- Vegeta's food drop for Goku every 5 days, a mod event (Kam 12-11).
//
// Every 5 in-game days at lunch (Kam 12-11 "1200 (Lunch) each 5 days": the day gap from the last visit, kept per save
// in its own file beside perfect_cell's), from 12:00 to 13:59, while a player wearing a Goku skin (goku_kakarot_*) is
// alive anywhere in the session, Vegeta flies in from the sky 300 m out (FlyLoop), comes down beside the drone bay
// (droneSellLocation, the pad the drone's orders land on; FloatDown), stands with the box and WAITS (Kam 12-11):
// "KAKAROT! GET OUT HERE!" (VEG_WAIT 1), then about one line every 7 s of VEG_WAIT 2-18 (odd ones shouted at the Goku
// or the base with Taunt, even ones muttered; lines skipped to keep the time), facing the nearest Goku. A non-Goku
// player within 5 m while he waits gets a meet, once per player per visit, never over a line in progress, the wait's
// clock paused while it runs: Jack / Miku / Link their scene with him (VEG_MEET_JACK / _MIKU / _LINK, their lines at
// their own body, "Jack: ..." subtitles), anyone else one VEG_MEET_ANY line of his. A Goku within 4 m of him ends the
// wait (a meet after its current line) and the visit's
// talk runs as below, the box a soft lob to him. Nobody in ~2 min: VEG_WAIT 19 and the box thrown hard (the cap) at the
// pad, then 20: he turns, charges (ki_fx aura) and fires a ki ball (a bare copy carrying ki_fx's aura, Goku's burst
// clip) into the ground 30-60 m away from the base (never within 25 m of a player, 35 m of the pad, 40 m of the main
// building; else the look alone), where explosion_C goes off (perfect_cell's native spawn in the explosion lane's
// scope, so every peer gets it; damage and force only when no player is within 25 m at the impact), and he flies off.
// The blast's consequences (Kam 12-11): it is aimed at the rock face out past the front lot's fence (level traces
// from the landing spot, straight away from the base, a cliff/rock mesh or rising landscape, taken low on the face;
// else the old ground pick); at the impact the host raises the base alarm for 15 s (alarm_sync carries it) and every
// peer draws coop/world/ki_crater's crater and its one game day of smoke (kVegOpCrater, also sent at a world load and
// to a joiner; a real visit's crater is kept in the week file as 'C' and drawn again after a reload).
// The talk (a Goku came): he throws a cardboard box of food at the Goku (Hand; the box, the food and the note
// are host props, spawned through the gamemode's own spawnPropThroughGamemode as the starter suitcase is, so prop sync
// carries them, and the box flies on prop_drive_host's stream) and talks:
//   - the box: 3 mains and 2 sides of Chi-Chi's cooking (VotV's nearest rows) and her note (the game's paper sheet with
//     one of 12 Cell Saga notes as its page: the first visit's fixed, then no repeats until all were sent, kept per
//     save). A soft lob aimed short of the Goku who came (the per-visit force, faster each visit, is kept in the code);
//     the box's impact resistance is raised while it flies so it lands whole;
//   - the radar: his copy carries the game's comp_radarPoint_C on every peer, so the base radar shows him coming and
//     going; on the host it is `important`, which raises the game's own radar alarm (alarm_sync carries it);
//   - the first visit ever in a save: VEG_FIRST, his talk with Goku (11 lines, Vegeta and Goku in turn; the box goes
//     down on his line 5);
//   - later visits: one VEG_DROP line of his (1-8, no repeats until all were used, kept per save), and about half the
//     time a Goku reply (9-11) from the Goku player's own body.
// Then ~3 s, FloatUp and he flies off and is gone. Non-hostile, no collision with anyone.
// The lines are hero_chatter's chatter.tsv rows (scene VEG_FIRST / VEG_DROP, role VEGETA / GOKU) and their clips,
// so the next Fish export flows through tools/chatter_clips.py unchanged: a VEGETA line plays at his copy
// (hero_voice::ChatPlayAt), a GOKU line at that player's body (ChatPlay). With no row or no clip a line is a subtitle
// alone ("Vegeta: ..." in chat within 30 m) from the script built in here, timed by its length.
// The host runs him: every peer shows its own copy (a SkeletalMeshActor wearing SK_Vegeta from the vegeta pak, one
// AnimSequence at a time) placed by the host's VegetaEvent cues; a joiner mid-visit is sent the start and the pose.
// The [player] vegeta_drops row (default on, read on the host) turns him off.
// Testing: VOTVCOOP_VEGETA_TEST=1 on the host starts a visit once per world load as soon as a Goku is in the session,
// whatever the week, the hour or the row (=2: the later-visit scene; =3: nobody counts as coming, a 20 s wait, then the
// throw and the blast). A test visit writes nothing to disk.
// The substitute (Kam 12-11): his second visit of a save (the day-10 lunch) Vegeta does not come; Piccolo (Cell Saga)
// and Krillin fly in instead and run the same visit with two copies (SK_Piccolo / SK_Krillin from the pk pak, Krillin
// beside Piccolo): PK_ARRIVE 1-3 called over the wait (heard map-wide, as his late yells are), the meets (PK_MEET_JACK
// / _MIKU / _LINK / _ANY, same rules, a meet running when a Goku comes is said out, then the Goku talk), a Goku within
// 4 m: PK_SUB_GOKU_D10 (24 lines, GOKU at that Goku's body, Krillin hands the box over on line 2), else after the wait
// PK_SUB_DELIVERY 1-6 (the box left on line 4) and they fly off. No VEG_EDGE lines, no throw, no blast. Each PK scene
// is said once per save (coop::story_once). It rides StoryEvent (kStoryEventPk). Vegeta's visit count is not moved by
// it (his day-15 visit is his 2nd), the week file keeps 'p1' once it came, and the day gap counts from it.
// VOTVCOOP_PK_TEST=1 on the host: the PK visit ~20 s after each world load, with or without a Goku (writes nothing).
// Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct VegetaEventPayload;
struct StoryEventPayload;
}  // namespace coop::net

namespace coop::vegeta_drop {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
// From the wire: on a client the host's cue; on the host a client's request (kVegOpHit), `senderSlot` its slot.
void OnCue(const coop::net::VegetaEventPayload& p, uint8_t senderSlot);
// CLIENT: the host's cue of the Piccolo + Krillin visit (StoryEvent, kStoryEventPk).
void OnStoryCue(const coop::net::StoryEventPayload& p);
// Every peer, its own player's swing (perfect_cell's attack watch passes it on): within reach of his copy, a hit.
void OnLocalSwing(void* player);
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();
// HOST: perfect_cell's StartDie, a Super Saiyan Goku (peer slot `gokuSlot`) beat Cell before game day 100, where he
// fell (x, y, z): the Cell secret (Kam 12-11) -- once his event is over and the story priority clear for ~3 s, that
// Goku (else the nearest) says CELL_SECRET 1+2 (the save's first) or 3+4, then Jack / Miku / Link in the session each
// answer once (CELL_SECRET_REPLY 1 / 2 / 3), every line at its speaker's body on every peer (kVegOpSecret).
void OnCellBeaten(int gokuSlot, float x, float y, float z);

}  // namespace coop::vegeta_drop
