// coop/player/miku_beam.h -- the MIKU BEAM (Kam 12-12), while the local player wears a Hatsune Miku skin
// (hatsune_miku_*).
//
//  - Hold left click with empty hands (nothing in the main hand, nothing grabbed): miku_beam.wav (19.5 s, beside the
//    paks in LogicMods\multivoid) starts at once and a teal ball grows at her hands, its light rising.
//  - Let go before 10.3 s: cancelled, the sound fades out fast, nothing fires, a small sleep cost.
//  - At 10.3 s the STRONG beam fires (teal, goku_kit's Kamehameha meshes and a light at its head) and plays out to the
//    sound's end at 19.5 s whether she holds or not, aimed where she looks; its power, width, light and the sound's
//    volume fall together to 0 at the end.
//  - Kam 12-12: no explosions. HOST: every 0.5 s what the beam touches takes moderate damage (the game's addDamage,
//    scaled by the power), and it pushes hard along the beam the whole time: physics props flung (AddImpulse and a
//    RadialForce just behind the hit, no pawns), creatures launched (LaunchCharacter). Every peer: its own player,
//    standing in another Miku's beam, is launched along it.
//  - Sleep: miku_quirks' power meter (the PoPiPo run's): a full beam costs ~40% while it plays, a cancel a little;
//    with her powers not ready (<= 10% until back over 30%) left click does nothing but say she is too sleepy.
//  - The others see the ball and the beam and hear the sound at her body: HeroCue kMikuBeamCue (protocol.h).
// Separable from everything else: a build without this file loses only the beam. Game thread unless said.

#pragma once

#include <cstdint>

namespace coop::net { class Session; }

namespace coop::miku_beam {

void SetSession(coop::net::Session* session);   // where the beam's cues go
void Tick();                                    // every frame, game thread
bool IsBeamCue(uint8_t kind);
void OnCue(uint8_t slot, uint8_t kind, uint8_t pick);   // a kMikuBeamCue from `slot`. Game thread.
// The session ended: the local beam and every puppet's ball / beam and sound gone. Game thread.
void OnSessionEnd();

}  // namespace coop::miku_beam
