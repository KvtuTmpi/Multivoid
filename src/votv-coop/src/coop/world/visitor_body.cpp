// coop/world/visitor_body.cpp -- see coop/world/visitor_body.h.
//
// Reused (template rule): vegeta_drop's AddRadarBlip (Actor::AddComponentByClass deferred, fields written before
// FinishAddComponent), engine_attach's SetComponentCollisionEnabled, reflection's FindPropertyOffset /
// FindBoolProperty for the capsule's size and its navigation flag.

#include "coop/world/visitor_body.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"

#include <cstring>

namespace coop::visitor_body {
namespace {

namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace P = ue_wrap::profile;

// ECollisionChannel / ECollisionResponse values (EngineTypes.h).
constexpr uint8_t kChWorldStatic = 0;
constexpr uint8_t kChWorldDynamic = 1;
constexpr uint8_t kChPawn = 2;
constexpr uint8_t kChVisibility = 3;
constexpr uint8_t kChCamera = 4;
constexpr uint8_t kRespIgnore = 0;
constexpr uint8_t kRespBlock = 2;

void* PrimFn(const wchar_t* name) {
    void* cls = R::FindClass(L"PrimitiveComponent");
    return cls ? R::FindFunction(cls, name) : nullptr;
}

bool CallU8(void* comp, const wchar_t* fnName, const wchar_t* p1, uint8_t v1, const wchar_t* p2 = nullptr,
            uint8_t v2 = 0) {
    void* fn = PrimFn(fnName);
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid() || !f.Set<uint8_t>(p1, v1)) return false;
    if (p2 && !f.Set<uint8_t>(p2, v2)) return false;
    return ue_wrap::Call(comp, f);
}

}  // namespace

Body Add(void* actor, void* rootComp, float radiusCm, float halfHeightCm, float feetUnderOriginCm, float scale,
         bool host) {
    Body b;
    if (!actor || !rootComp) return b;
    static void* s_add = nullptr, *s_fin = nullptr;
    if (!s_add || !s_fin)
        if (void* ac = R::FindClass(P::name::ActorClassName)) {
            s_add = R::FindFunction(ac, P::name::AddComponentByClassFn);
            s_fin = R::FindFunction(ac, P::name::FinishAddComponentFn);
        }
    void* cls = R::FindClass(L"CapsuleComponent");
    if (!s_add || !s_fin || !cls) {
        UE_LOGW("visitor_body: no capsule (add=%p finish=%p CapsuleComponent=%p)", s_add, s_fin, cls);
        return b;
    }
    const float s = scale > 0.01f ? scale : 1.f;
    ue_wrap::FTransform rel{};
    rel.RotW = 1.f;
    rel.SX = rel.SY = rel.SZ = 1.f;
    rel.TZ = (halfHeightCm - feetUnderOriginCm) / s;   // its centre: half his height over his feet
    ue_wrap::ParamFrame add(s_add);
    if (!add.valid() || !add.Set<void*>(L"Class", cls)) return b;
    add.Set<bool>(L"bManualAttachment", false);   // the finish attaches it to the root (his mesh)
    add.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    add.Set<bool>(L"bDeferredFinish", true);
    void* comp = ue_wrap::Call(actor, add) ? add.Get<void*>(L"ReturnValue") : nullptr;
    if (!comp || !R::IsLive(comp)) {
        UE_LOGW("visitor_body: no capsule -- AddComponentByClass made none");
        return b;
    }
    // Its size and flags before it registers (the root's scale applies on top, so the size is divided by it).
    void* ccls = R::ClassOf(comp);
    const float radius = radiusCm / s, half = halfHeightCm / s;
    if (const int32_t o = R::FindPropertyOffset(ccls, L"CapsuleRadius"); o >= 0)
        std::memcpy(static_cast<uint8_t*>(comp) + o, &radius, sizeof(radius));
    if (const int32_t o = R::FindPropertyOffset(ccls, L"CapsuleHalfHeight"); o >= 0)
        std::memcpy(static_cast<uint8_t*>(comp) + o, &half, sizeof(half));
    {
        int32_t o = -1;
        uint8_t mask = 0;
        if (R::FindBoolProperty(ccls, L"bCanEverAffectNavigation", o, mask) && o >= 0)
            static_cast<uint8_t*>(comp)[o] &= static_cast<uint8_t>(~mask);
    }
    ue_wrap::ParamFrame fin(s_fin);
    fin.Set<void*>(L"Component", comp);
    fin.Set<bool>(L"bManualAttachment", false);
    fin.SetRaw(L"RelativeTransform", &rel, sizeof(rel));
    ue_wrap::Call(actor, fin);
    // Off until the visitor says he stands; then who it blocks.
    E::SetComponentCollisionEnabled(comp, 0);
    CallU8(comp, L"SetCollisionObjectType", L"Channel", kChWorldDynamic);
    CallU8(comp, L"SetCollisionResponseToAllChannels", L"NewResponse", host ? kRespBlock : kRespIgnore);
    if (!host) CallU8(comp, L"SetCollisionResponseToChannel", L"Channel", kChPawn, L"NewResponse", kRespBlock);
    CallU8(comp, L"SetCollisionResponseToChannel", L"Channel", kChVisibility, L"NewResponse", kRespIgnore);
    CallU8(comp, L"SetCollisionResponseToChannel", L"Channel", kChWorldStatic, L"NewResponse", kRespIgnore);
    CallU8(comp, L"SetCollisionResponseToChannel", L"Channel", kChCamera, L"NewResponse", kRespIgnore);
    // His mesh keeps none of its own; the actor's own flag goes on so the capsule can collide at all.
    E::SetComponentCollisionEnabled(rootComp, 0);
    E::SetActorEnableCollision(actor, true);
    b.comp = comp;
    b.idx = R::InternalIndexOf(comp);
    b.on = 0;
    UE_LOGI("visitor_body: capsule on %p (radius %.0f, half height %.0f cm, %s), off until he stands", actor, radiusCm,
            halfHeightCm, host ? "host: blocks props and players" : "client: blocks players only");
    return b;
}

void Set(Body& b, bool on) {
    if (!b.comp || b.on == (on ? 1 : 0)) return;
    if (!R::IsLiveByIndex(b.comp, b.idx)) {
        b.comp = nullptr;
        return;
    }
    if (E::SetComponentCollisionEnabled(b.comp, on ? 3 : 0)) {
        b.on = on ? 1 : 0;
        UE_LOGI("visitor_body: capsule %s", on ? "on (on the ground)" : "off (flying or gone)");
    }
}

}  // namespace coop::visitor_body
