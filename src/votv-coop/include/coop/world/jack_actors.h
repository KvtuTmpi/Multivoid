// coop/world/jack_actors.h -- the spawned actors behind Handsome Jack's ECHO shop (coop/player/jack_echo_shop): the
// Moonshot pod and its fire, the Hyperion bots. Each peer spawns its own copies from the jack pak
// (/Game/Mods/VOTVCoop/jack, jack_shop's rip of BL2's Loader, CL4P-TP and the Hyperion weapon locker); nothing here
// goes on the wire.
//
// Templates reused (Kam's template rule): majin_buu / perfect_cell's visitor copy (a SkeletalMeshActor wearing a pak
// mesh, PlayAnimation one clip at a time plus SetPlayRate, the feet offset from the bounds, collision off) and
// ki_crater's statics and emitters (a movable StaticMeshActor, GameplayStatics.SpawnEmitterAtLocation).
// Game thread only.

#pragma once

#include "ue_wrap/core/types.h"

#include <cstdint>

namespace coop::jack_actors {

// A spawned actor, used only while its object slot still holds it.
struct Actor {
    void*   actor = nullptr;
    int32_t idx = -1;
    void*   comp = nullptr;        // the skeletal / static mesh component
    float   feetOffset = 0.f;      // the actor's origin over its feet (world cm)
    int     shownClip = -1;        // the caller's clip id last played (-1: none)
    bool Live() const;
};

// Loads (once, pinned for the run) an object by its full path; null when the pak or the object is missing.
void* Load(const wchar_t* path);

// A SkeletalMeshActor wearing `meshPath`, its feet at `feet` facing `yawDeg` (+ `yawOffsetDeg` for a mesh that does
// not face +X), collision off. False (nothing spawned) when the mesh or the class does not load.
bool SpawnSkel(Actor& a, const wchar_t* meshPath, const ue_wrap::FVector& feet, float yawDeg, float yawOffsetDeg);
// Plays clip `animPath` on `a` (looping or once) at `rate`; remembers `clipId` in a.shownClip.
bool PlayAnim(Actor& a, const wchar_t* animPath, bool loop, float rate, int clipId);
// Moves a skeletal or static actor: feet at `feet`, facing `yawDeg` (+ offset).
void Place(Actor& a, const ue_wrap::FVector& feet, float yawDeg, float yawOffsetDeg);

// A movable StaticMeshActor wearing `meshPath` (its own materials) at `at`, turned `rot`, scaled `scale`, collision
// off. False when the mesh does not load.
bool SpawnStatic(Actor& a, const wchar_t* meshPath, const ue_wrap::FVector& at, const ue_wrap::FRotator& rot,
                 const ue_wrap::FVector& scale);
void SetTransform(Actor& a, const ue_wrap::FVector& at, const ue_wrap::FRotator& rot, const ue_wrap::FVector& scale);
void Hide(Actor& a, bool hidden);

// One of VotV's own particle systems (`path`, e.g. /Game/particles/eff_campfireSmoke.eff_campfireSmoke) at `at`,
// auto-destroyed by the engine when it ends. False when it does not load.
bool Emit(const wchar_t* path, const ue_wrap::FVector& at, float scale);

void Kill(Actor& a);

// The local player (the world context for traces and NavMesh queries); null when no world is in.
void* WorldCtx();

// Actors Ground and Clear never hit: the bots' own copies, whose hitbox capsule (visitor_body) is a WorldDynamic object
// an object-type trace strikes from inside (Kam 12-11: the bots climbed their own capsule into the sky). Game thread.
void TraceIgnore(void* actor, bool on);

// The ground under `p` (a {WorldStatic, WorldDynamic} trace from `upCm` over it to `downCm` under it): its height and
// how flat it is (the hit normal's Z). False on no hit.
bool Ground(const ue_wrap::FVector& p, float upCm, float downCm, float* z, float* normalZ);

// The line from `a` to `b` is clear of {WorldStatic, WorldDynamic}. False when blocked or not traceable.
bool Clear(const ue_wrap::FVector& a, const ue_wrap::FVector& b);

}  // namespace coop::jack_actors
