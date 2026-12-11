// ue_wrap/engine/engine_playerragdoll.cpp -- AplayerRagdoll_C engine substrate (principle 7).
//
// VOTV's `playerRagdoll_C` is the plushie ragdoll body ragdollMode spawns when a player faints: the
// visible flopping kel body, whose SkeletalMesh self-configures to `kel_lmao` / `inst_kel_body` and
// is natively rigged to the six-bone chain lowlegs-thighs-pelvis-chest-head-head_end. We spawn it
// OURSELVES on a puppet (coop/remote_player) as the visible flop display, and the caller hides the
// puppet's own kel meshes for it. A rig probe measured ragdollMode(true, false, false) and punch on a controller-less
// puppet neither killing the host nor leaking over five minutes; the earlier note came from a reading of the bytecode.
//
// The recipe, from an SP-solo probe (harness/autotest/autotest_ragdoll_spawn_probe.cpp):
// BeginDeferredSpawn(playerRagdoll_C); write Player, an Expose-On-Spawn field that must land
// BEFORE Finish for ReceiveBeginPlay to self-configure the visible kel mesh; FinishDeferredSpawn;
// then StartBodySim for collision and the two simulate-physics calls, since BeginPlay builds the
// rigid bodies and leaves them FROZEN, as ragdollMode also does. The spawn is DEATH-FREE: it
// never touches the owner's dead or isRagdoll fields. coop/remote_player owns the lifecycle.

#include "ue_wrap/engine/engine.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/reflection.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace ue_wrap::engine {
namespace {

namespace R = reflection;

// The three fields this file reads raw, from the CXX dump and confirmed by
// autotest_ragdoll_spawn_probe.cpp: AplayerRagdoll_C::Player (AmainPlayer_C*),
// Aragdoll_C::SkeletalMesh (the body mesh), and AmainPlayer_C::ragdollActor -- the NATIVE ragdoll
// the C key or a faint spawns, whose pelvis physics the sender samples.
constexpr size_t kPlayerRagdoll_Player  = 0x0248;
constexpr size_t kAragdoll_SkeletalMesh = 0x0230;
constexpr size_t kMainPlayer_ragdollActor = 0x0C40;

// Reflected once, the raw table as fallback: a recook moves BP fields, and a stale ragdollActor
// offset reads as "never ragdolling" with no error.
int32_t g_offRagdollActor = -2;  // -2 not looked at, -1 looked and failed
int32_t g_offRagdollMesh  = -2;
int g_pelvisFailStreak    = 0;

// `ownerClass` names the declaring class; null means the instance's own class. A named class keeps
// a stray object from deciding an offset every later caller shares.
size_t FieldOffset(int32_t& cache, void* obj, const wchar_t* ownerClass, const wchar_t* name,
                   size_t rawFallback) {
    if (cache == -2) {
        void* cls = ownerClass ? R::FindClass(ownerClass) : R::ClassOf(obj);
        cache = cls ? R::FindPropertyOffset(cls, name) : -1;
        if (cache < 0)
            UE_LOGW("ragdoll_body: '%ls' not found by reflection -- using the raw offset 0x%04X",
                    name, static_cast<unsigned>(rawFallback));
        else
            UE_LOGI("ragdoll_body: '%ls' resolved by reflection @0x%04X (raw table 0x%04X%s)",
                    name, static_cast<unsigned>(cache), static_cast<unsigned>(rawFallback),
                    static_cast<size_t>(cache) == rawFallback ? "" : ", STALE");
    }
    return cache >= 0 ? static_cast<size_t>(cache) : rawFallback;
}

// The local player's native ragdoll actor (null while standing). Caller live-checks mainPlayer.
void* LocalRagdollActorOf(void* mainPlayer) {
    return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(mainPlayer) +
        FieldOffset(g_offRagdollActor, mainPlayer, nullptr, L"ragdollActor", kMainPlayer_ragdollActor));
}

// Says once when the game reports a ragdoll but the pelvis cannot be read, which otherwise looks
// exactly like "not ragdolling" to the sender.
void NotePelvisReadFailed(void* mainPlayer, void* ragdollActor, const char* why) {
    static bool sWarned = false;
    bool rag = false, dead = false;
    // A death is not a synced ragdoll, so it is not a missed stream.
    if (sWarned || !ReadMainPlayerRagdollState(mainPlayer, rag, dead) || !rag || dead) {
        g_pelvisFailStreak = 0;
        return;
    }
    // A streak, not one miss: the bit and the actor can disagree for a tick around get-up.
    if (++g_pelvisFailStreak < 30) return;
    sWarned = true;
    UE_LOGW("ragdoll_body: isRagdoll is set but the pelvis read fails (%s; ragdollActor=%p read at +0x%04X) "
            "-- no RagdollPose is sent, peers see the flop drop in place",
            why, ragdollActor,
            static_cast<unsigned>(g_offRagdollActor >= 0 ? static_cast<size_t>(g_offRagdollActor)
                                                         : kMainPlayer_ragdollActor));
}

