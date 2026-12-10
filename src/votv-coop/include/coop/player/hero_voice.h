// coop/player/hero_voice.h -- a hero skin's own voice clip when its wearer is hurt, dies or jumps.
// Nothing is sent: every peer reads the edges from the pose stream it already gets (a health drop,
// health reaching zero, the in-air bit plus a rise) and plays a loose WAV found beside the skin pak
// (<skin>.hurt1.wav, <skin>.death1.wav, <skin>.jump1.wav) through an output device of its own.
// The module installs itself on its first Tick and starts over after a gap in its ticks.
#pragma once

namespace coop::net { struct PoseSnapshot; }

namespace coop::hero_voice {

void SubscribeRows();                                     // boot, once
void FeedLocalPose(const coop::net::PoseSnapshot& pose);  // game thread: the own body and the listener
void NoteLocalTeleport();                                // any thread: this player was just placed by a teleport
void Tick();                                              // game thread: warms clips, plays recorded cues

bool  Enabled();               // any thread
float Volume();                // any thread
void  PreviewVolume(float v);  // any thread: the slider's drag, not saved

}  // namespace coop::hero_voice
