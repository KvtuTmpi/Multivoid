// coop/interactables/atv_engine_mirror.cpp -- the engine sound of an ATV another peer drives. The game starts it
// only from the driver's own mount and input, so a mirror is silent unless this lane drives the game's own
// components from the wire (ue_wrap/devices/atv_engine_audio.h). Level-driven from every applied syncer block, so
// a lost edge cannot leave it on; the speed mapping is this lane's own, since the throttle is not on the wire.
// Declared in coop/interactables/atv_sync_internal.h. Game thread.

#include "coop/interactables/atv_sync_internal.h"

#include "coop/net/protocol.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/atv_engine_audio.h"

#include <cmath>
#include <cstdint>

namespace coop::atv_sync {
namespace {

namespace R = ue_wrap::reflection;
namespace A = ue_wrap::atv;
namespace EA = ue_wrap::atv_engine_audio;

constexpr float    kEngineFullSpeed = 1500.f;  // cm/s at which the loop reaches the game's full pitch
constexpr uint64_t kEngineStaleMs   = 3000;    // a driven stream is 20 Hz: this long without a block is a stopped one
constexpr uint64_t kEngineStallMs   = 1000;    // a longer gap between Ticks is a stall of this machine
constexpr uint64_t kEngineCheckMs   = 250;     // how often a running loop is asked whether it still plays
constexpr uint64_t kEngineLoadMs    = 500;     // the load is written again this often: the game's timelines write it too

uint64_t g_lastTickMs = 0;  // the previous Tick that reached the entries

void Forget(AtvEntry& e) {
    e.engineOn = false;
    e.engineActor = nullptr;
    e.engineIdx = -1;
    e.engineLoad = -1.f;
}

}  // namespace

void StopMirrorEngine(AtvEntry& e, bool stopCue) {
    if (e.engineOn && e.engineActor == e.actor && e.engineIdx == e.idx)
        EA::Stop(e.actor, e.engineSaved, stopCue);
    Forget(e);
}

void ReleaseMirrorEngine(AtvEntry& e) {
    if (e.engineOn && R::IsLiveByIndex(e.actor, e.idx)) StopMirrorEngine(e, /*stopCue*/ false);
}

void DriveMirrorEngine(AtvEntry& e, const coop::net::AtvStatePayload& p, uint64_t nowMs) {
    // The headlights follow the writer: applied on a change, and looked at again every two seconds.
    {
        const int8_t want = (p.stateBits & coop::net::kAtvLights) != 0 ? 1 : 0;
        const bool due = nowMs > e.mirrorLightsMs && nowMs - e.mirrorLightsMs >= 2000;
        if (want != e.mirrorLights || due) {
            e.mirrorLights = want;
            e.mirrorLightsMs = nowMs;
            if (EA::Lights(e.actor) != (want != 0) && EA::SetLights(e.actor, want != 0)) {
                static int sN = 0;
                if (sN < 8) { ++sN; UE_LOGI("atv: lights -- a mirror's headlights set %s from the wire", want ? "ON" : "OFF"); }
            }
        }
    }
    if (e.engineOn && (e.engineActor != e.actor || e.engineIdx != e.idx)) {   // the entry repointed
        Forget(e);
        e.engineDownLatch = false;
    }
    // As on the driver: an ATV that is down starts nothing, and one that went down stays off until the next mount.
    const bool driven = (p.stateBits & 0x1) != 0;
    if (!driven) {
        e.engineDownLatch = false;
    } else if (!e.engineDownLatch && EA::IsDown(e.actor)) {
        e.engineDownLatch = true;
        static bool sSaid = false;
        if (!sSaid) { sSaid = true;
            UE_LOGI("atv: engine sound -- a driven ATV is down on this copy; its engine stays off until the next mount "
                    "(said once)"); }
    }
    if (!driven || e.engineDownLatch) {
        // A down ATV's own events play the stop sound where the game has one.
        if (e.engineOn) StopMirrorEngine(e, /*stopCue*/ !driven);
        return;
    }
    if (!e.engineOn) {
        if (!EA::Start(e.actor, e.engineSaved)) return;
        e.engineOn = true;
        e.engineActor = e.actor;
        e.engineIdx = e.idx;
        e.engineLoad = -1.f;
        e.engineCheckMs = nowMs;
    } else if (nowMs > e.engineCheckMs && nowMs - e.engineCheckMs >= kEngineCheckMs) {
        e.engineCheckMs = nowMs;
        if (!EA::LoopActive(e.actor)) {   // the ATV's own tick turned it off
            EA::Reassert(e.actor);
            e.engineLoad = -1.f;
        }
    }
    e.engineMs = nowMs;
    const float speed = Len(ue_wrap::FVector{p.linVelX, p.linVelY, p.linVelZ});
    float load = std::isfinite(speed) ? speed / kEngineFullSpeed : 0.f;
    if (load > 1.f) load = 1.f;
    const bool due = nowMs > e.engineLoadMs && nowMs - e.engineLoadMs >= kEngineLoadMs;
    if (e.engineLoad < 0.f || due || std::fabs(load - e.engineLoad) >= 0.02f) {
        e.engineLoad = load;
        e.engineLoadMs = nowMs;
        EA::SetLoad(e.actor, load);
    }
}

uint64_t MirrorEngineStall(uint64_t nowMs) {
    const uint64_t gap = g_lastTickMs != 0 && nowMs > g_lastTickMs ? nowMs - g_lastTickMs : 0;
    g_lastTickMs = nowMs;
    return gap > kEngineStallMs ? gap : 0;
}

void TickMirrorEngine(AtvEntry& e, bool syncs, uint64_t nowMs, uint64_t stallMs) {
    if (!e.engineOn) return;
    e.engineMs += stallMs;   // a stall of this machine is not the driver's silence
    if (syncs) {
        // This machine writes the ATV now. Its own player's mount owns the components, so they are left alone;
        // otherwise the sound this lane started ends.
        if (A::IsDriven(e.actor)) Forget(e);
        else StopMirrorEngine(e, /*stopCue*/ false);
    } else if (nowMs > e.engineMs && nowMs - e.engineMs > kEngineStaleMs) {
        StopMirrorEngine(e, /*stopCue*/ true);
    }
}

void ResetMirrorEngineClock() { g_lastTickMs = 0; }

}  // namespace coop::atv_sync