// Cached UClass + sim UFunctions (resolve once; playerRagdoll_C loads with
// gameplay and is always resident per the probe's residency check). Plain void*
// caches -- no atomics/mutex (the incremental-link DLL-corruption rule does not
// structurally trigger), consistent with the engine_mainplayer.cpp precedent.
ue_wrap::CachedObjRef g_ragdollClass;
void* g_setAllBodiesSimFn = nullptr;
void* g_setSimPhysFn      = nullptr;
void* g_setCollisionFn    = nullptr;
// Pelvis reads: the sender samples its native ragdoll's pelvis location, rotation and velocity for
// the wire (ReadLocalRagdollPelvisPhysics). The "pelvis" FName is one GNames entry, stable across
// every ragdoll body, so the eight bytes are cached once alongside the functions.
void* g_getSocketRotFn   = nullptr;
uint8_t g_pelvisFName[8] = {};
bool g_havePelvisFName   = false;
// The physics-sync caches, resolved once: SceneComponent::GetSocketLocation plus the four
// UPrimitiveComponent velocity operations.
void* g_getSocketLocFn = nullptr;
void* g_getLinVelFn    = nullptr;  // UPrimitiveComponent::GetPhysicsLinearVelocity
void* g_getAngVelFn    = nullptr;  // ::GetPhysicsAngularVelocityInDegrees
void* g_setLinVelFn    = nullptr;  // ::SetPhysicsLinearVelocity
void* g_setAngVelFn    = nullptr;  // ::SetPhysicsAngularVelocityInDegrees

void* ResolveRagdollClass() {
    if (g_ragdollClass.Alive()) return g_ragdollClass.Raw();
    g_ragdollClass.Set(R::FindClass(L"playerRagdoll_C"));
    return g_ragdollClass.Raw();
}

// Start PhysX gravity simulation on the ragdoll body's skeletal-mesh component.
// This is the step ragdollMode does AFTER spawn that AplayerRagdoll_C::BeginPlay
// does NOT (the bare body stays frozen at the spawn transform). Proven by the SP
// probe: with this the body falls to the floor + settles; without it, rigid.
// Game thread only.
void StartBodySim(void* comp) {
    if (!comp || !R::IsLive(comp)) return;
    if (!g_setCollisionFn) {
        if (void* c = R::FindClass(L"PrimitiveComponent")) g_setCollisionFn = R::FindFunction(c, L"SetCollisionEnabled");
    }
    if (g_setCollisionFn) {  // QueryAndPhysics(3) so the bodies have a floor to rest on
        ParamFrame f(g_setCollisionFn); f.Set<uint8_t>(L"NewType", uint8_t{3}); Call(comp, f);
    }
    if (!g_setAllBodiesSimFn) {
        if (void* c = R::FindClass(L"SkeletalMeshComponent")) g_setAllBodiesSimFn = R::FindFunction(c, L"SetAllBodiesSimulatePhysics");
    }
    if (g_setAllBodiesSimFn) {
        ParamFrame f(g_setAllBodiesSimFn); f.Set<bool>(L"bNewSimulate", true); Call(comp, f);
    }
    if (!g_setSimPhysFn) {
        if (void* c = R::FindClass(L"PrimitiveComponent")) g_setSimPhysFn = R::FindFunction(c, L"SetSimulatePhysics");
    }
    if (g_setSimPhysFn) {
        ParamFrame f(g_setSimPhysFn); f.Set<bool>(L"bSimulate", true); Call(comp, f);
    }
}

