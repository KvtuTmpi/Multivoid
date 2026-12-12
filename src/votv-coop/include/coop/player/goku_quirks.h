// coop/player/goku_quirks.h -- what the local player can do while wearing a Goku skin (Kam 12-10).
//
//  - Combat is always on, so an empty-handed left click is a punch, at Goku's strength. The game's fire input
//    only swings when weaponData has a montage, and the empty-hand one has none, so while his hands are empty
//    the fist gets an arm montage: the optional VOTVCoop pak's goku_punch_fp when it loads (retried every ~10 s),
//    else the game's own fp_crowbar_skeleton_montage, and the swing runs the stock attack(); held items are left as
//    they are. A punch that lands spawns a small hit FX at the impact point (the surface's own damage particles,
//    else concrete dust; bigger in Super Saiyan, with a ground impact); the others draw it where his puppet's punch
//    lands (puppet_punch). The Super Saiyan change also raises the ki windstorm (ki_fx) on every screen.
//  - Once per in-game day the blow that would kill him is refused. Goku Rage plays while he is frozen and can't be
//    hurt; halfway through it the Massive Aura Burst plays and he turns Super Saiyan (goku_kakarot_ssj_01, which
//    glows on every screen). The rage, the burst and a ground rumble are heard around the world. For five real
//    minutes: 2x jump and 3x run (Kam 12-10; not walk), punch (strong punch sounds) and health (every blow
//    taken at 1/50, so nothing saved is changed), no fall damage, and the Super Saiyan 2 hum looping at 20%. Then
//    Power Down and back to normal Goku. The form's skin is worn and announced but never saved.
//  - A save that fires inside a grab frees him first: held off and the game's own unsit() (by hand if that leaves him
//    attached), and Goku blasts the holder: a killer wisp or a rufus holding him is destroyed where it is this
//    machine's own actor (host, single player); a client's wisp mirror is left to the host.
//
// Only the local player's own body; the others get the skin change and the sounds as hero cues. Game thread.
#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>

namespace coop::goku_quirks {

void Install();  // the script-gate watches; idempotent, retried from Tick
void Tick();     // every frame, game thread

// The punch's hit FX at `at`, facing `normal`: `physMat`'s own damage particles (null or not a
// physMat_soundsAndParticles: concrete dust); `ssj` the bigger Super Saiyan one with the ground impact. Used for
// another player's punch too (puppet_punch). `worldCtx` is any live actor. Game thread.
void SpawnPunchFx(void* worldCtx, const ue_wrap::FVector& at, const ue_wrap::FVector& normal, void* physMat, bool ssj);

// GameplayStatics.SpawnEmitterAtLocation(emitter, loc, rot, uniform scale), auto-destroyed (ki_fx's ground FX).
// Nothing on a dead context or emitter, or a non-finite location. Game thread.
void SpawnFxAt(void* worldCtx, void* emitter, const ue_wrap::FVector& loc, const ue_wrap::FRotator& rot, float scale);

// eff_hardGroundImpact, the template the Super Saiyan punch already loads; null while it does not resolve.
void* HardGroundImpactFx();

// The local player's once-a-day save is still there today (the next lethal blow on Goku turns him Super Saiyan).
bool SaveReadyToday();

// The local player's form now, for goku_kit (the Super Saiyan kit, Kam 12-12 Update 7): 0 none, 1 charging (the rage,
// before and through the change), 2 the grace right after it, 3 Super Saiyan; and how long ago that phase began (ms).
int FormPhase();
int64_t FormPhaseMs();
// No fall damage on the local player until the steady-clock time `untilMs` (goku_kit: leaving Super Saiyan in flight
// lands him safely), whatever his form then.
void HoldFallGuardUntil(int64_t untilMs);
// The last end of the form was a natural one (time up, or the F1 test End button: Power Down played), not a death or
// the skin changed away. goku_kit's SS_END line (Kam 12-12). Game thread.
bool LastEndNatural();

// The F1 test buttons (Kam 12-12, test builds only: VOTVCOOP_DEV_SSJ_BUTTON). Any thread (the pane is the render
// thread's). The local player wears goku_kakarot_*; FormPhase() as of the last Tick.
bool LocalIsGokuCopy();
int FormPhaseCopy();
// Posted to the game thread: the real save's change (rage, burst, Super Saiyan for the full time, kit on), seen by
// every peer as a real one; today's save is not spent. Nothing while a change is on, or he is not Goku or is dead.
void TestStartSsj();
// Posted to the game thread: ends the form through the normal end path (Power Down, back to plain Goku).
void TestEndSsj();

// Perfect Cell's hits (Kam 12-10) on the local player, while one of these is open around the verb (perfect_cell on
// the host, player_hit for kPlayerHitCueCell): Add Player Damage skips the Super Saiyan 1/50 cut, and is held so
// health stays at or above kCellHitFloor of the max -- except on plain Goku with today's save still there.
inline constexpr float kCellHitFloor = 0.30f;
struct CellHitScope {
    CellHitScope();
    ~CellHitScope();
    CellHitScope(const CellHitScope&) = delete;
    CellHitScope& operator=(const CellHitScope&) = delete;
};

}  // namespace coop::goku_quirks
