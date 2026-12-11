// coop/player/ki_fx.cpp -- see coop/player/ki_fx.h.
//
// Every number is the game's own, from the bytecode (capture_0102):
//  - arirshipappear_c: SpawnEmitterAttached(eff_arirShipAir, air, None, 0, 0, Scale 1, LocationType 0, bAutoDestroy
//    true, Pooling 0, bAutoActivate true) -- the same call here, at 0.4 while charging.
//  - tentacleball_c's step: SpawnEmitterAtLocation(eff_tentacleBallStomp, location - (0,0,100), scale 0.05) and
//    PlayWorldCameraShake(tentacBallStepShake_C, location, 500, 5000, 3, false).
//  - prop_soos_c: eff_radWaveEff attached at (0,0,10). arirship_c: eff_waWarp at scale 1.

#include "coop/player/ki_fx.h"

#include "coop/player/goku_quirks.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"

#include <chrono>
#include <cmath>
#include <cstdint>

namespace coop::ki_fx {
namespace {

namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
using ue_wrap::FRotator;
using ue_wrap::FVector;

constexpr int64_t kRetryMs        = 10000;   // a synchronous load attempt: not on every event while one is missing
constexpr int64_t kChargeMaxMs    = 6500;    // a charge nobody ended (Goku's rage is 5.9 s)
constexpr int64_t kWaveMs         = 3000;    // the burst's attached wave is put out after this
constexpr float   kAirScale       = 0.4f;
constexpr float   kAirBurstScale  = 1.0f;
constexpr float   kPowerScale     = 1.0f;
constexpr float   kDebrisScale    = 0.05f;   // tentacleball_c's own
constexpr float   kImpactScale    = 0.6f;
constexpr float   kWaveScale      = 1.5f;
constexpr float   kWarpScale      = 1.0f;
constexpr float   kWaveZ          = 10.f;    // prop_soos_c's attach offset
constexpr float   kShakeInner     = 500.f;
constexpr float   kShakeOuter     = 5000.f;
constexpr float   kShakeFalloff   = 3.f;
constexpr float   kFeetTraceDown  = 250.f;   // from the capsule centre to the ground below
constexpr float   kFeetFallback   = 90.f;    // the capsule half height when no ground is found

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A template (a ParticleSystem, or a camera shake's generated class), loaded by path and pinned.
struct Asset {
    const wchar_t* path;
    const wchar_t* className;   // what the loaded object's class must be called
    void* obj = nullptr;
    int32_t idx = -1;
    bool tried = false;
    int64_t triedAt = 0;
    bool logged = false, missLogged = false;
    ue_wrap::GcPin pin;
};
Asset g_air{L"/Game/particles/eff_arirShipAir.eff_arirShipAir", L"ParticleSystem"};
Asset g_power{L"/Game/particles/eff_halloweenPower.eff_halloweenPower", L"ParticleSystem"};
Asset g_lift{L"/Game/particles/eff_tentacleBallLift.eff_tentacleBallLift", L"ParticleSystem"};
Asset g_stomp{L"/Game/particles/eff_tentacleBallStomp.eff_tentacleBallStomp", L"ParticleSystem"};
Asset g_wave{L"/Game/particles/eff_radWaveEff.eff_radWaveEff", L"ParticleSystem"};
Asset g_warp{L"/Game/particles/eff_waWarp.eff_waWarp", L"ParticleSystem"};
Asset g_shake{L"/Game/meshes/piramid/tentacBallStepShake.tentacBallStepShake_C", L"BlueprintGeneratedClass"};
Asset g_shakeAlt{L"/Game/audio/misc/shake_explosion.shake_explosion_C", L"BlueprintGeneratedClass"};

void* Load(Asset& a) {
    if (a.obj && R::IsLiveByIndex(a.obj, a.idx)) return a.obj;
    a.obj = nullptr;
    const int64_t now = NowMs();
    if (a.tried && now - a.triedAt < kRetryMs) return nullptr;
    a.tried = true;
    a.triedAt = now;
    void* o = ue_wrap::asset_load::LoadObjectByPath(a.path);
    if (o && R::ClassNameOf(o) == a.className) {
        a.pin.Pin(o);
        a.obj = o;
        a.idx = R::InternalIndexOf(o);
        if (!a.logged) { a.logged = true; UE_LOGI("ki_fx: %ls loaded (%p)", a.path, o); }
        return o;
    }
    if (!a.missLogged) {
        a.missLogged = true;
        UE_LOGW("ki_fx: %ls not loaded -- that part of the ki FX is off (retried)", a.path);
    }
    return nullptr;
}

void* g_gsCdo = nullptr;
void* g_attachedFn = nullptr;    // GameplayStatics::SpawnEmitterAttached (scs_rig's call)
void* g_shakeFn = nullptr;       // GameplayStatics::PlayWorldCameraShake
void* g_deactivateFn = nullptr;  // ActorComponent::Deactivate
void* g_scaleFn = nullptr;       // SceneComponent::SetRelativeScale3D

bool ResolveFns() {
    if (!g_gsCdo) g_gsCdo = R::FindClassDefaultObject(L"GameplayStatics");
    if (g_gsCdo && (!g_attachedFn || !g_shakeFn)) {
        if (void* cls = R::ClassOf(g_gsCdo)) {
            if (!g_attachedFn) g_attachedFn = R::FindFunction(cls, L"SpawnEmitterAttached");
            if (!g_shakeFn) g_shakeFn = R::FindFunction(cls, L"PlayWorldCameraShake");
        }
    }
    if (!g_deactivateFn) if (void* c = R::FindClass(L"ActorComponent")) g_deactivateFn = R::FindFunction(c, L"Deactivate");
    if (!g_scaleFn) if (void* c = R::FindClass(L"SceneComponent")) g_scaleFn = R::FindFunction(c, L"SetRelativeScale3D");
    static bool s_said = false;
    if ((!g_gsCdo || !g_attachedFn) && !s_said) {
        s_said = true;
        UE_LOGW("ki_fx: GameplayStatics.SpawnEmitterAttached not found -- the attached ki FX are off");
    }
    return g_gsCdo && g_attachedFn;
}

// arirshipappear_c's call: no socket, keep-relative, auto-destroy once it is deactivated and done.
void* SpawnAttached(void* attachTo, void* tmpl, const FVector& loc, float scale) {
    if (!tmpl || !attachTo || !R::IsLive(attachTo) || !ResolveFns()) return nullptr;
    ue_wrap::ParamFrame f(g_attachedFn);
    if (!f.valid()) return nullptr;
    const R::FName none{};
    const FRotator rot{};
    const FVector s{scale, scale, scale};
    f.Set<void*>(L"EmitterTemplate", tmpl);
    f.Set<void*>(L"AttachToComponent", attachTo);
    f.SetRaw(L"AttachPointName", &none, sizeof(none));
    f.SetRaw(L"Location", &loc, sizeof(loc));
    f.SetRaw(L"Rotation", &rot, sizeof(rot));
    f.SetRaw(L"Scale", &s, sizeof(s));
    f.Set<uint8_t>(L"LocationType", 0);   // EAttachLocation::KeepRelativeOffset
    f.Set<bool>(L"bAutoDestroy", true);
    f.Set<uint8_t>(L"PoolingMethod", 0);  // EPSCPoolMethod::None
    f.Set<bool>(L"bAutoActivate", true);
    if (!ue_wrap::Call(g_gsCdo, f)) return nullptr;
    void* comp = f.Get<void*>(L"ReturnValue");
    return comp && R::IsLive(comp) ? comp : nullptr;
}

// A spawned component, compared and called only while its slot still holds it.
struct Comp {
    void* obj = nullptr;
    int32_t idx = -1;
    void Set(void* o) { obj = o; idx = o ? R::InternalIndexOf(o) : -1; }
    void* Live() const { return obj && R::IsLiveByIndex(obj, idx) ? obj : nullptr; }
};

// Deactivate: the emitters stop spawning and the particles already out fade; bAutoDestroy then removes it.
void FadeOut(Comp& c) {
    if (void* o = c.Live()) {
        if (g_deactivateFn) {
            ue_wrap::ParamFrame f(g_deactivateFn);
            if (f.valid()) ue_wrap::Call(o, f);
        }
    }
    c = Comp{};
}

void SetScale(Comp& c, float scale) {
    void* o = c.Live();
    if (!o || !g_scaleFn) return;
    ue_wrap::ParamFrame f(g_scaleFn);
    if (!f.valid()) return;
    const FVector s{scale, scale, scale};
    f.SetRaw(L"NewScale3D", &s, sizeof(s));
    ue_wrap::Call(o, f);
}

// One running charge per body (the local player and every puppet).
struct Charge {
    void* actor = nullptr;
    int32_t actorIdx = -1;
    int64_t startMs = 0;
    bool hold = false;   // KiAura's: no kChargeMaxMs timeout
    Comp air, power;
};
constexpr int kMaxCharges = 12;
Charge g_charges[kMaxCharges];

// The burst's attached waves, put out after kWaveMs.
struct Timed {
    Comp comp;
    int64_t endMs = 0;
};
constexpr int kMaxTimed = 12;
Timed g_timed[kMaxTimed];

bool SameActor(const Charge& c, void* actor) { return c.actor && c.actor == actor && R::IsLiveByIndex(c.actor, c.actorIdx); }

void EndCharge(Charge& c) {
    FadeOut(c.air);
    FadeOut(c.power);
    c = Charge{};
}

// The ground under the body: a trace down from the actor's location, else the capsule's half height below it.
bool Feet(void* actor, FVector& out) {
    FVector loc{};
    if (!E::TryGetActorLocation(actor, loc)) return false;
    if (!std::isfinite(loc.X) || !std::isfinite(loc.Y) || !std::isfinite(loc.Z)) return false;
    out = FVector{loc.X, loc.Y, loc.Z - kFeetFallback};
    ue_wrap::trace::Hit h;
    const FVector down{loc.X, loc.Y, loc.Z - kFeetTraceDown};
    if (ue_wrap::trace::LineHitStatDyn(actor, loc, down, &h) && h.blocked && std::isfinite(h.point.Z)) out = h.point;
    return true;
}

void AtFeet(void* actor, const FVector& feet, void* tmpl, float scale) {
    if (tmpl) coop::goku_quirks::SpawnFxAt(actor, tmpl, feet, FRotator{}, scale);
}

void Shake(void* actor, const FVector& at, float inner = kShakeInner, float outer = kShakeOuter) {
    if (!ResolveFns() || !g_shakeFn) return;
    void* cls = Load(g_shake);
    if (!cls) cls = Load(g_shakeAlt);
    if (!cls) return;
    ue_wrap::ParamFrame f(g_shakeFn);
    if (!f.valid()) return;
    f.Set<void*>(L"WorldContextObject", actor);
    f.Set<void*>(L"Shake", cls);
    f.SetRaw(L"Epicenter", &at, sizeof(at));
    f.Set<float>(L"InnerRadius", inner);
    f.Set<float>(L"OuterRadius", outer);
    f.Set<float>(L"Falloff", kShakeFalloff);
    f.Set<bool>(L"bOrientShakeTowardsEpicenter", false);
    ue_wrap::Call(g_gsCdo, f);
}

}  // namespace

void KiCharge(void* actor, void* attachTo, bool on) {
    UE_ASSERT_GAME_THREAD("ki_fx::KiCharge");
    if (!actor || !R::IsLive(actor)) return;
    for (Charge& c : g_charges)
        if (SameActor(c, actor)) EndCharge(c);   // a restart replaces it; an "off" ends it
    if (!on) return;
    Charge* slot = nullptr;
    for (Charge& c : g_charges)
        if (!c.actor || !R::IsLiveByIndex(c.actor, c.actorIdx)) { slot = &c; break; }
    if (!slot) {   // every slot is a live charge: the oldest goes
        slot = &g_charges[0];
        for (Charge& c : g_charges)
            if (c.startMs < slot->startMs) slot = &c;
        EndCharge(*slot);
    }
    void* at = attachTo && R::IsLive(attachTo) ? attachTo : E::RootComponentOf(actor);
    Charge c;
    c.actor = actor;
    c.actorIdx = R::InternalIndexOf(actor);
    c.startMs = NowMs();
    if (at) {
        c.air.Set(SpawnAttached(at, Load(g_air), FVector{}, kAirScale));
        c.power.Set(SpawnAttached(at, Load(g_power), FVector{}, kPowerScale));
    }
    *slot = c;
    FVector feet{};
    if (Feet(actor, feet)) AtFeet(actor, feet, Load(g_lift), kDebrisScale);
    static int s_logs = 0;
    if (s_logs < 6) {
        ++s_logs;
        UE_LOGI("ki_fx: charge on %p (air %p, power %p, attached to %p)", actor, c.air.obj, c.power.obj, at);
    }
}

void KiAura(void* actor, float upCm, bool on, bool white) {
    UE_ASSERT_GAME_THREAD("ki_fx::KiAura");
    if (!actor || !R::IsLive(actor)) return;
    for (Charge& c : g_charges)
        if (SameActor(c, actor)) EndCharge(c);
    if (!on) return;
    Charge* slot = nullptr;
    for (Charge& c : g_charges)
        if (!c.actor || !R::IsLiveByIndex(c.actor, c.actorIdx)) { slot = &c; break; }
    if (!slot) {
        slot = &g_charges[0];
        for (Charge& c : g_charges)
            if (c.startMs < slot->startMs) slot = &c;
        EndCharge(*slot);
    }
    Charge c;
    c.actor = actor;
    c.actorIdx = R::InternalIndexOf(actor);
    c.startMs = NowMs();
    c.hold = true;
    if (void* at = E::RootComponentOf(actor)) {
        const FVector up{0.f, 0.f, std::isfinite(upCm) ? upCm : 0.f};
        c.air.Set(SpawnAttached(at, Load(g_air), up, white ? kAirScale * 1.6f : kAirScale));
        if (!white) c.power.Set(SpawnAttached(at, Load(g_power), up, kPowerScale));
    }
    *slot = c;
    static int s_logs = 0;
    if (s_logs < 6) {
        ++s_logs;
        UE_LOGI("ki_fx: aura on %p (air %p, power %p)", actor, c.air.obj, c.power.obj);
    }
}

void KiBurst(void* actor) {
    UE_ASSERT_GAME_THREAD("ki_fx::KiBurst");
    if (!actor || !R::IsLive(actor)) return;
    for (Charge& c : g_charges)
        if (SameActor(c, actor)) SetScale(c.air, kAirBurstScale);   // the wind grows as he turns
    FVector feet{};
    if (Feet(actor, feet)) {
        AtFeet(actor, feet, Load(g_lift), kDebrisScale);
        AtFeet(actor, feet, Load(g_stomp), kDebrisScale);
        AtFeet(actor, feet, coop::goku_quirks::HardGroundImpactFx(), kImpactScale);
        AtFeet(actor, feet, Load(g_warp), kWarpScale);
        Shake(actor, feet);
    }
    if (void* root = E::RootComponentOf(actor)) {
        if (void* wave = SpawnAttached(root, Load(g_wave), FVector{0.f, 0.f, kWaveZ}, kWaveScale)) {
            Timed* t = nullptr;
            for (Timed& x : g_timed)
                if (!x.comp.Live()) { t = &x; break; }
            if (!t) { t = &g_timed[0]; FadeOut(t->comp); }
            t->comp.Set(wave);
            t->endMs = NowMs() + kWaveMs;
        }
    }
    static int s_logs = 0;
    if (s_logs < 6) { ++s_logs; UE_LOGI("ki_fx: burst on %p", actor); }
}

void KiQuake(void* worldCtx, float x, float y, float z, float outerCm, float dustScale) {
    UE_ASSERT_GAME_THREAD("ki_fx::KiQuake");
    if (!worldCtx || !R::IsLive(worldCtx) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    const FVector at{x, y, z};
    if (dustScale > 0.f) {
        AtFeet(worldCtx, at, Load(g_lift), kDebrisScale * dustScale);
        AtFeet(worldCtx, at, Load(g_stomp), kDebrisScale * dustScale);
        AtFeet(worldCtx, at, coop::goku_quirks::HardGroundImpactFx(), kImpactScale * dustScale);
    }
    const float outer = outerCm > kShakeInner + 1.f ? outerCm : kShakeOuter;
    Shake(worldCtx, at, kShakeInner, outer);
    static int s_logs = 0;
    if (s_logs < 6) { ++s_logs; UE_LOGI("ki_fx: quake at (%.0f, %.0f, %.0f), shake to %.0f cm", x, y, z, outer); }
}

void Tick() {
    UE_ASSERT_GAME_THREAD("ki_fx::Tick");
    const int64_t now = NowMs();
    for (Charge& c : g_charges) {
        if (!c.actor) continue;
        if (!R::IsLiveByIndex(c.actor, c.actorIdx)) { EndCharge(c); continue; }   // its components went with it
        if (!c.hold && now - c.startMs >= kChargeMaxMs) EndCharge(c);
    }
    for (Timed& t : g_timed) {
        if (!t.comp.obj) continue;
        if (!t.comp.Live()) { t = Timed{}; continue; }
        if (now >= t.endMs) { FadeOut(t.comp); t = Timed{}; }
    }
}

}  // namespace coop::ki_fx