// Find the 8-byte FName of the bone named `wantName` on a skeletal-mesh component
// (enumerate bones + match by string -- we can't construct an FName for an arbitrary
// string without the engine's name table). Writes NAME_None (zeros) into outName and
// returns false if not found. Game thread only.
bool FindBoneFName(void* meshComp, const wchar_t* wantName, uint8_t outName[8]) {
    std::memset(outName, 0, 8);
    if (!meshComp || !R::IsLive(meshComp)) return false;
    void* sk = R::FindClass(L"SkinnedMeshComponent");
    if (!sk) return false;
    void* numFn  = R::FindFunction(sk, L"GetNumBones");
    void* nameFn = R::FindFunction(sk, L"GetBoneName");
    if (!numFn || !nameFn) return false;
    int32_t n = 0;
    { ParamFrame f(numFn); if (Call(meshComp, f)) n = f.Get<int32_t>(L"ReturnValue"); }
    for (int32_t i = 0; i < n; ++i) {
        uint8_t name[8] = {};
        ParamFrame nf(nameFn); nf.Set<int32_t>(L"BoneIndex", i);
        if (!Call(meshComp, nf)) continue;
        nf.GetRaw(L"ReturnValue", name, sizeof(name));
        if (R::ToString(*reinterpret_cast<const R::FName*>(name)) == wantName) {
            std::memcpy(outName, name, 8);
            return true;
        }
    }
    return false;
}

// Ensure g_pelvisFName holds the "pelvis" bone FName (resolve once from any ragdoll
// mesh -- the name is one GNames entry, identical across the sender's native ragdoll
// and our spawned mirror body). Returns false until it resolves. Game thread.
bool EnsurePelvisFName(void* mesh) {
    if (g_havePelvisFName) return true;
    g_havePelvisFName = FindBoneFName(mesh, L"pelvis", g_pelvisFName);
    return g_havePelvisFName;
}

// Resolve the SceneComponent::GetSocketLocation + the 4 UPrimitiveComponent velocity
// UFunctions once. Returns false if the engine classes/functions can't be found.
bool ResolvePhysicsFns() {
    if (!g_getSocketLocFn) {
        if (void* sc = R::FindClass(L"SceneComponent")) g_getSocketLocFn = R::FindFunction(sc, L"GetSocketLocation");
    }
    if (!g_getSocketRotFn) {
        if (void* sc = R::FindClass(L"SceneComponent")) g_getSocketRotFn = R::FindFunction(sc, L"GetSocketRotation");
    }
    // Resolve the 4 UPrimitiveComponent velocity ops. Cache the class pointer once so
    // a single still-unresolved fn (e.g. a transient FindFunction miss) re-runs only
    // its own FindFunction, NOT a fresh FindClass GUObjectArray walk every frame (the
    // per-pointer-independent guard pattern the sibling SceneComponent lookups use).
    if (!g_getLinVelFn || !g_getAngVelFn || !g_setLinVelFn || !g_setAngVelFn) {
        static ue_wrap::CachedObjRef sPrimCompCls;
        if (!sPrimCompCls.Alive()) sPrimCompCls.Set(R::FindClass(L"PrimitiveComponent"));
        if (void* sPrimCls = sPrimCompCls.Raw()) {
            if (!g_getLinVelFn) g_getLinVelFn = R::FindFunction(sPrimCls, L"GetPhysicsLinearVelocity");
            if (!g_getAngVelFn) g_getAngVelFn = R::FindFunction(sPrimCls, L"GetPhysicsAngularVelocityInDegrees");
            if (!g_setLinVelFn) g_setLinVelFn = R::FindFunction(sPrimCls, L"SetPhysicsLinearVelocity");
            if (!g_setAngVelFn) g_setAngVelFn = R::FindFunction(sPrimCls, L"SetPhysicsAngularVelocityInDegrees");
        }
    }
    return g_getSocketLocFn && g_getSocketRotFn &&
           g_getLinVelFn && g_getAngVelFn && g_setLinVelFn && g_setAngVelFn;
}

// Resolve a ragdoll actor's body SkeletalMesh (kAragdoll_SkeletalMesh, live-checked). null on miss.
void* RagdollMeshOf(void* ragdollActor) {
    if (!ragdollActor || !R::IsLive(ragdollActor)) return nullptr;
    void* mesh = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(ragdollActor) +
        FieldOffset(g_offRagdollMesh, ragdollActor, L"ragdoll_C", L"SkeletalMesh", kAragdoll_SkeletalMesh));
    return (mesh && R::IsLive(mesh)) ? mesh : nullptr;
}

void* MeshAssetOf(void* meshComp) {
    if (!meshComp || !R::IsLive(meshComp)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(meshComp), L"SkeletalMesh");
    void* m = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(meshComp) + off) : nullptr;
    return (m && R::IsLive(m)) ? m : nullptr;
}

void* PhysicsAssetOf(void* meshAsset) {
    if (!meshAsset) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(meshAsset), L"PhysicsAsset");
    void* p = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(meshAsset) + off) : nullptr;
    return (p && R::IsLive(p)) ? p : nullptr;
}

