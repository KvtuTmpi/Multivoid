// coop/world/teto_visit.h -- Kasane Teto visits Miku, a mod event (Kam 12-12), the DBZ visits' shape.
//
// The window: game days in blocks of kWindowDays; one visit per block, on a night of it -- each night of the block the
// host rolls once (the chance rising night by night, 100% on the block's last night) for an hour in 21:00-23:59, and
// she comes then when a player is at the base and no other story event runs (else asked again the next hour). The
// block she came in is kept per save in <mod data dir>\teto_visit.txt.
// The visit: she stands at the base's FRONT DOOR (outside, beside the door path) with a loaf of bread in her hand and
// calls TETO_CALLOUT (a line at random, never the same twice running) loud enough to be heard base-wide, again every
// 40-60 s while she waits, facing the door (or the nearest player within 8 m).
//   - A player wearing Miku (hatsune_miku*) comes within ~4 m: TETO_ARRIVE, TETO_VISIT and TETO_ARGUE (Teto at her
//     copy, Miku's lines at that Miku's body), the bread handed over (a real host prop at Miku's feet), TETO_DUET (King
//     Kai's aside placed at her copy), then Miku's own song (the skin's <skin>.song1.wav, else hatsune_miku_diva01's)
//     played once through at the pair, then TETO_BYE, and she runs off (away from the nearest player, ~14 m/s) and
//     shrinks to nothing in a warp poof within ~2 s.
//   - Anyone else comes within ~4 m first: one TETO_HELLO_OTHER line (once per player per visit), and she waits on.
//   - No Miku in the session for 90 s, or nobody Miku came in 8 min: TETO_NOTE 1, the bread set down at the door (a
//     real host prop), TETO_NOTE 2-3, and she runs off the same way.
// Her lines are hero_chatter's chatter.tsv rows (TETO_* scenes, roles TETO / MIKU / KAI; KindOf keeps them out of its
// own picks), so the Fish exports flow through tools/chatter_clips.py unchanged. Story priority (hero_voice::SetStory)
// while she is there.
// The host runs her: every peer shows its own copy (a SkeletalMeshActor wearing the kasane_teto_npc_v01 pak mesh, fit
// onto the anthro-kerfur skeleton like a hero skin, so the game's own kerfurOmegaV1 idle / walk / pat / givePaper clips
// drive her) placed by the host's StoryEvent cues (event kStoryEventTeto); a joiner mid-visit is sent the start and
// the pose. Her bread is the game's fruitbatch1_bread mesh on her right hand bone.
// Testing: VOTVCOOP_TETO_TEST=1 on the host starts a visit 20 s after a world loads (once per load), whatever the day,
// the hour, the roll or who is home (=2: the no-Miku path at once, no 90 s grace). A test visit writes nothing.
// Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
}  // namespace coop::net

namespace coop::teto_visit {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);   // a client: the host's cue (event kStoryEventTeto)
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();
bool Singing();                               // the duet or its song is on (both roles): Miku's PoPiPo run waits

}  // namespace coop::teto_visit
