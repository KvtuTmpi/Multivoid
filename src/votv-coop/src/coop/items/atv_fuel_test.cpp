// coop/items/atv_fuel_test.cpp -- env-gated (VOTVCOOP_ATV_FUEL_TEST=1) two-copy check that a client's refuel and repair
// of the ATV reach the host. Host: empties the parked ATV to fuel 10 / health 30 and logs its own copy's numbers.
// Client: pours a fresh gas can and runs a fresh toolbox's fix on its copy through the ATV's own gascanFuel/toolboxFix,
// as the player's hand would. Off by default; nothing runs without the variable.

#include "coop/items/atv_fuel_test.h"

#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/roster.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/atv_condition.h"
#include "coop/player/remote_player.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/world_singleton.h"

#include <cmath>
#include <cstdlib>
#include <cwchar>

namespace coop::atv_fuel_test {
namespace {
namespace R = ue_wrap::reflection;
namespace AC = ue_wrap::atv_condition;
namespace E = ue_wrap::engine;

int g_on = -1;
int g_frames = 0;

void* FindAtv() {
    for (void* a : R::FindObjectsByClass(L"ATV_C"))
        if (R::IsLive(a)) return a;
    return nullptr;
}

void* SpawnProp(const wchar_t* name) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* fn = gm ? R::FindFunction(R::ClassOf(gm), L"spawnPropThroughGamemode") : nullptr;
    void* me = coop::players::Registry::Get().Local();
    ue_wrap::FVector at{};
    if (!fn || !me || !ue_wrap::engine::TryGetActorLocation(me, at)) return nullptr;
    ue_wrap::ParamFrame f(fn);
    const R::FName row = ue_wrap::fname_utils::StringToFName(name);
    const ue_wrap::FTransform xform = ue_wrap::MakeTransform(ue_wrap::FVector{at.X + 120.f, at.Y, at.Z + 40.f});
    if (f.valid() && f.SetRaw(L"prop", &row, sizeof(row)) && f.SetRaw(L"InputPin", &xform, sizeof(xform)) &&
        f.Set<int32_t>(L"Amount", 1) && ue_wrap::Call(gm, f))
        return f.Get<void*>(L"actor ");
    return nullptr;
}

void Say(const char* what) {
    void* atv = FindAtv();
    AC::Snapshot s;
    if (atv && AC::Read(atv, s))
        UE_LOGI("atv_fuel_test: %c %s -- ATV %p fuel=%.1f health=%.1f", coop::roster::LocalIsHost() ? 'H' : 'C', what,
                atv, s.fuel, s.health);
    else
        UE_LOGI("atv_fuel_test: %c %s -- no ATV readable (atv=%p)", coop::roster::LocalIsHost() ? 'H' : 'C', what, atv);
}

void* Held() {
    void* me = coop::players::Registry::Get().Local();
    const int32_t off = me ? R::FindPropertyOffset(R::ClassOf(me), L"holdingActor_main") : -1;
    return off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(me) + off) : nullptr;
}

bool Hold(void* obj) {
    void* me = coop::players::Registry::Get().Local();
    void* qh = me ? R::FindFunction(R::ClassOf(me), L"Quick Hold Object") : nullptr;
    if (!qh || !obj) return false;
    ue_wrap::ParamFrame f(qh);
    return f.valid() && f.Set<void*>(L"Object", obj) && ue_wrap::Call(me, f);
}

bool CallOn(void* atv, const wchar_t* fnName, void* item) {
    void* fn = R::FindFunction(R::ClassOf(atv), fnName);
    if (!fn || !item) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (std::wcscmp(fnName, L"gascanFuel") == 0) {
        if (!f.Set<void*>(L"gascan", item) || !f.Set<void*>(L"Player", coop::players::Registry::Get().Local()))
            return false;
    } else if (!f.Set<void*>(L"toolbox", item)) {
        return false;
    }
    return ue_wrap::Call(atv, f);
}
}  // namespace

// K2_SetWorldLocation on the actor's root component with bTeleport, so a simulating body jumps without a sweep.
static bool MoveBody(void* actor, const ue_wrap::FVector& at) {
    static void* s_getRoot = nullptr;
    static void* s_setLoc = nullptr;
    if (!s_getRoot) if (void* ac = R::FindClass(L"Actor")) s_getRoot = R::FindFunction(ac, L"K2_GetRootComponent");
    if (!s_setLoc) if (void* sc = R::FindClass(L"SceneComponent")) s_setLoc = R::FindFunction(sc, L"K2_SetWorldLocation");
    if (!s_getRoot || !s_setLoc) return false;
    ue_wrap::ParamFrame rc(s_getRoot);
    if (!rc.valid() || !ue_wrap::Call(actor, rc)) return false;
    void* root = rc.Get<void*>(L"ReturnValue");
    if (!root) return false;
    ue_wrap::ParamFrame f(s_setLoc);
    if (!f.valid()) return false;
    f.Set<ue_wrap::FVector>(L"NewLocation", at);
    f.Set<bool>(L"bSweep", false);
    f.Set<bool>(L"bTeleport", true);
    return ue_wrap::Call(root, f);
}