// Declared on PrimitiveComponent: FindFunction reads one class's own list and does not climb.
void* PrimFn(const wchar_t* name) {
    void* c = R::FindClass(L"PrimitiveComponent");
    return c ? R::FindFunction(c, name) : nullptr;
}

int32_t NumMaterials(void* comp) {
    static void* fn = PrimFn(L"GetNumMaterials");
    if (!fn) return 0;
    ParamFrame f(fn);
    return f.valid() && Call(comp, f) ? f.Get<int32_t>(L"ReturnValue") : 0;
}

void* MaterialAt(void* comp, int32_t i) {
    static void* fn = PrimFn(L"GetMaterial");
    if (!fn) return nullptr;
    ParamFrame f(fn);
    return f.valid() && f.Set<int32_t>(L"ElementIndex", i) && Call(comp, f) ? f.Get<void*>(L"ReturnValue") : nullptr;
}

// True when `comp` simulates a body named pelvis: the pelvis drive (SetPhysicsLinearVelocity by bone) needs a pelvis
// BODY in the PhysicsAsset, not only a pelvis bone in the skeleton.
bool PelvisSimulates(void* comp) {
    static void* fn = PrimFn(L"IsSimulatingPhysics");
    uint8_t pelvis[8] = {};
    if (!fn || !FindBoneFName(comp, L"pelvis", pelvis)) return false;
    ParamFrame f(fn);
    if (!f.valid()) return false;
    f.SetRaw(L"BoneName", pelvis, sizeof(pelvis));
    return Call(comp, f) && f.Get<bool>(L"ReturnValue");
}

// USkinnedMeshComponent::SetPhysicsAsset(NewPhysicsAsset, bForceReInit): the component's PhysicsAssetOverride, so the
// body sims from `phat` while the mesh asset itself is untouched. null clears the override (the mesh's own asset).
bool SetComponentPhysicsAsset(void* comp, void* phat) {
    static void* fn = nullptr;
    if (!fn) {
        if (void* c = R::FindClass(L"SkinnedMeshComponent")) fn = R::FindFunction(c, L"SetPhysicsAsset");
        if (!fn) { UE_LOGW("ragdoll_body: SkinnedMeshComponent::SetPhysicsAsset unresolved"); return false; }
    }
    ParamFrame f(fn);
    return f.valid() && f.Set<void*>(L"NewPhysicsAsset", phat) && f.Set<bool>(L"bForceReInit", true) && Call(comp, f);
}

// Hero skin paks carry no PhysicsAsset, but every hero is fitted onto the Kel skeleton (rootKerfur, pelvis, thigh_R,
// chest, head ...), which is the Kerfur Omega skeleton: the game's own kerfurOmegaV1 ragdoll asset binds to those
// bones by name. Read from the kerfurOmegaV1 mesh (the asset it really sims with), else loaded by name. Cached.
// Pinned: loaded by path, so once the kerfurOmegaV1 mesh is gone nothing in the game may reference it, and a GC
// between two flops would otherwise drop it and pay the sync load again.
ue_wrap::GcPin g_kerfurPhatPin;

void* KerfurPhysicsAsset() {
    static int sFails = 0;
    if (g_kerfurPhatPin.Held() && R::IsLive(g_kerfurPhatPin.Raw())) return g_kerfurPhatPin.Raw();
    if (sFails >= 3) return nullptr;  // a cook without it: say so a few times, then stop paying the sync load
    void* phat = PhysicsAssetOf(ue_wrap::asset_load::LoadObjectByPath(
        L"/Game/meshes/kerfurAnthro/sk/kerfurOmegaV1.kerfurOmegaV1"));
    if (!phat) phat = ue_wrap::asset_load::LoadObjectByPath(
        L"/Game/meshes/kerfurAnthro/sk/kerfurOmegaV1_Physics.kerfurOmegaV1_Physics");
    if (!phat) phat = ue_wrap::asset_load::LoadObjectByPath(
        L"/Game/meshes/kerfurAnthro/sk/kerfurOmegaV1_PhysicsAsset.kerfurOmegaV1_PhysicsAsset");
    if (phat && !R::IsLive(phat)) phat = nullptr;
    if (!phat) {
        ++sFails;
        UE_LOGW("ragdoll_body: the Kerfur Omega PhysicsAsset could not be loaded (%d/3) -- skins without one stay plushies",
                sFails);
        return nullptr;
    }
    if (!g_kerfurPhatPin.Pin(phat))
        UE_LOGW("ragdoll_body: the Kerfur Omega PhysicsAsset could not be GC-pinned -- a later GC may reload it");
    UE_LOGI("ragdoll_body: borrowing PhysicsAsset %ls for Kel-skeleton skins", R::ToString(R::NameOf(phat)).c_str());
    return phat;
}

