// ue_wrap/engine/engine_playerragdoll.h -- the plushie ragdoll body the game spawns for a faint,
// driven for a puppet. Engine-wrapper layer (principle 7): each call marshals one UFunction call
// or one reflected field access, with no gameplay, network or coop state. Game thread unless a
// declaration says otherwise. Implementation: src/ue_wrap/engine/engine_playerragdoll.cpp.

#pragma once

#include "ue_wrap/core/types.h"

namespace ue_wrap::engine {

// Spawn the game's playerRagdoll_C for `ownerPlayer` as the visible flop body: its Player field is
// stamped before Finish, so BeginPlay configures the mesh from the owner, and then the simulation
// starts. Death-free, since ragdollMode would kill the host. The AActor*, or nullptr. Game thread.
// `lookFrom`, when given, is a SkeletalMeshComponent whose mesh and materials the body wears instead of the plushie
// (the puppet's own visible body): kept only when that mesh carries a PhysicsAsset and a `pelvis` bone, else the
// plushie stays. A Kel-skeleton mesh with no PhysicsAsset (the hero skins) borrows the game's Kerfur Omega one; the
// stock Kel body keeps the plushie.
void* SpawnPlayerRagdollBody(void* ownerPlayer, const FVector& location, const FRotator& rotation,
                             void* lookFrom = nullptr);

// Attach `actor` to `body`'s mesh at the pelvis bone (KeepWorld), so it follows the flop; Detach
// reverses it. Game thread.
bool AttachActorToRagdollBody(void* actor, void* body);

bool DetachActorFromRagdollBody(void* actor);

// The sender's ragdoll stream: the native ragdoll's pelvis world transform and velocity, in cm/s
// and deg/s. False while not ragdolling. Game thread.
bool ReadLocalRagdollPelvisPhysics(void* mainPlayer, FVector& outLoc, FRotator& outRot,
                                   FVector& outLinVel, FVector& outAngVel);

// The receiver's ragdoll stream: set the mirror body's pelvis linear and angular velocity so it
// tracks the sender's flop. Game thread.
void DriveRagdollBodyPelvisVelocity(void* body, const FVector& linVel, const FVector& angVel);

// A ragdoll actor's simulating SkeletalMesh; null if dead. Game thread.
void* GetRagdollBodyMesh(void* ragdollActor);

// The local player's native ragdoll mesh; the owning field is non-null exactly while ragdolling.
// Game thread.
void* GetLocalRagdollBodyMesh(void* mainPlayer);

// The local player's native ragdoll actor (playerRagdoll_C), live; null while standing. Game thread.
void* GetLocalRagdollActor(void* mainPlayer);

// Re-dress an already spawned ragdoll body (the game's own, for the local player) in `lookFrom`'s mesh and
// materials, by the same rules as SpawnPlayerRagdollBody's lookFrom; moves it to `lookFrom` and restarts the sim.
// False with the plushie kept (or restored) when the mesh cannot ragdoll. Game thread.
bool DressRagdollBody(void* ragdollActor, void* lookFrom);

}  // namespace ue_wrap::engine
