// coop/world/majin_buu.h -- Majin Buu's visit, a mod event (Kam 12-11): Fat Buu comes to eat the base's food.
//
// Random: each game day the host rolls once (a small chance, kept from the 3 days after his last visit), and on a hit
// he comes at a daytime hour of that day, while the base holds food and no other story event (Perfect Cell, Vegeta,
// the Cell secret) runs. He flies down outside the signal room's main window as Cell does (FloatDown, hover) and says
// BUU_ARRIVE 1-4 there. While he speaks, every other hero in the session (Jack, Miku, Link, a second Goku) mutters one
// random BUU_REACT line of theirs at about half volume, at their own body (a story aside, so the story priority does
// not mute it). With a Goku in the session, the Goku nearest to him does NOT react: once BUU_ARRIVE has ended, BUU_GOKU
// 1-10 runs (Buu at his copy, Goku and King Kai -- telepathy -- at that Goku's body), one line at a time, so no
// speaker ever says two lines at once. Then he laughs, lands, walks round to the front door, pushes it open, and goes
// in: he finds every food prop (prop_food_C and its children) on the base's ground floor and eats them one by one,
// nearest first -- PickUp, the food gone (the host's own destroy, which prop sync carries to every peer), a chew
// (Sk4Loop2), a BUU_EAT line now and then. A player in his way is shoved aside (perfect_cell's punch, zero damage,
// BUU_PUSH). No food left (or 4 minutes inside, or Perfect Cell came): BUU_LEAVE 1-2, out through the door, and he
// flies off. Non-hostile: no damage to anyone or anything but the food (and the door he pushes open).
// The lines are hero_chatter's chatter.tsv rows (scenes BUU_*, roles BUU / GOKU / KAI / JACK / MIKU / LINK) and their
// clips; a row missing here falls back to the script built in (a subtitle alone). hero_chatter keeps BUU_* out of its
// own picks.
// The host runs him: every peer shows its own copy (a SkeletalMeshActor wearing SK_Buu from the buu pak, one
// AnimSequence at a time) placed by the host's StoryEvent cues (event kStoryEventBuu); a joiner mid-visit is sent the
// start and the pose. His last visit's game day is kept per save in <mod data dir>\majin_buu_days.txt.
// Testing: VOTVCOOP_BUU_TEST=1 on the host starts a visit 20 s after a world loads (once per load), whatever the day,
// the hour, the roll or the food; a test visit writes nothing to disk.
// Game thread.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct StoryEventPayload;
}  // namespace coop::net

namespace coop::majin_buu {

void Install(coop::net::Session* session);    // session start
void Tick();                                  // every frame of a session, both roles
void OnCue(const coop::net::StoryEventPayload& p);   // a client: the host's cue (event kStoryEventBuu)
void QueueConnectBroadcastForSlot(int slot);  // HOST: a joiner is told of a visit in progress
void OnDisconnect();                          // the copy and the visit go
bool Active();

}  // namespace coop::majin_buu