// The component's PhysicsAssetOverride (USkinnedMeshComponent), so a revert puts back what was there. null on miss.
void* PhysicsAssetOverrideOf(void* comp) {
    if (!comp || !R::IsLive(comp)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(comp), L"PhysicsAssetOverride");
    void* p = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(comp) + off) : nullptr;
    return (p && R::IsLive(p)) ? p : nullptr;
}

// True when `obj` lives in a package under /Game/Mods/ (our pak content), read from its outermost Outer: every hero
// skin pak exports a mesh named kerfurOmega_KelSkin, so the name alone cannot tell a skin from the game's own body.
bool IsModAsset(void* obj) {
    void* pkg = obj;
    for (int guard = 0; pkg && guard < 32; ++guard) {
        void* up = R::OuterOf(pkg);
        if (!up) break;
        pkg = up;
    }
    if (!pkg || pkg == obj) return false;
    return R::ToString(R::NameOf(pkg)).rfind(L"/Game/Mods/", 0) == 0;
}

// What WearLook did to the component, so a caller can undo it or restart the sim after a failure.
struct WearResult {
    bool touched = false;        // SetSkeletalMesh ran on the component (its bodies were rebuilt)
    bool borrowed = false;       // the Kerfur Omega PhysicsAsset was set as the override
    void* prevOverride = nullptr;  // the PhysicsAssetOverride before the borrow
};

// Back to the game's plushie: restore the override the borrow replaced, then the plushie mesh (rebuilds the bodies).
void RevertToPlushie(void* comp, void* plush, const WearResult& w) {
    if (w.borrowed) SetComponentPhysicsAsset(comp, w.prevOverride);
    SetSkeletalMesh(comp, plush);
}

// The body wears `lookFrom`'s mesh and materials. False (the plushie kept) when that mesh has no PhysicsAsset or no
// pelvis bone: the attach, the pelvis drive and the head read all name bones, and a mesh with no bodies cannot flop.
// A mesh without its own PhysicsAsset that sits on the Kel skeleton (the hero skins, packaged under /Game/Mods/)
// borrows the Kerfur Omega one; the game's own stock body is left to its plushie, as single-player shows it. `out`
// says whether the mesh was touched (true even on a false return: the caller must restart the sim) and what borrowed.
bool WearLook(void* comp, void* lookFrom, WearResult& out) {
    out = WearResult{};
    void* plush = MeshAssetOf(comp);
    void* mesh = MeshAssetOf(lookFrom);
    if (!plush || !mesh || mesh == plush) return false;
    const std::wstring meshName = R::ToString(R::NameOf(mesh));
    void* borrow = nullptr;
    if (!PhysicsAssetOf(mesh)) {
        if (!IsModAsset(mesh) || !(borrow = KerfurPhysicsAsset())) {
            UE_LOGW("ragdoll_body: the player's mesh %ls has no PhysicsAsset -- the plushie stays", meshName.c_str());
            return false;
        }
    }
    out.touched = true;  // a failed SetSkeletalMesh may still have half-run: restart the sim either way
    if (!SetSkeletalMesh(comp, mesh)) return false;
    uint8_t pelvis[8] = {};
    if (!FindBoneFName(comp, L"pelvis", pelvis)) {
        UE_LOGW("ragdoll_body: the player's mesh %ls has no 'pelvis' bone -- the plushie stays", meshName.c_str());
        SetSkeletalMesh(comp, plush);
        return false;
    }
    if (borrow) {
        uint8_t root[8] = {};
        if (!FindBoneFName(comp, L"rootKerfur", root)) {
            UE_LOGW("ragdoll_body: the player's mesh %ls has no PhysicsAsset and is not on the Kel skeleton -- the plushie stays",
                    meshName.c_str());
            SetSkeletalMesh(comp, plush);
            return false;
        }
        out.prevOverride = PhysicsAssetOverrideOf(comp);
        if (!SetComponentPhysicsAsset(comp, borrow)) {
            // The call may have run partway: put the previous override back too.
            WearResult undo = out;
            undo.borrowed = true;
            RevertToPlushie(comp, plush, undo);
            return false;
        }
        out.borrowed = true;
    }
    const int32_t n = NumMaterials(lookFrom);
    for (int32_t i = 0; i < n && i < 16; ++i)
        if (void* m = MaterialAt(lookFrom, i)) SetComponentMaterial(comp, i, m);
    UE_LOGI("ragdoll_body: the flop body wears the player's mesh %ls (%d material slots%s)", meshName.c_str(), n,
            borrow ? ", Kerfur Omega PhysicsAsset" : "");
    return true;
}

}  // namespace

