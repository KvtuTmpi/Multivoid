// coop/voice/mod_volume.h -- how loud the mod's own sounds play on this machine (Kam 12-12: the walkie and the mod's
// sounds were too loud and ignored the game's sliders). The mod plays its own WAVs through miniaudio (hero_voice's
// mixer, voice_playback's radio), outside the game's audio engine, so the game's sliders never reach them by
// themselves. Every mod sound belongs to one group; a group's level is the game's master volume times its effects
// volume (VotV has no voice or dialogue slider; its classes are effects, ambience, music, music ambience, UI and rain),
// read from the game's own SoundClass assets (cl_master, cl_effects) as its settings set them, times the group's own
// row (voice.hero_lines_volume, voice.radio_volume, voice.mod_effects_volume; the voice panel's "Mod sounds"
// sliders). A local preference: each player's choice applies only on their machine, and nothing is sent.
#pragma once

#include <cstdint>

namespace coop::mod_volume {

enum class Group : uint8_t {
    HeroLines = 0,  // hero_voice: hurt/death/jump shouts, yells, intros, hums, chatter, story lines, speeches
    Radio = 1,      // voice_playback: voices heard over the walkie, its press/release/low-battery/static clips
    Effects = 2,    // hero_voice: Link's ocarina and sword, the auras and music box, the world channels (bots' beeps,
                    // footsteps, the events' music), the teleport arrival
};
inline constexpr int kGroups = 3;

void SubscribeRows();          // boot, once
void Tick();                   // game thread: reads the game's sliders (throttled)
float Gain(Group g);           // any thread: game master x game effects x the group's row (or its slider's drag)
float RowValue(Group g);       // any thread: the group's own level, 0..1 (the row, or its slider's drag)
void Preview(Group g, float v);  // any thread: the slider's drag, not saved (the row's commit ends it)
float GameLevel();             // any thread: the game's master x effects as last read (1 until read)

}  // namespace coop::mod_volume
