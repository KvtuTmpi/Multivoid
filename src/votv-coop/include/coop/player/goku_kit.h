// coop/player/goku_kit.h -- Goku's Super Saiyan kit (Kam 12-12 Update 7): the transform, the aura, flight and the
// Kamehameha, while the local player wears Goku (goku_kakarot_*) and goku_quirks has him Super Saiyan.
//
//  - The transform: goku_kit_tp_ssj_transform on his body, timed so its hair change lands on goku_quirks' burst, with
//    goku_ssj_transform and his voice; goku_ssj_aura_loop held while he is Super Saiyan (goku_ssj_aura_off at the end).
//    Other players see the clip and, on any Super Saiyan Goku's puppet (skin goku_kakarot_ssj*), the aura: the pak's
//    MI_GokuKit_SSJAuraTube on two STM_useful_kameha_05_00 tubes (the Valheim mod's SS aura) around the body, with the loop.
//  - Flight (Minecraft creative): double-tap Space to fly (MOVE_Flying), Space rises, Ctrl descends, WASD flies,
//    Shift dashes; a second double-tap, or touching the ground while descending, lands him. Leaving Super Saiyan in
//    the air drops him with no fall damage. hover / fly / fly_up / fly_down / ascend / descend / dash and the
//    start / stop / land one-shots on his body, sent to the others as HeroCue kGokuKitCueClip.
//  - The Kamehameha: hold Q (the hero-special key; Goku had none, and Q is swallowed from the game while he is Super
//    Saiyan). kame_charge_start then kame_charge with the ball at hand_R and the charge sounds; let go after 1 s or
//    more: kame_fire_start, the beam (~60 m) with its sounds and voice, kame_fire, kame_end; the _air takes in flight.
//    Let go sooner: no shot. 8 s between shots. The beam's first hit along the camera's line takes kBeamDamage
//    through the game's own addDamage (a client's goes to the host as a HitIntent with kHitVerbKi, judged there),
//    and every scare-fight creature along it takes 10 (scare_fights::OnLocalKiBeam). The others see the ball and the
//    beam (HeroCue kGokuKitCueFx), drawn along that player's aim.
// Separable from everything else: a build without this file loses only the kit. Game thread unless said.

#pragma once

#include <cstdint>

namespace coop::net { class Session; }

namespace coop::goku_kit {

void SetSession(coop::net::Session* session);   // where the kit's cues go
void Tick();                                    // every frame, game thread
// A HeroCue of the kit's own kinds (kGokuKitCue*) from `slot`. Game thread.
void OnCue(uint8_t slot, uint8_t kind, uint8_t pick);
bool IsKitCue(uint8_t kind);
// The session ended (net_pump's teardown; the kit ticks only inside a session): the local flight landed or dropped
// (fall guard on), the Kamehameha and the aura off, Q given back, every puppet's kit meshes gone. Game thread.
void OnSessionEnd();
// The window procedure's key filter: true swallows Q while the local Goku is Super Saiyan. Any thread.
bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam);
// The Super Saiyan lines (Kam 12-12, Fish "Goku: SS", chatter.tsv SS_* scenes), said by the local Goku only and heard
// by the others at his body (a kGokuKitCueFx line pick). scare_fights tells the kit of the local Goku's blow on a scare
// (any role) and of his kill (the host's word; `afterFightLine`: a GOKU_*_FIGHT win line was queued, SS_WIN waits for
// it to end). Game thread.
void OnScareHit();
void OnScareWin(bool afterFightLine);

}  // namespace coop::goku_kit