void* SpawnPlayerRagdollBody(void* ownerPlayer, const FVector& location, const FRotator& rotation, void* lookFrom) {
    if (!ownerPlayer || !R::IsLive(ownerPlayer)) return nullptr;
    void* cls = ResolveRagdollClass();
    if (!cls) { UE_LOGW("ragdoll_body: playerRagdoll_C class unresolved -- cannot spawn"); return nullptr; }
    void* body = BeginDeferredSpawn(cls, location, rotation);
    if (!body) { UE_LOGW("ragdoll_body: BeginDeferredSpawn returned null"); return nullptr; }
    // Expose-On-Spawn: stamp Player (kPlayerRagdoll_Player) BEFORE FinishDeferredSpawn runs
    // BeginPlay, so the BP's construction sees the owner it expects.
    *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(body) + kPlayerRagdoll_Player) = ownerPlayer;
    FinishDeferredSpawn(body, location, rotation);
    if (!R::IsLive(body)) { UE_LOGW("ragdoll_body: body died during FinishDeferredSpawn"); return nullptr; }
    // BeginPlay built the rigid bodies but left them frozen -- start the sim so it actually flops
    // (the probe proved this necessary). The body's own mesh stays VISIBLE: it IS the display, the
    // game's own plushie ragdoll with its six-bone chain natively rigged to the physics, exactly
    // what single-player shows in mirrors. The caller hides the puppet's kel meshes for the flop
    // instead of coupling them, so there is no double image and no skeleton mapping at all.
    void* comp = RagdollMeshOf(body);
    // The player's own look before the sim starts: SetSkeletalMesh rebuilds the bodies from the new mesh's PhysicsAsset.
    void* plush = comp ? MeshAssetOf(comp) : nullptr;
    WearResult worn{};
    const bool wore = comp && R::IsLive(comp) && lookFrom && WearLook(comp, lookFrom, worn);
    if (wore) {
        // The character mesh sits under the capsule with its own offset (feet down, turned): the body starts where
        // the player's visible mesh is, not at the capsule centre the plushie is authored for.
        FVector at{};
        FRotator rot{};
        if (TryGetComponentLocation(lookFrom, at) && TryGetComponentWorldRotation(lookFrom, rot)) {
            SetActorLocation(body, at);
            SetActorRotation(body, rot);
        }
    }
    if (comp && R::IsLive(comp)) StartBodySim(comp);
    if (wore && !PelvisSimulates(comp)) {
        UE_LOGW("ragdoll_body: the player's mesh has no simulating pelvis body -- back to the plushie");
        RevertToPlushie(comp, plush, worn);
        SetActorLocation(body, location);
        SetActorRotation(body, rotation);
        StartBodySim(comp);
    }
    UE_LOGI("ragdoll_body: spawned VISIBLE playerRagdoll_C flop body @%p (owner=%p) at (%.0f,%.0f,%.0f), sim started",
            body, ownerPlayer, location.X, location.Y, location.Z);
    return body;
}

// Attach `actor` (its RootComponent) to the ragdoll `body`'s mesh (kAragdoll_SkeletalMesh) at the
// named socket, so it rides the simulated bones.
bool AttachActorToRagdollBody(void* actor, void* body) {
    if (!actor || !R::IsLive(actor) || !body || !R::IsLive(body)) return false;
    void* mesh = RagdollMeshOf(body);
    if (!mesh || !R::IsLive(mesh)) return false;
    void* fn = R::FindFunction(R::FindClass(L"Actor"), L"K2_AttachToComponent");
    if (!fn) { UE_LOGW("ragdoll_body: K2_AttachToComponent unresolved"); return false; }
    uint8_t socket[8] = {};                            // pelvis FName, or NAME_None on miss
    const bool gotPelvis = FindBoneFName(mesh, L"pelvis", socket);
    if (!gotPelvis) UE_LOGW("ragdoll_body: 'pelvis' bone not found on the ragdoll mesh -- attaching to the root");
    ParamFrame f(fn);
    f.Set<void*>(L"Parent", mesh);
    f.SetRaw(L"SocketName", socket, sizeof(socket));
    f.Set<uint8_t>(L"LocationRule", uint8_t{1});       // EAttachmentRule::KeepWorld
    f.Set<uint8_t>(L"RotationRule", uint8_t{1});       // KeepWorld
    f.Set<uint8_t>(L"ScaleRule",    uint8_t{1});       // KeepWorld
    f.Set<bool>(L"bWeldSimulatedBodies", false);
    return Call(actor, f);
}

