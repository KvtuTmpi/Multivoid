// coop/player/puppet_punch.cpp -- see coop/player/puppet_punch.h.

#include "coop/player/puppet_punch.h"

#include "coop/player/goku_quirks.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/engine/engine.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

namespace coop::puppet_punch {
namespace {

namespace R = ue_wrap::reflection;
namespace P = ue_wrap::profile;

constexpr const wchar_t* kMontagePath = L"/Game/Mods/VOTVCoop/goku_punch_tp.goku_punch_tp";
constexpr int64_t kRetryMs = 10000;   // a synchronous load attempt: not on every punch while the pak is missing
// The puppet's horizontal speed (cm/s) picks the take (Kam 12-10: the standing punch froze the legs, so he glided):
// below kWalkMin the standing light/heavy, below kRunMin the *_walk sections, else the *_run ones.
constexpr float kWalkMin = 30.f;
constexpr float kRunMin  = 400.f;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

void* g_montage = nullptr;
int32_t g_montageIdx = -1;
ue_wrap::GcPin g_pin;        // loaded by path: nothing in the game references it
int64_t g_triedAt = 0;
bool g_tried = false, g_foundLogged = false, g_missLogged = false;

void* g_playFn = nullptr;    // UAnimInstance::Montage_Play
void* g_jumpFn = nullptr;    // UAnimInstance::Montage_JumpToSection
void* g_curFn = nullptr;     // UAnimInstance::Montage_GetCurrentSection: did the jump land

void* Montage() {
    if (g_montage && R::IsLiveByIndex(g_montage, g_montageIdx)) return g_montage;
    g_montage = nullptr;
    const int64_t now = NowMs();
    if (g_tried && now - g_triedAt < kRetryMs) return nullptr;
    g_tried = true;
    g_triedAt = now;
    void* m = ue_wrap::asset_load::LoadObjectByPath(kMontagePath);
    if (m && R::ClassNameOf(m) == L"AnimMontage") {
        g_pin.Pin(m);
        g_montage = m;
        g_montageIdx = R::InternalIndexOf(m);
        if (!g_foundLogged) { g_foundLogged = true; UE_LOGI("puppet_punch: goku_punch_tp loaded (%p)", m); }
        return m;
    }
    if (!g_missLogged) {
        g_missLogged = true;
        UE_LOGW("puppet_punch: goku_punch_tp not loaded (pak absent?) -- other players' punches are not shown");
    }
    return nullptr;
}

bool ResolveFns() {
    if (g_playFn && g_jumpFn) return true;
    if (void* aiCls = R::FindClass(L"AnimInstance")) {
        if (!g_playFn) g_playFn = R::FindFunction(aiCls, L"Montage_Play");
        if (!g_jumpFn) g_jumpFn = R::FindFunction(aiCls, L"Montage_JumpToSection");
        if (!g_curFn) g_curFn = R::FindFunction(aiCls, L"Montage_GetCurrentSection");
    }
    return g_playFn != nullptr;
}

void* AnimOf(void* meshComp) {
    if (!meshComp || !R::IsLive(meshComp)) return nullptr;
    void* anim = *reinterpret_cast<void**>(static_cast<uint8_t*>(meshComp) + P::off::USkeletalMesh_AnimScriptInstance);
    return anim && R::IsLive(anim) ? anim : nullptr;
}

void JumpTo(void* anim, void* montage, const R::FName& section) {
    if (!g_jumpFn) return;
    ue_wrap::ParamFrame f(g_jumpFn);
    if (!f.valid()) return;
    f.SetRaw(L"SectionName", &section, sizeof(section));
    f.Set<void*>(L"Montage", montage);
    ue_wrap::Call(anim, f);
}

// Montage_JumpToSection returns nothing and ignores a section the montage lacks, so the moving takes are checked by
// reading the current section back. False when it can't be read: the caller then keeps to the standing take.
bool IsAtSection(void* anim, void* montage, const R::FName& section) {
    if (!g_curFn) return false;
    ue_wrap::ParamFrame f(g_curFn);
    if (!f.valid()) return false;
    f.Set<void*>(L"Montage", montage);
    if (!ue_wrap::Call(anim, f)) return false;
    R::FName cur{};
    if (!f.GetRaw(L"ReturnValue", &cur, sizeof(cur))) return false;
    return cur.ComparisonIndex == section.ComparisonIndex && cur.Number == section.Number;
}

// wisp's PlayFatalityMontage: Montage_Play, then Montage_JumpToSection. A body whose skeleton the montage does not
// fit gets 0 back from Montage_Play and nothing plays; the jump is then skipped. `moving` (may be null) is tried
// first; an older pak without it (the jump does not land) gets `standing`. `usedMoving` says which one played.
bool PlayOn(void* anim, void* montage, const R::FName* moving, const R::FName& standing, bool& usedMoving) {
    usedMoving = false;
    float len = 0.f;
    {
        ue_wrap::ParamFrame f(g_playFn);
        if (!f.valid()) return false;
        f.Set<void*>(L"MontageToPlay", montage);
        f.Set<float>(L"InPlayRate", 1.0f);
        if (!ue_wrap::Call(anim, f)) return false;
        len = f.Get<float>(L"ReturnValue");
    }
    if (!(len > 0.f)) return false;
    if (moving && g_curFn) {
        JumpTo(anim, montage, *moving);
        if (IsAtSection(anim, montage, *moving)) { usedMoving = true; return true; }
    }
    JumpTo(anim, montage, standing);
    return true;
}

// --- the punch's dust ---------------------------------------------------------------------------------------------
// When the fist lands in goku_punch_tp's takes, and how far it reaches from the eye.
constexpr int64_t kLightLandMs = 167;
constexpr int64_t kHeavyLandMs = 500;
constexpr float   kReachCm     = 200.f;

// One swing per slot (a newer one replaces it), held with the puppet it was thrown by (compared only).
struct Dust {
    bool due = false;
    bool heavy = false;
    int64_t dueMs = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
};
Dust g_dust[coop::players::kMaxPeers];

void LandDust(uint8_t slot, const Dust& d) {
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    void* actor = rp ? rp->GetActor() : nullptr;
    if (!actor || actor != d.actor || !R::IsLiveByIndex(actor, d.actorIdx)) return;   // changed or gone
    ue_wrap::FVector eye{};
    if (!rp->TryGetEyePosition(eye)) return;
    const ue_wrap::FVector dir = rp->GetLatestAimDirection();
    if (!std::isfinite(dir.X) || !std::isfinite(dir.Y) || !std::isfinite(dir.Z)) return;
    const ue_wrap::FVector end{eye.X + dir.X * kReachCm, eye.Y + dir.Y * kReachCm, eye.Z + dir.Z * kReachCm};
    // EObjectTypeQuery: 0 WorldStatic, 1 WorldDynamic, 3 PhysicsBody, 2 Pawn. The puppet itself is the world
    // context, so bIgnoreSelf leaves it out.
    static const uint8_t kTypes[] = {0, 1, 3, 2};
    ue_wrap::trace::Hit h;
    if (!ue_wrap::trace::LineHitForObjects(actor, eye, end, kTypes, 4, nullptr, 0, &h) || !h.blocked) return;
    coop::goku_quirks::SpawnPunchFx(actor, h.point, h.normal, h.physMaterial, d.heavy);
}

}  // namespace

void QueueDust(uint8_t slot, bool heavy) {
    UE_ASSERT_GAME_THREAD("puppet_punch::QueueDust");
    if (slot >= coop::players::kMaxPeers) return;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    void* actor = rp ? rp->GetActor() : nullptr;
    if (!actor || !R::IsLive(actor) || coop::players::Registry::Get().IsLocal(actor)) { g_dust[slot] = Dust{}; return; }
    Dust& d = g_dust[slot];
    d.due = true;
    d.heavy = heavy;
    d.dueMs = NowMs() + (heavy ? kHeavyLandMs : kLightLandMs);
    d.actor = actor;
    d.actorIdx = R::InternalIndexOf(actor);
}

void Tick() {
    UE_ASSERT_GAME_THREAD("puppet_punch::Tick");
    const int64_t now = NowMs();
    for (uint8_t s = 0; s < coop::players::kMaxPeers; ++s) {
        Dust& d = g_dust[s];
        if (!d.due) continue;
        // The slot's puppet changed or left before the fist landed: that swing is dropped.
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(s);
        void* actor = rp ? rp->GetActor() : nullptr;
        if (!actor || actor != d.actor || !R::IsLiveByIndex(actor, d.actorIdx)) { d = Dust{}; continue; }
        if (now < d.dueMs) continue;
        const Dust fire = d;
        d = Dust{};
        LandDust(s, fire);
    }
}

void PlayPunch(void* puppetActor, bool heavy) {
    UE_ASSERT_GAME_THREAD("puppet_punch::PlayPunch");
    if (!puppetActor || !R::IsLive(puppetActor)) return;
    if (coop::players::Registry::Get().IsLocal(puppetActor)) return;   // never the own body
    void* montage = Montage();
    if (!montage) return;
    if (!ResolveFns()) {
        static bool s_said = false;
        if (!s_said) { s_said = true; UE_LOGW("puppet_punch: AnimInstance.Montage_Play not found -- punches not shown"); }
        return;
    }
    const R::FName section = ue_wrap::fname_utils::StringToFName(heavy ? L"heavy" : L"light");
    // The puppet's speed is the streamed one DriveCharacterMovement wrote into its CMC Velocity (GetVelocity reads it).
    const ue_wrap::FVector v = ue_wrap::engine::GetActorVelocity(puppetActor);
    const float speed = std::sqrt(v.X * v.X + v.Y * v.Y);
    const wchar_t* movingName = nullptr;
    if (speed >= kRunMin) movingName = heavy ? L"heavy_run" : L"light_run";
    else if (speed >= kWalkMin) movingName = heavy ? L"heavy_walk" : L"light_walk";
    R::FName moving{};
    if (movingName) moving = ue_wrap::fname_utils::StringToFName(movingName);
    if (movingName && !g_curFn) {
        static bool s_noCur = false;
        if (!s_noCur) {
            s_noCur = true;
            UE_LOGW("puppet_punch: AnimInstance.Montage_GetCurrentSection not found -- moving punches use the standing take");
        }
    }
    // Both rendered bodies: mesh_playerVisible and the native slot it is attached to each run their own AnimInstance
    // (puppet DriveHeadLookAtWorld), so playing on one would leave the other standing still under it.
    void* visible = ue_wrap::puppet::GetSkeletalMeshComponent(puppetActor);
    void* slot = ue_wrap::puppet::GetNativeBodyMeshComponent(puppetActor);
    void* a1 = AnimOf(visible);
    void* a2 = slot != visible ? AnimOf(slot) : nullptr;
    int played = 0;
    bool usedMoving = false, used2 = false;
    if (a1 && PlayOn(a1, montage, movingName ? &moving : nullptr, section, usedMoving)) ++played;
    if (a2 && a2 != a1 && PlayOn(a2, montage, movingName ? &moving : nullptr, section, used2)) ++played;
    usedMoving = usedMoving || used2;
    if (movingName && g_curFn && played > 0 && !usedMoving) {
        static bool s_oldPak = false;
        if (!s_oldPak) {
            s_oldPak = true;
            UE_LOGW("puppet_punch: goku_punch_tp has no section %ls (older pak?) -- moving punches use the standing take",
                    movingName);
        }
    }
    static int s_logs = 0;
    if (s_logs < 4) {   // the first few, so a test log shows the punch reached the bodies
        ++s_logs;
        UE_LOGI("puppet_punch: %s punch on puppet %p speed %.0f -> %ls, %d body(ies) (anims %p %p)",
                heavy ? "heavy" : "light", puppetActor, speed, usedMoving ? movingName : (heavy ? L"heavy" : L"light"),
                played, a1, a2);
    }
}

int SpeedBand(void* puppetActor) {
    if (!puppetActor || !R::IsLive(puppetActor)) return 0;
    const ue_wrap::FVector v = ue_wrap::engine::GetActorVelocity(puppetActor);
    const float speed = std::sqrt(v.X * v.X + v.Y * v.Y);
    return speed >= kRunMin ? 2 : speed >= kWalkMin ? 1 : 0;
}

bool PlayTake(void* puppetActor, void* montage, const wchar_t* base, int bandIn) {
    UE_ASSERT_GAME_THREAD("puppet_punch::PlayTake");
    if (!puppetActor || !R::IsLive(puppetActor) || !montage || !base) return false;
    if (coop::players::Registry::Get().IsLocal(puppetActor)) return false;
    if (!ResolveFns()) return false;
    const int band = bandIn >= 0 ? bandIn : SpeedBand(puppetActor);
    const std::wstring movingName = std::wstring(base) + (band == 2 ? L"_run" : L"_walk");
    const R::FName section = ue_wrap::fname_utils::StringToFName(base);
    const R::FName moving = ue_wrap::fname_utils::StringToFName(movingName.c_str());
    void* visible = ue_wrap::puppet::GetSkeletalMeshComponent(puppetActor);
    void* slot = ue_wrap::puppet::GetNativeBodyMeshComponent(puppetActor);
    void* a1 = AnimOf(visible);
    void* a2 = slot != visible ? AnimOf(slot) : nullptr;
    bool used = false;
    int played = 0;
    if (a1 && PlayOn(a1, montage, band ? &moving : nullptr, section, used)) ++played;
    if (a2 && a2 != a1 && PlayOn(a2, montage, band ? &moving : nullptr, section, used)) ++played;
    return played > 0;
}

bool IsTakePlaying(void* puppetActor, void* montage) {
    static void* s_isPlaying = nullptr;
    if (!s_isPlaying) if (void* c = R::FindClass(L"AnimInstance")) s_isPlaying = R::FindFunction(c, L"Montage_IsPlaying");
    if (!s_isPlaying || !puppetActor || !R::IsLive(puppetActor) || !montage) return false;
    void* a = AnimOf(ue_wrap::puppet::GetSkeletalMeshComponent(puppetActor));
    if (!a) return false;
    ue_wrap::ParamFrame f(s_isPlaying);
    if (!f.valid()) return false;
    f.Set<void*>(L"Montage", montage);
    return ue_wrap::Call(a, f) && f.Get<bool>(L"ReturnValue");
}

int TakeAt(void* puppetActor, void* montage, const wchar_t* const* sections, int count, float& position) {
    static void* s_pos = nullptr;
    if (!s_pos) if (void* c = R::FindClass(L"AnimInstance")) s_pos = R::FindFunction(c, L"Montage_GetPosition");
    position = -1.f;
    if (!puppetActor || !R::IsLive(puppetActor) || !montage) return -1;
    ResolveFns();
    void* a = AnimOf(ue_wrap::puppet::GetSkeletalMeshComponent(puppetActor));
    if (!a) return -1;
    if (s_pos) {
        ue_wrap::ParamFrame f(s_pos);
        if (f.valid()) {
            f.Set<void*>(L"Montage", montage);
            if (ue_wrap::Call(a, f)) position = f.Get<float>(L"ReturnValue");
        }
    }
    for (int i = 0; i < count; ++i)
        if (IsAtSection(a, montage, ue_wrap::fname_utils::StringToFName(sections[i]))) return i;
    return -1;
}

void StopTake(void* puppetActor, void* montage, float blendOut) {
    static void* s_stop = nullptr;
    if (!s_stop) if (void* c = R::FindClass(L"AnimInstance")) s_stop = R::FindFunction(c, L"Montage_Stop");
    if (!s_stop || !puppetActor || !R::IsLive(puppetActor) || !montage) return;
    void* visible = ue_wrap::puppet::GetSkeletalMeshComponent(puppetActor);
    void* slot = ue_wrap::puppet::GetNativeBodyMeshComponent(puppetActor);
    void* anims[2] = {AnimOf(visible), slot != visible ? AnimOf(slot) : nullptr};
    for (void* a : anims) {
        if (!a) continue;
        ue_wrap::ParamFrame f(s_stop);
        if (!f.valid()) continue;
        f.Set<float>(L"InBlendOutTime", blendOut);
        f.Set<void*>(L"Montage", montage);
        ue_wrap::Call(a, f);
    }
}

}  // namespace coop::puppet_punch
