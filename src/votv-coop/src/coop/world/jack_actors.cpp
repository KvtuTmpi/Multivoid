// coop/world/jack_actors.cpp -- see coop/world/jack_actors.h.
//
// Reused (template rule): majin_buu's SpawnCopy / PlayClip / PlaceActor / SkelComp, ki_crater's Load (pinned asset,
// retried with a back-off), SpawnMesh (Movable mobility, collision off) and SpawnEmitter (GameplayStatics).

#include "coop/world/jack_actors.h"

#include "coop/player/players_registry.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_pawn.h"

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace coop::jack_actors {
namespace {

namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
using ue_wrap::FRotator;
using ue_wrap::FVector;

constexpr int64_t kRetryMs = 10000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Asset {
    void* obj = nullptr;
    int32_t idx = -1;
    int64_t triedAt = 0;
    bool tried = false, logged = false, missLogged = false;
    ue_wrap::GcPin pin;
};
std::map<std::wstring, std::unique_ptr<Asset>> g_assets;

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

}  // namespace

bool Actor::Live() const { return actor && R::IsLiveByIndex(actor, idx); }

void* Load(const wchar_t* path) {
    if (!path) return nullptr;
    std::unique_ptr<Asset>& slot = g_assets[path];
    if (!slot) slot = std::make_unique<Asset>();
    Asset& a = *slot;
    if (a.obj && R::IsLiveByIndex(a.obj, a.idx)) return a.obj;
    a.obj = nullptr;
    const int64_t now = NowMs();
    if (a.tried && now - a.triedAt < kRetryMs) return nullptr;
    a.tried = true;
    a.triedAt = now;
    void* o = ue_wrap::asset_load::LoadObjectByPath(path);
    if (o && R::IsLive(o)) {
        a.pin.Pin(o);
        a.obj = o;
        a.idx = R::InternalIndexOf(o);
        if (!a.logged) { a.logged = true; UE_LOGI("jack_actors: %ls loaded", path); }
        return o;
    }
    if (!a.missLogged) {
        a.missLogged = true;
        UE_LOGW("jack_actors: %ls did not load -- is jack.pak beside the other paks?", path);
    }
    return nullptr;
}

bool SpawnSkel(Actor& a, const wchar_t* meshPath, const FVector& feet, float yawDeg, float yawOffsetDeg) {
    if (a.Live()) return true;
    void* mesh = Load(meshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") return false;
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, feet) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("jack_actors: %ls copy not made (class %p actor %p component %p)", meshPath, cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return false;
    }
    a.actor = actor;
    a.idx = R::InternalIndexOf(actor);
    a.comp = comp;
    a.shownClip = -1;
    E::SetActorEnableCollision(actor, false);
    E::SetActorScale3D(actor, FVector{1.f, 1.f, 1.f});
    FVector at{}, o{}, ext{};
    a.feetOffset = 0.f;
    if (E::TryGetActorLocation(actor, at) && E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f)
        a.feetOffset = at.Z - (o.Z - ext.Z);
    Place(a, feet, yawDeg, yawOffsetDeg);
    UE_LOGI("jack_actors: %ls stands (%p), %.0f cm tall, feet %.0f cm under its origin", meshPath, actor, 2.f * ext.Z,
            a.feetOffset);
    return true;
}

bool PlayAnim(Actor& a, const wchar_t* animPath, bool loop, float rate, int clipId) {
    if (!a.Live() || !a.comp) return false;
    void* anim = Load(animPath);
    if (!anim) return false;
    static void* s_fn = nullptr;
    static void* s_rateFn = nullptr;
    if (!s_fn || !s_rateFn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) {
            if (!s_fn) s_fn = R::FindFunction(cls, L"PlayAnimation");
            if (!s_rateFn) s_rateFn = R::FindFunction(cls, L"SetPlayRate");
        }
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", anim)) return false;
    f.Set<bool>(L"bLooping", loop);
    if (!ue_wrap::Call(a.comp, f)) return false;
    if (s_rateFn) {
        ue_wrap::ParamFrame r(s_rateFn);
        if (r.valid() && r.Set<float>(L"Rate", rate)) ue_wrap::Call(a.comp, r);
    }
    a.shownClip = clipId;
    return true;
}

void Place(Actor& a, const FVector& feet, float yawDeg, float yawOffsetDeg) {
    if (!a.Live()) return;
    E::SetActorLocation(a.actor, FVector{feet.X, feet.Y, feet.Z + a.feetOffset});
    E::SetActorRotation(a.actor, FRotator{0.f, yawDeg + yawOffsetDeg, 0.f});
}

bool SpawnStatic(Actor& a, const wchar_t* meshPath, const FVector& at, const FRotator& rot, const FVector& scale) {
    if (a.Live()) return true;
    void* mesh = Load(meshPath);
    static void* s_cls = nullptr;
    if (!s_cls) s_cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || !s_cls) return false;
    void* actor = E::SpawnActor(s_cls, at);
    if (!actor) return false;
    void* comp = E::GetStaticMeshComponent(actor);
    if (!comp) {
        E::DestroyActor(actor);
        return false;
    }
    E::SetComponentMobility(comp, 2);   // a runtime StaticMeshActor is Static: mesh, place and turn would no-op
    E::SetStaticMesh(comp, mesh);
    E::SetActorEnableCollision(actor, false);
    a.actor = actor;
    a.idx = R::InternalIndexOf(actor);
    a.comp = comp;
    SetTransform(a, at, rot, scale);
    return true;
}

