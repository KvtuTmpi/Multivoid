// coop/player/puppet_punch.h -- another player's Goku punch, shown on their puppet (Kam 12-10).
//
// The punch is a hero cue (hero_voice kPunch) the puncher's peer sends with every swing. Here it plays the optional
// VOTVCoop pak's third-person montage goku_punch_tp (kerfurOmegaV1 skeleton, sections "light" and "heavy") on both of
// the puppet's rendered bodies (mesh_playerVisible and the ACharacter::Mesh slot, each with its own AnimInstance).
// A moving puppet (horizontal speed >= 30 cm/s, >= 400 running) gets the "<light|heavy>_walk" / "_run" take so its
// legs keep going; a pak without those sections (the jump does not land) falls back to the standing one.
// The pak may be absent or removed: then nothing plays (logged once) and the load is retried now and then. A body
// on another skeleton refuses the montage by itself. Never the local player's body. Game thread.
//
// The punch's dust (Kam 12-10: "Punch Dust doesnt show for other players"): no wire change. QueueDust notes the swing
// for slot `slot`; when the fist lands in the montage (~167 ms light, ~500 ms heavy) Tick traces 200 cm from the
// puppet's eye along the newest streamed aim (WorldStatic, WorldDynamic, PhysicsBody, Pawn) and, on a hit, draws
// goku_quirks' punch FX there. A pending swing is dropped when the slot's puppet changes or leaves.
#pragma once

#include <cstdint>

namespace coop::puppet_punch {

// `heavy`: the Super Saiyan punch (section "heavy"), else "light".
void PlayPunch(void* puppetActor, bool heavy);

// The swing's dust, due when the fist lands. Game thread.
void QueueDust(uint8_t slot, bool heavy);

// Every frame, game thread: the dust that is due.
void Tick();

// Any third-person montage on the Kel skeleton played the way the punch is (reused by link_sword for Link's OoT stance
// and slash): `base` or, for a moving puppet, "<base>_walk" / "<base>_run" (the same speed bands), on both rendered
// bodies. False when nothing played (no anim instance, the montage refused). Never the local player's body. Game thread.
// `band` (0 stand, 1 walk, 2 run) picks the take; -1 = from the puppet's streamed velocity (SpeedBand).
bool PlayTake(void* puppetActor, void* montage, const wchar_t* base, int band = -1);
// The take band PlayTake would pick now: 0 standing, 1 walking, 2 running.
int SpeedBand(void* puppetActor);
// Is `montage` playing on the puppet's visible body.
bool IsTakePlaying(void* puppetActor, void* montage);
// Where `montage` is on the puppet's visible body: its position (s) and which of `sections` it is in (index, -1 = none of
// them or not playing). For logs and for keeping a looping take where it belongs.
int TakeAt(void* puppetActor, void* montage, const wchar_t* const* sections, int count, float& position);
// Stops `montage` on both bodies (blend out `blendOut` s).
void StopTake(void* puppetActor, void* montage, float blendOut);

}  // namespace coop::puppet_punch
