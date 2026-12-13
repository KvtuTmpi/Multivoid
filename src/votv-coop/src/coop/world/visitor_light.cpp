// coop/world/visitor_light.cpp -- see coop/world/visitor_light.h.
//
// Reused (template rule): skin_effects' Super Saiyan glow (scs_rig's deferred PointLightComponent add, shadows off,
// kept by actor and checked live by index); the flashlight lane's SetSceneComponentVisibility for on and off;
// daynightcycle::ReadTimeZ for the hour.

#include "coop/world/visitor_light.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/scs_rig.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace coop::visitor_light {
namespace {

namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace DNC = ue_wrap::daynightcycle;

// ---- Kam's tuning block: every visitor's light comes from these ----
// Brightness, in the game's own (unitless) light scale: VotV's printed lamp defaults to 5000 (lamp_intensity=5000)
// and the Super Saiyan glow runs 8000; half a lamp is a soft fill that shows him without lighting up the yard.
constexpr float kIntensity = 2500.f;
// Reach in cm: about 4.5 m, enough for his whole body and a little ground around him.
constexpr float kRadiusCm = 450.f;
// Colour, FColor bytes as 0xAARRGGBB: a warm white of about 4200 K (R 255, G 205, B 160).
constexpr uint32_t kColor = 0xFFFFCDA0u;
// Where it sits: this far in front of his chest, and this far above it (world cm).
constexpr float kAheadCm = 100.f;
constexpr float kAboveChestCm = 20.f;
// Night, by the game's hour (timeZ.X): on from kNightFromHour:00 until kNightUntilHour:00.
constexpr int32_t kNightFromHour = 19;
constexpr int32_t kNightUntilHour = 7;
// ---- end of the tuning block ----

constexpr float kPi = 3.14159265358979f;

struct Light {
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    int32_t compIdx = -1;
    int on = -1;   // -1 not set yet, 0 off, 1 on
};
std::vector<Light> g_lights;
int64_t g_nextCheck = 0;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// True at night by the game's hour; true too when the clock does not read (a light by day is the cheap failure).
bool NightNow() {
    int32_t h = 0, m = 0, d = 0;
    if (!DNC::ReadTimeZ(h, m, d)) return true;
    return h >= kNightFromHour || h < kNightUntilHour;
}

void Switch(Light& l, bool on) {
    if (l.on == (on ? 1 : 0)) return;
    if (E::SetSceneComponentVisibility(l.comp, on, false)) {
        l.on = on ? 1 : 0;
        UE_LOGI("visitor_light: %s on %p", on ? "on (night)" : "off (day)", l.actor);
    }
}

}  // namespace

void Attach(void* actor, void* rootComp, float chestAboveFeetCm, float feetUnderOriginCm, float scale,
            float yawOffsetDeg) {
    if (!actor || !rootComp) return;
    for (const Light& l : g_lights)
        if (l.actor == actor && R::IsLiveByIndex(l.actor, l.actorIdx)) return;
    const float s = scale > 0.01f ? scale : 1.f;
    // His forward in the actor's own frame: the actor is turned yawOffsetDeg from his forward, so it is that turn
    // undone (-90 -> +Y). The offsets are divided by the scale, since the root component carries it.
    const float back = -yawOffsetDeg * kPi / 180.f;
    const float relX = std::cos(back) * kAheadCm / s;
    const float relY = std::sin(back) * kAheadCm / s;
    const float relZ = (chestAboveFeetCm + kAboveChestCm - feetUnderOriginCm) / s;
    void* c = ue_wrap::scs_rig::AddGlowLightAt(actor, rootComp, kColor, kIntensity, kRadiusCm, relX, relY, relZ);
    if (!c) {
        UE_LOGW("visitor_light: the light could not be added to %p", actor);
        return;
    }
    Light l{actor, R::InternalIndexOf(actor), c, R::InternalIndexOf(c), -1};
    Switch(l, NightNow());
    g_lights.push_back(l);
    UE_LOGI("visitor_light: light on visitor %p at (%.0f,%.0f,%.0f) local, intensity %.0f radius %.0f, %s", actor,
            relX, relY, relZ, kIntensity, kRadiusCm, l.on == 1 ? "night: on" : "day: off");
}

void Tick() {
    if (g_lights.empty()) return;
    const int64_t now = NowMs();
    if (now < g_nextCheck) return;
    g_nextCheck = now + 1000;
    const bool night = NightNow();
    for (size_t i = 0; i < g_lights.size();) {
        Light& l = g_lights[i];
        if (!R::IsLiveByIndex(l.actor, l.actorIdx) || !R::IsLiveByIndex(l.comp, l.compIdx)) {
            g_lights[i] = g_lights.back();
            g_lights.pop_back();
            continue;
        }
        Switch(l, night);
        ++i;
    }
}

void SetShare(void* actor, float share) {
    if (!actor) return;
    const float k = std::clamp(share, 0.f, 1.f);
    for (const Light& l : g_lights)
        if (l.actor == actor && R::IsLiveByIndex(l.actor, l.actorIdx) && R::IsLiveByIndex(l.comp, l.compIdx))
            E::SetLightIntensity(l.comp, kIntensity * k);
}

}  // namespace coop::visitor_light