void SetTransform(Actor& a, const FVector& at, const FRotator& rot, const FVector& scale) {
    if (!a.Live()) return;
    E::SetActorRotation(a.actor, rot);
    E::SetActorScale3D(a.actor, scale);
    E::SetActorLocation(a.actor, at);
}

void Hide(Actor& a, bool hidden) {
    if (a.Live()) E::SetActorHiddenInGame(a.actor, hidden);
}

bool Emit(const wchar_t* path, const FVector& at, float scale) {
    void* tmpl = Load(path);
    void* ctx = WorldCtx();
    static void* s_cdo = nullptr;
    static void* s_fn = nullptr;
    if (!s_cdo) s_cdo = R::FindClassDefaultObject(L"GameplayStatics");
    if (s_cdo && !s_fn)
        if (void* cls = R::ClassOf(s_cdo)) s_fn = R::FindFunction(cls, L"SpawnEmitterAtLocation");
    if (!tmpl || !ctx || !s_cdo || !s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return false;
    const FRotator rot{};
    const FVector s{scale, scale, scale};
    f.Set<void*>(L"WorldContextObject", ctx);
    f.Set<void*>(L"EmitterTemplate", tmpl);
    f.SetRaw(L"Location", &at, sizeof(at));
    f.SetRaw(L"Rotation", &rot, sizeof(rot));
    f.SetRaw(L"Scale", &s, sizeof(s));
    f.Set<bool>(L"bAutoDestroy", true);
    f.Set<uint8_t>(L"PoolingMethod", 0);
    f.Set<bool>(L"bAutoActivateSystem", true);
    return ue_wrap::Call(s_cdo, f);
}

void Kill(Actor& a) {
    TraceIgnore(a.actor, false);
    if (a.Live()) E::DestroyActor(a.actor);
    a = Actor{};
}

void* WorldCtx() {
    void* me = coop::players::Registry::Get().Local();
    return me && R::IsLive(me) ? me : nullptr;
}

std::vector<void*> g_traceIgnore;
constexpr uint8_t kStatDyn[] = {0, 1};   // WorldStatic, WorldDynamic (trace.h's LineHitStatDyn set)

bool Line(void* ctx, const FVector& a, const FVector& b, ue_wrap::trace::Hit* h) {
    return ue_wrap::trace::LineHitForObjects(ctx, a, b, kStatDyn, 2, g_traceIgnore.empty() ? nullptr : g_traceIgnore.data(),
                                             static_cast<int32_t>(g_traceIgnore.size()), h);
}

void TraceIgnore(void* actor, bool on) {
    if (!actor) return;
    for (auto it = g_traceIgnore.begin(); it != g_traceIgnore.end(); ++it)
        if (*it == actor) {
            if (!on) g_traceIgnore.erase(it);
            return;
        }
    if (on) g_traceIgnore.push_back(actor);
}

bool Ground(const FVector& p, float upCm, float downCm, float* z, float* normalZ) {
    void* ctx = WorldCtx();
    if (!ctx) return false;
    ue_wrap::trace::Hit h;
    if (!Line(ctx, FVector{p.X, p.Y, p.Z + upCm}, FVector{p.X, p.Y, p.Z - downCm}, &h) || !h.blocked)
        return false;
    if (z) *z = h.point.Z;
    if (normalZ) *normalZ = h.normal.Z;
    return true;
}

bool Clear(const FVector& a, const FVector& b) {
    void* ctx = WorldCtx();
    if (!ctx) return false;
    ue_wrap::trace::Hit h;
    return Line(ctx, a, b, &h) && !h.blocked;
}

}  // namespace coop::jack_actors
