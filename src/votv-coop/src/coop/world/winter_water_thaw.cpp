// coop/world/winter_water_thaw.cpp -- see coop/world/winter_water_thaw.h.

#include "coop/world/winter_water_thaw.h"

#include "coop/config/config.h"
#include "coop/net/net_clock.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/winter_water.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace coop::winter_water_thaw {
namespace {

namespace WW = ue_wrap::winter_water;
namespace R = ue_wrap::reflection;
namespace WI = ue_wrap::world_identity;

constexpr uint64_t kStepMs = 1000;
constexpr int32_t kMaxVolumes = 512;

uint64_t g_nextMs = 0;
uint32_t g_worldGen = 0;  // the world the state below belongs to
bool g_applied = false;   // this world's river ribbon and water sounds were put back by this module
// The volumes this module thawed in this world, held weakly (slot and serial), for the switch turned off.
std::vector<std::pair<int32_t, int32_t>> g_thawed;

void ForgetWorld() {
    g_applied = false;
    g_thawed.clear();
}

// freeze(false) on every volume still frozen; the count thawed.
int32_t ThawVolumes() {
    void* volumes[kMaxVolumes];
    const int32_t n = WW::CollectWaterVolumes(volumes, kMaxVolumes);
    int32_t thawed = 0;
    for (int32_t i = 0; i < n; ++i) {
        bool frozen = false;
        if (!WW::ReadFrozen(volumes[i], frozen) || !frozen) continue;
        if (!WW::CallFreeze(volumes[i], false)) continue;
        const int32_t idx = R::InternalIndexOf(volumes[i]);
        g_thawed.emplace_back(idx, R::AllocateSlotSerial(idx));
        ++thawed;
    }
    return thawed;
}

// The winter calls again, on what this module changed: the switch was turned off while winter holds.
void Refreeze() {
    int32_t frozen = 0;
    for (const auto& w : g_thawed) {
        void* v = R::ResolveWeakObject(w.first, w.second);
        if (v && WW::CallFreeze(v, true)) ++frozen;
    }
    const int32_t river = WW::SetRiverVisible(false);
    const int32_t sounds = WW::SetWaterSoundsActive(false);
    UE_LOGI("winter_water_thaw: net.winter_liquid_water off in winter -- the water is frozen again as the season left "
            "it (%d volume(s) refrozen, %d river mesh(es) hidden, %d water sound(s) stopped)", frozen, river, sounds);
    ForgetWorld();
}

}  // namespace

void Tick() {
    const uint64_t now = coop::net::NowMs();
    if (now < g_nextMs) return;
    g_nextMs = now + kStepMs;

    const uint32_t gen = WI::Generation();
    if (gen != g_worldGen) {
        g_worldGen = gen;
        ForgetWorld();
    }
    if (WI::CurrentWorldKind() != WI::WorldKind::Gameplay) return;

    // False before the gamemode stands; isWinter itself stays false until "Update Season" has run, and the freeze
    // follows it inside the same call, so a true read means the season's water work is done.
    bool winter = false;
    if (!WW::ReadIsWinter(winter) || !winter) return;

    const bool liquid = coop::config::ResolveFlag(::coop::config_registry::rows::net_winter_liquid_water);
    if (!liquid) {
        if (g_applied || !g_thawed.empty()) Refreeze();
        return;
    }

    const int32_t thawed = ThawVolumes();
    if (!g_applied) {
        g_applied = true;
        const int32_t river = WW::SetRiverVisible(true);
        const int32_t sounds = WW::SetWaterSoundsActive(true);
        UE_LOGI("winter_water_thaw: winter -- the water is liquid (net.winter_liquid_water): %d volume(s) thawed, "
                "%d river mesh(es) shown, %d water sound(s) started; snow and the winter ambience stay", thawed, river,
                sounds);
    } else if (thawed > 0) {
        UE_LOGI("winter_water_thaw: %d more volume(s) thawed", thawed);
    }
}

void OnDisconnect() { g_nextMs = 0; }

}  // namespace coop::winter_water_thaw
