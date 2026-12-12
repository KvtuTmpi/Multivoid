// coop/world/story_reactions.h -- the heroes react out loud to VotV's scripted story events (Kam 12-12: "All heroes
// will need event lines so they react to whats happening"; Jack talks to himself and slowly reveals he is Timothy).
//
// The host watches the eventer's runEvent (the script-gate watch event_cue_sync and event_fire_sync already ride) and
// maps the row to its EV_<row> scene of chatter.tsv (Fish project UPDATE6: one standalone line per hero, roles GOKU,
// MIKU, JACK, LINK; LINK's an OoT grunt via link_oot/link_map.tsv). looker_0-1..looker_4-1 share EV_LOOKER,
// fallbody_0/1 EV_FALLBODY, fallcar_0 EV_FALLCAR. Who speaks: every live hero player within kBaseRangeCm of the base
// (a sky-wide event: every live hero anywhere), each their own role's line. Each scene plays once per save
// (story_once, key "ev_<row of the scene>"). A scene with no rows in chatter.tsv yet is logged once and skipped.
//
// THE JIGSAW RULE (Kam 12-12: "like Jigsaw puzzles where the hero lines dont interrupt eachother and dont play wrongly
// but can also be solo played or without other heroes"). Every later event-reaction scene follows it:
//   1. No overlap, ever. All EV_ lines go through ONE host queue. A line starts only after the previous one's clip has
//      ended (its chatter.tsv duration) plus a 0.6-1.0 s gap, and only while no hero chatter scene runs
//      (hero_chatter::Busy) and no story event owns the voices (hero_voice::StoryActive: Vegeta, Buu, Cell, PK). A line
//      held more than kMaxWaitMs past its due time drops the rest of that event's lines (never played late).
//   2. Any subset works. Every EV_ line is standalone and never answers another hero, so one, some or all heroes play
//      correctly; the order is random among the heroes present; nobody speaks twice per event.
//   3. Each hero speaks only their own role's line.
//   4. Nothing plays wrongly. A speaker who died, left or changed skin by their turn is skipped. A second event that
//      fires while one plays queues behind it (never interleaved), under the same wait limit.
//   5. Clients play what the host sends, when it sends it: the host decides the sequence and the timing and sends each
//      line as it starts (a HeroChat cue whose scene is "EV#<scene index>"), so every peer hears the same order.
// While the queue holds anything, hero_chatter starts no scene of its own (it asks Busy). The lines play through
// hero_voice's aside path (ChatPlayAside, kGain, like majin_buu's BUU_REACT): quieter, and they never take the story
// priority. The [player] hero_chatter row turns them off like the rest of the chatter.
// Test: the F1 dev menu's event fire reaches the same watch; VOTVCOOP_EV_TEST=<row or EV_ scene> on the host fires
// that reaction 20 s after a world is in, without reading or spending the save's once-memory. Game thread.
#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct HeroChatPayload;
}  // namespace coop::net

namespace coop::story_reactions {

void Install(coop::net::Session* s);              // the install fanout, every pump tick: the session and the watch
void Tick();                                      // every frame of a session, both roles (the host's queue)
bool IsCue(const coop::net::HeroChatPayload& p);  // a HeroChat cue of ours ("EV#..."), any role
void OnCue(const coop::net::HeroChatPayload& p);  // a client: the host's EV_ line from the wire
bool Busy();                                      // HOST: a reaction is queued or its last line still sounds

}  // namespace coop::story_reactions
