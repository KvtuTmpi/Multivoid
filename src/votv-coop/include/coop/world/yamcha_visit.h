// coop/world/yamcha_visit.h -- Yamcha flies in at night to see Goku, a mod event (Kam 12-12 Update 7), Teto's shape.
//
// The window: game days in blocks (days 0-9, then 10-18, 19-27, ... nine nights each); one visit per block, on a night
// of it -- each night the host rolls once (the chance rising night by night, 100% on the block's last night) for an
// hour in 21:00-23:59, and he comes then when a player is at the base and no other story event runs (else asked again
// the next hour). The block he came in and the next of his four talks are kept per save in
// <mod data dir>\yamcha_visit.txt.
// The visit: everyone asleep is woken (the gamemode's own wakeup(), on every peer, as he comes and at each call). He
// flies in (FlyLoop, FloatDown, Land) to the base's FRONT DOOR with a bottle in his right hand and calls YAM_CALL loud,
// base-wide, again every 40-60 s, and mutters YAM_WAIT every 40-70 s.
//   - A player not wearing Goku comes within ~4 m first: that hero's line, then Yamcha's answer --
//       a Goku (goku_kakarot_*) in the session and inside the base:  YD_<HERO>_GET, YAM_R_GET; he sits and waits
//       a Goku in the session, away from the base:                    YD_<HERO>_OUT, YAM_R_OUT; he sits and waits
//       no Goku in the session:                                       YD_<HERO>_NONE, YAM_R_NONE; he flies off
//     HERO is JACK for bl2_handsomejack_*, MIKU for hatsune_miku*; any other skin says no line of its own and Yamcha's
//     YAM_R_* answer plays alone.
//   - A Goku comes within ~4 m (any time he waits): the save's next YAM_TALK_n (1-4, cycling; GOKU lines at that
//     Goku's body), YAM_BYE, and he flies off.
//   - Nobody came in 10 min, or no Goku came in 10 min after the answer: YAM_GIVEUP, and he flies off.
// His lines are hero_chatter's chatter.tsv rows (YAM_* / YD_* scenes, roles YAMCHA / GOKU / JACK / MIKU). Story
// priority (hero_voice::SetStory) while he is there.
// The host runs him: every peer shows its own copy (a SkeletalMeshActor wearing the yamcha pak's SK_Yamcha, his own
// skeleton and A_Yamcha_* clips) placed by the host's StoryEvent cues (event kStoryEventYamcha); a joiner mid-visit is
// sent the start and the pose. His bottle is the pak's SM_YamchaBottle on AttachPoint_r.
// Testing: VOTVCOOP_YAMCHA_TEST=1|2|3 on the host starts a visit 20 s after a world loads (once per load), whatever the
// day, the hour, the roll or who is home, and forces the door's branch: 1 GET, 2 OUT, 3 NONE (the 10 min waits 90 s).
// A test visit writes nothing. Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
}  // namespace coop::net

namespace coop::yamcha_visit {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);   // a client: the host's cue (event kStoryEventYamcha)
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();

}  // namespace coop::yamcha_visit
