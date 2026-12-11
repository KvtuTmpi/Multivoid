// coop/player/ki_fx.h -- Goku's ki windstorm while he charges into Super Saiyan, from VotV's own particles
// (Kam 12-10: "Didnt see the Windstorm like KI around goku when he transformed").
//
//  - KiCharge(on): eff_arirShipAir (the arirShipAppear wind, at 0.4) and eff_halloweenPower (the energy) attached to
//    the body, plus eff_tentacleBallLift debris at the feet (0.05, the tentacle ball's own size). Off deactivates
//    both, so they fade out instead of popping.
//  - KiBurst: at the moment he turns -- lift + stomp debris (0.05) and the hard ground impact (0.6) at the feet,
//    eff_radWaveEff attached at (0,0,10) (1.5), eff_waWarp at the feet (1), the charge's wind grown to full size, and
//    a world camera shake (tentacBallStepShake, else shake_explosion; 500/5000, falloff 3) on every nearby camera.
//
// Every peer draws them: goku_quirks fires them on the local player, hero_voice on another player's puppet when that
// player's Rage / Burst cue arrives. Tick ends a charge that got no "off" (a remote one, or a body gone) after ~6.5 s
// and puts out the burst's attached wave. Templates are loaded by path once (retried every ~10 s while missing);
// every actor and component is liveness-checked. Game thread only.
#pragma once

namespace coop::ki_fx {

// Start (`on`) or end the charge on `actor`. `attachTo` is the component the wind and energy follow; null means the
// actor's root component (the capsule, the body's centre). A second start on the same actor replaces the first.
void KiCharge(void* actor, void* attachTo, bool on);

// A held aura (Perfect Cell's walk indoors, Kam 12-10 "Aura Farming"): the charge's wind and energy attached to
// `actor`'s root `upCm` over its origin, with no feet debris and no timeout -- it lasts until an "off" (which fades
// it) or the actor goes. A second start on the same actor replaces the first, as KiCharge's does.
// `white` (Vegeta, Kam 12-11 "his aura was green tho should be white"): only the pale wind, larger, without the
// green energy effect.
void KiAura(void* actor, float upCm, bool on, bool white = false);

// The Super Saiyan burst on `actor`.
void KiBurst(void* actor);

// A ground quake at (x, y, z) (vegeta_drop's fly-off, Kam 12-11): the burst's lift + stomp debris and hard ground
// impact at `dustScale` of KiBurst's size (0: no dust), and the burst's world camera shake reaching `outerCm`
// (full inside 5 m, fading to nothing at outerCm). `worldCtx`: any live actor in the world.
void KiQuake(void* worldCtx, float x, float y, float z, float outerCm, float dustScale);

// Every frame, game thread: timeouts and fade-outs.
void Tick();

}  // namespace coop::ki_fx