// Detach `actor` from its parent (the ragdoll body), KeepWorld so it stays where the
// flop left it (the next pose-drive then takes over). Game thread only.
bool DetachActorFromRagdollBody(void* actor) {
    if (!actor || !R::IsLive(actor)) return false;
    void* fn = R::FindFunction(R::FindClass(L"Actor"), L"K2_DetachFromActor");
    if (!fn) { UE_LOGW("ragdoll_body: K2_DetachFromActor unresolved"); return false; }
    ParamFrame f(fn);
    f.Set<uint8_t>(L"LocationRule", uint8_t{1});       // EDetachmentRule::KeepWorld
    f.Set<uint8_t>(L"RotationRule", uint8_t{1});       // KeepWorld
    f.Set<uint8_t>(L"ScaleRule",    uint8_t{1});       // KeepWorld
    return Call(actor, f);
}

void* GetRagdollBodyMesh(void* ragdollActor) {
    return RagdollMeshOf(ragdollActor);  // null-safe + liveness-guarded inside
}

void* GetLocalRagdollBodyMesh(void* mainPlayer) {
    if (!mainPlayer || !R::IsLive(mainPlayer)) return nullptr;
    return RagdollMeshOf(LocalRagdollActorOf(mainPlayer));
}

void* GetLocalRagdollActor(void* mainPlayer) {
    if (!mainPlayer || !R::IsLive(mainPlayer)) return nullptr;
    void* a = LocalRagdollActorOf(mainPlayer);
    return (a && R::IsLive(a)) ? a : nullptr;
}

namespace {

// The pelvis body's linear (cm/s) and angular (deg/s) velocity on `comp`. False when it cannot be read.
bool ReadPelvisVelocity(void* comp, FVector& lin, FVector& ang) {
    lin = FVector{}; ang = FVector{};
    if (!comp || !R::IsLive(comp) || !ResolvePhysicsFns() || !EnsurePelvisFName(comp)) return false;
    { ParamFrame f(g_getLinVelFn); f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(comp, f)) return false; lin = f.Get<FVector>(L"ReturnValue"); }
    { ParamFrame f(g_getAngVelFn); f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(comp, f)) return false; ang = f.Get<FVector>(L"ReturnValue"); }
    return true;
}

// Overwrite (bAddToCurrent=false) the pelvis body's velocity, so a swap mid-fall keeps the fall's momentum.
void WritePelvisVelocity(void* comp, const FVector& lin, const FVector& ang) {
    if (!comp || !R::IsLive(comp) || !ResolvePhysicsFns() || !EnsurePelvisFName(comp)) return;
    { ParamFrame f(g_setLinVelFn);
      f.Set<FVector>(L"NewVel", lin);
      f.Set<bool>(L"bAddToCurrent", false);
      f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      Call(comp, f); }
    { ParamFrame f(g_setAngVelFn);
      f.Set<FVector>(L"NewAngVel", ang);
      f.Set<bool>(L"bAddToCurrent", false);
      f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      Call(comp, f); }
}

}  // namespace

bool DressRagdollBody(void* ragdollActor, void* lookFrom) {
    void* comp = RagdollMeshOf(ragdollActor);
    if (!comp || !lookFrom || !R::IsLive(lookFrom)) return false;
    void* plush = MeshAssetOf(comp);
    FVector was{};
    FRotator wasRot{};
    const bool haveWas = TryGetActorLocation(ragdollActor, was) && TryGetActorRotation(ragdollActor, wasRot);
    // The game may hide the plushie's head for the first-person view; the swap resets bone visibility, so carry it.
    const bool headHidden = IsBoneHiddenByName(comp, L"head");
    // The swap rebuilds the bodies at rest: carry the fall's pelvis momentum across it.
    FVector linVel{}, angVel{};
    const bool haveVel = ReadPelvisVelocity(comp, linVel, angVel);
    // After any rebuild: sim on, momentum back, head as it was.
    auto restart = [&] {
        StartBodySim(comp);
        if (haveVel) WritePelvisVelocity(comp, linVel, angVel);
        if (headHidden) SetBoneHiddenByName(comp, L"head", true);
    };
    WearResult worn{};
    if (!WearLook(comp, lookFrom, worn)) {
        if (worn.touched) {
            // WearLook rebuilt the bodies (and put the plushie back) before failing: they are frozen until restarted.
            if (haveWas) { SetActorLocation(ragdollActor, was); SetActorRotation(ragdollActor, wasRot); }
            restart();
        }
        return false;
    }
    // Where the player's visible mesh stands, as for a puppet: the plushie is authored at the capsule centre.
    FVector at{};
    FRotator rot{};
    if (TryGetComponentLocation(lookFrom, at) && TryGetComponentWorldRotation(lookFrom, rot)) {
        SetActorLocation(ragdollActor, at);
        SetActorRotation(ragdollActor, rot);
    }
    StartBodySim(comp);
    if (!PelvisSimulates(comp)) {
        UE_LOGW("ragdoll_body: the local flop body has no simulating pelvis body -- back to the plushie");
        RevertToPlushie(comp, plush, worn);
        if (haveWas) { SetActorLocation(ragdollActor, was); SetActorRotation(ragdollActor, wasRot); }
        restart();
        return false;
    }
    if (haveVel) WritePelvisVelocity(comp, linVel, angVel);
    if (headHidden) SetBoneHiddenByName(comp, L"head", true);
    return true;
}