void Tick() {
    if (g_on < 0) { const char* e = std::getenv("VOTVCOOP_ATV_FUEL_TEST"); g_on = (e && e[0] == '1') ? 1 : 0; }
    if (!g_on || !coop::players::Registry::Get().Local()) return;
    const int t = ++g_frames;   // ~120 per second
    const bool host = coop::roster::LocalIsHost();
    // Bring the ATV beside the client's body (3 m off, a little up) every 5 s until the fix, so the client's adds are
    // within the host's reach. Moving the actor did nothing in rounds 4 and 5 (set-location reverted, teleport refused):
    // the ATV's physics body is its root component, so that is what gets moved.
    if (host && t >= 120 * 25 && t <= 120 * 120 && t % (120 * 5) == 0) {
        void* atv = FindAtv();
        if (auto* rp = coop::players::Registry::Get().Puppet(1); atv && rp && rp->valid() && rp->GetActor()) {
            ue_wrap::FVector at{}, now{};
            if (E::TryGetActorLocation(rp->GetActor(), at)) {
                at.X += 300.f; at.Z += 60.f;
                const bool ok = MoveBody(atv, at);
                E::TryGetActorLocation(atv, now);
                const float dx = now.X - at.X + 300.f, dy = now.Y - at.Y, dz = now.Z - at.Z + 60.f;
                UE_LOGI("atv_fuel_test: H moved the ATV beside the client -> %d (now %.0f uu from the client)", ok ? 1 : 0,
                        std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        }
    }
    if (host && t == 120 * 25) {
        void* atv = FindAtv();
        AC::Snapshot s;
        if (atv && AC::Read(atv, s)) {
            s.fuel = 10.f;
            s.health = 30.f;
            const bool ok = AC::WriteAccumulators(atv, s) && AC::CallVerb(atv, AC::Verb::UpdHealth);
            UE_LOGI("atv_fuel_test: H set the ATV to fuel 10 / health 30 -> %d", ok ? 1 : 0);
        }
        Say("after the host's set");
    }
    // Client: hold a fresh can (the host checks the sender's hand), pour it, then hold a toolbox and run the fix.
    static int s_pourAt = 0;
    if (!host && !s_pourAt && t >= 120 * 30 && t % 120 == 0) {
        void* atv = FindAtv();
        AC::Snapshot s;
        if (atv && AC::Read(atv, s) && s.fuel < 15.f && s.health < 35.f) {
            // The host brought the ATV beside this player (it refuses an add from out of reach). Moving the player to
            // the ATV instead clipped it into the map and the game sent it to the Backrooms (12-10 round 3).
            s_pourAt = t + 120 * 3;
        }
    }
    if (!host && s_pourAt && t == s_pourAt) {
        Say("before the pour");
        UE_LOGI("atv_fuel_test: C hold gascan -> %d", Hold(SpawnProp(L"gascan")) ? 1 : 0);
    }
    if (!host && s_pourAt && t == s_pourAt + 120 * 3) {
        void* atv = FindAtv();
        void* can = Held();
        UE_LOGI("atv_fuel_test: C held %ls gascanFuel -> %d", can ? R::ClassNameOf(can).c_str() : L"none",
                atv && CallOn(atv, L"gascanFuel", can) ? 1 : 0);
        Say("after the pour");
    }
    if (!host && s_pourAt && t == s_pourAt + 120 * 6)
        UE_LOGI("atv_fuel_test: C hold toolbox -> %d", Hold(SpawnProp(L"toolbox")) ? 1 : 0);
    if (!host && s_pourAt && t == s_pourAt + 120 * 9) {
        void* atv = FindAtv();
        void* box = Held();
        UE_LOGI("atv_fuel_test: C held %ls toolboxFix -> %d", box ? R::ClassNameOf(box).c_str() : L"none",
                atv && CallOn(atv, L"toolboxFix", box) ? 1 : 0);
        Say("after the fix");
    }
    if (t % (120 * 5) == 0 && t >= 120 * 25) Say("every 5 s");
    if ((host && t == 120 * 150) || (!host && s_pourAt && t == s_pourAt + 120 * 35))
        UE_LOGI("atv_fuel_test: %c TEST DONE", host ? 'H' : 'C');
}

}  // namespace coop::atv_fuel_test
