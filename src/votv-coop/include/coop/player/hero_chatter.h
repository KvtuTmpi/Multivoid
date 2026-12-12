// coop/player/hero_chatter.h -- the heroes talk to each other now and then, L4D2 style (Kam 12-10).
//
// The lines are loose clips shipped in LogicMods\multivoid\chatter: chatter.tsv (scene, order, role, file, duration_ms,
// text), the chat_<scene>_<order>.wav files it names, missing.tsv (lines with no take yet, read only for who is in a
// scene) and roles.tsv (role -> the skin name prefix that wears it). The host alone decides: every ~8 s it looks at the
// players' heroes and where they stand, and starts at most one conversation world-wide at a time:
//   - banter: a scene whose heroes are all present, within 15 m of each other, alive and out of combat (no damage in
//     the last 10 s); per hero 90 s, and 9-13 min between two casual scenes (banter, group, a solo's idle line);
//   - situations: the night falling, a signal caught, rain starting, Perfect Cell arriving and leaving -- one line of
//     that scene by a hero who is present; a player under 25% health with a hero within 15 m, and a creature gone
//     within 15 m of a player (a kill witnessed) -- one line by a nearby hero;
//   - solos (<ROLE>_SOLO): a hero alone (no player within 15 m) says line 1 after 10-20 min, line 2 at nightfall when
//     no night scene line fits, line 3 after a kill nobody else saw, line 4 when hurt below 25% alone.
// Each line is sent as a HeroChat cue (scene, order, speaker slot); every peer plays it through hero_voice's chatter
// path at the speaker's body (silent at 30 m) and shows "<Hero>: <text>" as a passing chat line when within 30 m.
// Once per save (Kam 12-11): every scene (a solo line by line) plays once for good on that save -- kept on the host
// in <mod data dir>\hero_chatter_played.txt keyed by save slot -- and when all are spent the heroes stay quiet. No
// scene starts within 5 min of the last one's end. Clients only play the host's cues (OnCue), never pick their own.
// The next line starts after the clip's duration + 0.4 s; a line whose speaker left, or that has no clip, is skipped;
// a speaker's death ends the conversation. VOTVCOOP_CHATTER_TEST=1 on the host makes every cooldown 10x shorter.
// The [player] hero_chatter row turns it off (on the host: nobody talks; on a client: nothing is heard). Game thread.

#pragma once

#include <cstdint>
#include <string>

namespace coop::net {
class Session;
struct HeroChatPayload;
}  // namespace coop::net

namespace coop::hero_chatter {

void SetSession(coop::net::Session* s);               // session start
void Tick();                                          // every frame of a session, both roles
void OnCue(const coop::net::HeroChatPayload& p);      // a client: the host's line from the wire

// A world event's scripted line from the same chatter.tsv (vegeta_drop's VEG_FIRST / VEG_DROP; KindOf keeps those
// scenes out of every pick of the host's own). `role` the row's role (VEGETA, GOKU), `text` the subtitle, `path` the
// clip beside chatter.tsv and `durMs` the row's length; `hasClip` when that file is on disk. False when this peer's
// chatter.tsv has no such row. The table is read on the first call when Tick has not read it yet. Game thread.
struct EventLine {
    std::string role, file, text;
    std::wstring path;
    int durMs = 0;
    bool hasClip = false;
};
bool FindEventLine(const std::string& scene, int order, EventLine& out);

// For story_reactions (EV_* scenes, Kam 12-12; KindOf keeps them out of every pick here). HOST only, false elsewhere.
// Busy: a chatter scene runs (its lines, up to the last one's end). HostHero: peer slot `slot` is live in the world
// and wears a hero role (GOKU, MIKU, JACK, LINK) -- that role and where the body stood at the last 1 s read. Game thread.
bool Busy();
bool HostHero(int slot, std::string& role, float& x, float& y, float& z);

}  // namespace coop::hero_chatter
