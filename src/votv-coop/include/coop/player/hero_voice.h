// coop/player/hero_voice.h -- a hero skin's own voice clip when its wearer is hurt, dies or jumps.
// The wearer's own peer reads the edges from its own pose (a health drop, health reaching zero, the in-air bit plus
// a rise, the ragdoll bit), picks the take and sends it as a HeroCue; every peer plays that same take at the
// wearer's puppet. Each peer plays a loose WAV found beside the skin pak
// (<skin>.hurt1.wav, <skin>.death1.wav, <skin>.jump1.wav) through an output device of its own.
// The module installs itself on its first Tick and starts over after a gap in its ticks.
#pragma once

#include <cstdint>
#include <string>

namespace coop::net { struct PoseSnapshot; class Session; }

namespace coop::hero_voice {

void SubscribeRows();                                     // boot, once
void FeedLocalPose(const coop::net::PoseSnapshot& pose);  // game thread: the own body and the listener
void NoteLocalTeleport();                                // any thread: this player was just placed by a teleport
void Tick();                                              // game thread: warms clips, plays recorded cues
void SetSession(coop::net::Session* s);                   // session start: where the own cues are sent
void OnCue(uint8_t slot, uint8_t kind, uint8_t pick);    // game thread: another player's cue from the wire
// A hero quirk's sound on the local body, sent to the others like a cue: the skin's <name>.rage/burst/ssjloop/punch/rumble/
// powerdown<N>.wav. SsjLoop hums at 20% until PowerDown or HumStop. HumStop plays nothing: it only ends the body's hum
// on every peer (for a power-down with no clip), even with hero voices off and at any distance. Game thread.
// Miku's (miku_quirks), appended so the older wire values hold: Wake plays <skin>.wake<N>.wav once; SleepLoop loops
// <skin>.sleeploop<N>.wav at 20% on the body until SleepStop; Song plays <skin>.song<N>.wav once from its start, its
// level a fade-in from 0 to 20% over the first 20 s and 40% after, worked out on every peer from when the cue came,
// until it plays out or SongStop. GlowOn/GlowOff light the body's blue glow on the other peers (the own body's is
// miku_quirks' to set); like the stops, they need no clip and land with hero voices off and at any distance.
// Intro is a hero's first-pick speech, <skin>.intro<N>.wav (appended): held like the song until its clips are warm,
// placed at the body and heard by every player at any distance (a floor under the fall-off).
// Hum is Miku's random hum (hero_passives, appended): <skin>.hum<N>.wav once at the body, within the voices' range;
// a skin with no hum clip plays its music box clip once through instead.
// Link's ocarina (link_ocarina, appended): OcNote <skin>.ocnote<N>.wav (take = the note, A Cdown Cright Cleft Cup),
// OcSong <skin>.ocsong<N>.wav (take = the song), OcChime, OcSparkle and OcError the jingles, OcMusic the song's whole
// OoT track (take = the song; a long kind, up to 190 s, started at any distance and following the body like the hum);
// one-shots at the body within the voices' range, each kind its own voice per body. An OcSong (a new song) and a skin
// change stop that body's OcMusic on every peer. GlowOn/GlowOff on a Link's body light his green glow (Saria's Song).
// Step (appended): a world event's footstep, <name>.step<N>.wav (majin_buu's Fat Buu), played through WorldPlay only.
// Link's Master Sword (link_sword, appended): SwDraw <skin>.swdraw<N>.wav, SwSheathe .swsheathe, SwSwing .swswing,
// SwHit .swhit, SwGrunt .swgrunt (Link's yells): one-shots at the body, each kind its own voice per body.
// Appear .. WDeath (appended, WorldPlay only; coop/world/roach_entity, Kam 12-13): a world creature's <name>.appear<N>,
// bark<N>, walk<N> (looped), idle<N> (looped), attack<N>, eat<N> (looped, long), hurt<N> and death<N> clips.
// Chomp and FlyLoop (appended): a world event's bite (<name>.chomp<N>.wav, a one-shot) and flight wind
// (<name>.flyloop<N>.wav, looping like SleepLoop) -- majin_buu's Fat Buu -- played through WorldPlay only.
// Lullaby .. Day7Start (appended, WorldPlay only; coop/world/ls_entity, Kam 12-13): LIGHT SWITCH's <name>.lullaby<N>,
// lament<N>, scream<N>, pc<N>, day7_<N>, day7_start (no number), whisper<N> and breath<N> clips; lullaby, lament and the day7 ones are long kinds.
enum class Event : uint8_t { Rage, Burst, SsjLoop, PowerDown, Punch, Rumble, HumStop,
                             Wake, SleepLoop, Song, SleepStop, SongStop, GlowOn, GlowOff, Intro, Hum,
                             OcNote, OcSong, OcChime, OcSparkle, OcError, OcMusic, Step,
                             SwDraw, SwSheathe, SwSwing, SwHit, SwGrunt, Chomp, FlyLoop,
                             Appear, Bark, Walk, Idle, Attack, Eat, WHurt, WDeath,
                             Lullaby, Lament, Scream, Pc, Day7, Day7Start, Whisper, Breath, Crawl };
void PlayEvent(Event e);
// PlayEvent with the take chosen by the caller (`pick`, from 0; the ocarina's note or song), sent so every peer plays
// that take. A one-shot kind only (the held and wire-only kinds go through PlayEvent). Game thread.
void PlayEventPick(Event e, int pick);

// Whether a HeroCue's kind off the wire is Event::Hum (the host makes it a noise the creatures hear). Any thread.
bool IsHumCue(uint8_t kind);

// The local player just became a hero for the first time: if the worn skin has an intro clip on disk
// (<skin>.intro<N>.wav beside the paks), play it here and send it to everyone, and return true; with no clip,
// do nothing and return false, so the caller does not mark the speech as said. Game thread.
bool PlayIntro();
// The host refused the hero the intro belonged to (a lost race): the own intro stops, or its wish is dropped. The
// others drop it themselves, since that slot's skin never changes to the hero (OnCue's skin gate). Game thread.
void StopIntro();

// A world event's own sounds (perfect_cell): the clips of a name no body wears, <name>.<kind><N>.wav beside the paks
// (the same folders and rules as a skin's), played on one of kWorldChannels channels of their own -- world-wide (no
// fall-off, no pan) or at a place -- on this peer alone: nothing is sent, each peer is cued by the event's own lane.
// WorldWarm queues the name's clips (cheap once they are loaded). WorldPlay starts take `pick` of `e`'s clip (-1: any,
// never the last one twice) `startMs` into it -- a looping kind (SleepLoop) wraps the offset and loops -- replacing what
// the channel played; it returns the take, or -1 when hero voices are off or the clip, the device or a free voice is
// not ready yet (the caller tries again). WorldMove moves a placed channel, WorldGain sets a channel's level (a fade is
// the caller's), WorldStop fades it out. WorldPlaying: the channel sounds now. WorldClipMs: a take's length in ms, -1
// when it is not loaded; WorldClipCount: the loaded takes. Game thread.
inline constexpr int kWorldChannels = 27;  // 26 ls_entity's crawl loop, 23-25 ls_entity's breath, one-shots and base-wide tracks; 20-22 roach_entity's loop, one-shots and arrival; 0-3 perfect_cell/vegeta_drop, 4 majin_buu's steps, 5-6 his music, 7-13 Jack's shop (jack_echo_shop, moonshot, hyperion_bots), 14 teto_visit's song (Miku's), 15 jack_calls' blip, 16-17 majin_buu's chomp and flight, 18-19 flight23_entity's song and Kaboom
void WorldWarm(const char* name);
// `line`: a speaker's spoken line (perfect_cell's Cell), played at the player's hero lines level; any other world
// sound plays at the mod effects level (coop/voice/mod_volume).
int  WorldPlay(int channel, const char* name, Event e, int pick, bool worldWide, float x, float y, float z, float gain,
               uint32_t startMs, bool line = false);
void WorldMove(int channel, float x, float y, float z);
void WorldGain(int channel, float gain);
void WorldRange(int channel, float rangeCm);   // a placed channel's silent distance (default 30 m)
void WorldStop(int channel);
bool WorldPlaying(int channel);
int  WorldClipMs(const char* name, Event e, int pick);
int  WorldClipCount(const char* name, Event e);

// goku_kit's own sounds (Kam 12-12 "missing Kamehame sounds"; the flight wind): a loose <name>.wav beside the paks
// (the same folders as a skin's clips, no dot in the stem), loaded once by name. KitLoad returns its length in ms, or
// -1 when it is not there or not 16-bit PCM (said once). KitPlay starts it on peer slot `slot`'s body (`local`: this
// player's own, heard unplaced) in `lane` (0..kKitLanes-1: one voice per body and lane, the running one fades out),
// at `gain`; `line` plays it at the hero lines level, else at the mod effects level; `loop` repeats it until KitStop;
// `rangeCm` is its silent distance (0: the voices' 30 m). It follows the body. Nothing is sent: each peer is cued by
// goku_kit's own HeroCues. False when hero voices are off or the clip, the body's pose, the device or a free voice is
// not ready. Game thread.
inline constexpr int kKitLanes = 9;   // (at most 16: the lane rides 4 bits of the voice owner); 0-6 goku_kit, 7 jack_calls, 8 miku_beam
int  KitLoad(const char* name);
bool KitPlay(int lane, int slot, bool local, const char* name, float gain, bool line, bool loop, float rangeCm = 0.0f);
void KitStop(int lane, int slot, bool local);
void KitRange(int lane, int slot, bool local, float rangeCm);   // a running lane's silent distance (the full Kamehameha)
void KitGain(int lane, int slot, bool local, float gain);       // a running lane's gain (the Kamehameha's rising hum)
bool KitPlaying(int lane, int slot, bool local);

// Hero chatter's lines (coop/player/hero_chatter): a loose clip by its own path, kept by name for the session (freed
// only with the device, so a voice never outlives its clip), loaded through the same WAV reader and 20 s / 8 MB
// limits as a skin's clips. ChatLoad loads it once and returns its length in ms (-1: not a 16-bit PCM WAV, or too
// long); ChatPlay starts it on the body of peer slot `slot` (`local` = this player's own, heard unplaced) with the hero
// voices' fall-off (silent at 30 m), following the body; one chatter line at a time, the running one fading out.
// It returns false when hero voices are off or the clip, the device or a free voice is not ready. ChatStop fades out
// hero chatter's own lines (never a story event's). `story`: a story event's line on a body (vegeta_drop's Goku and
// met heroes), played while the story runs and left alone by ChatStop / StopNonStory; a non-story line returns false
// while a story event runs. ChatStopStory fades out the story lines (on bodies and placed). Game thread.
int  ChatLoad(const std::string& name, const std::wstring& path);
bool ChatPlay(const std::string& name, int slot, bool local, bool story = false);
void ChatStop();
void ChatStopStory();

// Story priority (Kam 12-11 "Voice Log Priority ... make sure all sounds stop to let the important ones play"): a story
// event (perfect_cell, vegeta_drop; a future one the same way) calls SetStory(its key, running?) every tick on every
// peer. While any is on, StoryActive() is true: the first one on stops every non-story voice at once (StopNonStory),
// and they stay quiet until the last one ends -- hero chatter's lines (ChatPlay without `story`), Miku's random hum
// and wake line, her music box and song and a hero's intro (the held ones come back afterwards). Player reactions
// (hurt, jump, death, teleport), the hero quirks' sounds and the world channels (the events' own) play on. Game thread.
void SetStory(const char* key, bool on);
bool StoryActive();
void StopNonStory();
// A chatter clip (ChatLoad'ed) spoken by no player: a world event's speaker (vegeta_drop's Vegeta) at x, y, z, with the
// hero voices' fall-off; ChatMoveAt moves it with him. One such line at a time (the running one fades out); it does not
// cut a body's chatter line; ChatStopAt / ChatStopStory stop it. False when hero voices are off or the clip, the device or a
// free voice is not ready. Game thread.
// `gain` above 1 soft-limits the voice's own peaks under 0.9 full scale; `rangeCm` is its silent distance (0: the
// voices' 30 m) -- vegeta_drop's waiting yells grow louder and carry further.
bool ChatPlayAt(const std::string& name, float x, float y, float z, float gain = 1.0f, float rangeCm = 0.0f);
void ChatMoveAt(float x, float y, float z);
// Stops only the placed line (ChatPlayAt's), never a body's chatter line: his visit ended under it.
void ChatStopAt();
// The placed line as the speaker's own, on his own machine: the clip in both ears at `gain` (capped at 1), no fall-off
// (hyperion_bots: Jack's own rows). It shares ChatPlayAt's one voice, so ChatStopAt stops it. Game thread.
bool ChatPlaySelf(const std::string& name, float gain = 0.8f);
// A story aside on a body (majin_buu's BUU_REACT, Kam 12-11: each present hero mutters one line, quieter, over Buu's
// arrival): a ChatLoad'ed clip at peer slot `slot`'s body (`local`: this player's own) at `gain` (capped at 1), played
// while a story runs and alongside the other bodies' lines and the placed line -- one aside per body, and that body's
// own chatter line (ChatPlay) cuts it, so a speaker never says two lines at once. ChatStopStory stops it. False when
// hero voices are off or the clip, the body's pose, the device or a free voice is not ready. Game thread.
bool ChatPlayAside(const std::string& name, int slot, bool local, float gain);
// Something is being said on peer slot `slot`'s body (`local`: this player's own): a chatter line or aside (an event's
// line, the scare fights' GOKU_*_FIGHT), its own spoken line (hurt, jump) or a Super Saiyan voice (rage, burst, power
// down). goku_kit's Super Saiyan lines wait for it (Kam 12-12). Game thread.
bool LinePlaying(int slot, bool local);

// For miku_quirks' test log: the level the own song voice is playing at now (-1 when none plays), and whether the own
// music box is playing. Game thread.
float LocalSongGain();
bool  LocalSleepLoopOn();

bool  Enabled();               // any thread
float Volume();                // any thread
void  PreviewVolume(float v);  // any thread: the slider's drag, not saved

}  // namespace coop::hero_voice