bool ReadLocalRagdollPelvisPhysics(void* mainPlayer, FVector& outLoc, FRotator& outRot,
                                   FVector& outLinVel, FVector& outAngVel) {
    outLoc = FVector{}; outRot = FRotator{}; outLinVel = FVector{}; outAngVel = FVector{};
    if (!mainPlayer || !R::IsLive(mainPlayer)) return false;
    // The native ragdoll the C-key/faint spawned. Null until the player ragdolls;
    // cleared on recover -- so a non-null + live value IS the "is ragdolling" signal.
    void* ragdollActor = LocalRagdollActorOf(mainPlayer);
    void* mesh = RagdollMeshOf(ragdollActor);
    const char* why = nullptr;
    if (!mesh) {
        why = !ragdollActor ? "ragdollActor is null"
            : !R::IsLive(ragdollActor) ? "ragdollActor is not a live object"
            : "the ragdoll has no live SkeletalMesh";
    } else if (!ResolvePhysicsFns()) {
        why = "socket/velocity functions unresolved";
    } else if (!EnsurePelvisFName(mesh)) {
        why = "no 'pelvis' bone on the ragdoll mesh";
    }
    if (why) { NotePelvisReadFailed(mainPlayer, ragdollActor, why); return false; }
    g_pelvisFailStreak = 0;
    // Pelvis WORLD location + rotation (the kel-tumble anchor).
    { ParamFrame f(g_getSocketLocFn); f.SetRaw(L"InSocketName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(mesh, f)) return false; outLoc = f.Get<FVector>(L"ReturnValue"); }
    { ParamFrame f(g_getSocketRotFn); f.SetRaw(L"InSocketName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(mesh, f)) return false; outRot = f.Get<FRotator>(L"ReturnValue"); }
    // Pelvis linear (cm/s) + angular (deg/s) velocity -- the "physics properties".
    { ParamFrame f(g_getLinVelFn); f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(mesh, f)) return false; outLinVel = f.Get<FVector>(L"ReturnValue"); }
    { ParamFrame f(g_getAngVelFn); f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      if (!Call(mesh, f)) return false; outAngVel = f.Get<FVector>(L"ReturnValue"); }
    return true;
}

void DriveRagdollBodyPelvisVelocity(void* body, const FVector& linVel, const FVector& angVel) {
    void* mesh = RagdollMeshOf(body);
    if (!mesh) return;
    if (!ResolvePhysicsFns()) return;
    if (!EnsurePelvisFName(mesh)) return;
    // Overwrite (bAddToCurrent=false) the pelvis body's velocity with the sender's --
    // the body slaves its gross motion to the real ragdoll. The constrained limb bodies
    // sim freely (invisible); only the pelvis trajectory feeds the visible pelvis-
    // attached kel. Same SetPhysics{Linear,Angular}Velocity pair as PropRelease.
    { ParamFrame f(g_setLinVelFn);
      f.Set<FVector>(L"NewVel", linVel);
      f.Set<bool>(L"bAddToCurrent", false);
      f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      Call(mesh, f); }
    { ParamFrame f(g_setAngVelFn);
      f.Set<FVector>(L"NewAngVel", angVel);
      f.Set<bool>(L"bAddToCurrent", false);
      f.SetRaw(L"BoneName", g_pelvisFName, sizeof(g_pelvisFName));
      Call(mesh, f); }
}

}  // namespace ue_wrap::engine
