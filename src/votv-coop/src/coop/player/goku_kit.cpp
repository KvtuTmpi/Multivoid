// coop/player/goku_kit.cpp -- see coop/player/goku_kit.h.
//
// Reused (template rule): goku_quirks' movement verbs (CharacterMovementComponent.SetMovementMode, the member offsets
// read by name) and its fall-damage guard; puppet_punch's AnimInstance read off a body mesh and the two puppet bodies;
// teto_visit's StaticMeshActor props (mobility 2, SetStaticMesh, collision off) for the FX meshes; hero_voice's
// HeroCue for the wire; hit_intent's client addDamage watch (a ki verb added) for the beam's hit; scare_fights'
// OnLocalKiHit path for the scares; goku_quirks' SpawnFxAt / HardGroundImpactFx for the impact; skin_effects'
// GameplayStatics.SpawnSoundAttached for the aura's loop; freecam's GetAsyncKeyState read behind the foreground gate.

#include "coop/player/goku_kit.h"

#include "coop/input/input_owner.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/goku_quirks.h"
#include "coop/player/hit_intent.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/scare_fights.h"

#include "ue_wrap/actors/int_objects.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/sdk_profile_names.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_audio.h"
#include "ue_wrap/engine/engine_bones.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_pawn.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

namespace coop::goku_kit {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace P  = ue_wrap::profile;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::atomic<bool> g_qOwned{false};   // the local Goku is Super Saiyan: Q is the Kamehameha's

// ---- the assets (goku_ssj_kit.pak, mounted at /Game/Mods/VOTVCoop/goku_kit/) ----
enum Clip : uint8_t {
    kHover, kFlyStart, kFly, kFlyStop, kFlyUp, kFlyDown, kDashStart, kDash, kDashStop, kAscend, kDescend, kLand,
    kTransform, kKChargeStart, kKCharge, kKFireStart, kKFire, kKEnd, kKChargeStartAir, kKChargeAir, kKFireStartAir,
    kKFireAir, kKEndAir, kClips
};
struct ClipDef { const wchar_t* name; int frames; bool loop; };
const ClipDef kClipDefs[kClips] = {   // u7_rips README (30 fps)
    {L"hover", 41, true},          {L"fly_start", 31, false},       {L"fly", 59, true},
    {L"fly_stop", 16, false},      {L"fly_up", 59, true},           {L"fly_down", 59, true},
    {L"dash_start", 11, false},    {L"dash", 60, true},             {L"dash_stop", 16, false},
    {L"ascend", 40, true},         {L"descend", 40, true},          {L"land", 12, false},
    {L"ssj_transform", 96, false}, {L"kame_charge_start", 18, false}, {L"kame_charge", 31, true},
    {L"kame_fire_start", 22, false}, {L"kame_fire", 21, true},      {L"kame_end", 21, false},
    {L"kame_charge_start_air", 18, false}, {L"kame_charge_air", 31, true}, {L"kame_fire_start_air", 22, false},
    {L"kame_fire_air", 21, true},  {L"kame_end_air", 21, false},
};
int64_t ClipMs(uint8_t c) { return c < kClips ? kClipDefs[c].frames * 1000 / 30 : 0; }
constexpr uint8_t kClipNone = 0xFF;

enum Sfx : uint8_t { kSCharge, kSFire, kSVoiceCharge, kSVoiceFire, kSAuraLoop, kSTransform, kSAuraOff, kSPowerUp,
                     kSVoiceTransform, kSfxCount };
const wchar_t* const kSfxNames[kSfxCount] = {L"goku_kame_charge", L"goku_kame_fire", L"goku_kame_voice_charge",
                                             L"goku_kame_voice_fire", L"goku_ssj_aura_loop", L"goku_ssj_transform",
                                             L"goku_ssj_aura_off", L"goku_ssj_powerup", L"goku_ssj_voice_transform"};

enum Mesh : uint8_t { kMBeam, kMBeamCore, kMBall, kMBallCore, kMHead, kMDome, kMCurve, kMeshCount };
struct MeshDef { const wchar_t* mesh; const wchar_t* mi; };
const MeshDef kMeshDefs[kMeshCount] = {
    {L"STM_useful_beam_03_00", L"MI_GokuKit_KameBeam"},          // X 0..100, YZ +-50
    {L"STM_useful_kameha_03_00_disp", L"MI_GokuKit_KameBeam"},   // X 0..100, YZ +-25
    {L"STM_useful_kameha_01_00", L"MI_GokuKit_KameBall"},        // X 0..100, YZ +-50
    {L"STM_useful_kameha_10_00", L"MI_GokuKit_KameCore"},        // X 4..53
    {L"STM_useful_kameha_12_00", L"MI_GokuKit_KameBall"},        // X -7..114, YZ +-67
    {L"STM_useful_dome_04_00", L"MI_GokuKit_SSJAura"},           // X -50..0, YZ +-50
    {L"STM_useful_curve_22_00", L"MI_GokuKit_SSJAura"},          // X +-6, Y +-45, Z 0..50
};

// ---- the numbers ----
constexpr int64_t kDoubleTapMs = 300;
constexpr float kFlySpeed = 1200.f, kDashSpeed = 3000.f, kRiseSpeed = 900.f, kFlyBraking = 4000.f;
constexpr float kMovingCm = 250.f;          // horizontal speed over this: a moving take
constexpr float kLandProbeCm = 35.f;        // ground this far under the capsule while descending: he lands
constexpr int64_t kFallGuardMs = 15000;     // no fall damage this long after a flight ends in the air
constexpr int64_t kFallGuardTailMs = 3000;  // and, while he is still falling from it, this long past now (a high drop)
constexpr int64_t kClipStateEveryMs = 3000; // a looping flight take is repeated this often (kGokuKitCueClipState)
constexpr int64_t kTransformLeadMs = 2900 - 1054;   // goku_quirks' burst minus the clip's hair change
constexpr int64_t kMinChargeMs = 1000;
constexpr int64_t kCooldownMs = 8000;
constexpr int64_t kBeamAtMs = 223;           // into kame_fire_start, the beam starts
constexpr int64_t kBeamHoldMs = 1500;        // kame_fire held this long
constexpr float kBeamCm = 6000.f;            // ~60 m
constexpr float kBeamDamage = 1500.f;        // the game's addDamage on what it hits (hit_intent::kKiMaxDamage on a client)
constexpr float kBeamImpulse = 60000.f;
constexpr float kScareDamage = 10.f;         // Kam: "10 HP to the Krampus, Insomniac or figura"
constexpr float kScareRadiusCm = 200.f;
constexpr float kBallScale = 0.35f;
constexpr float kBeamWidth = 0.7f;           // x 100 cm
constexpr float kAuraVolume = 0.6f;

// ---- the loaded assets ----
struct Asset { void* p = nullptr; int32_t idx = -1; ue_wrap::GcPin pin; bool tried = false; };
Asset g_clips[kClips];
Asset g_sfx[kSfxCount];
Asset g_meshes[kMeshCount];
Asset g_mis[kMeshCount];
void* g_atten = nullptr;
int64_t g_assetsTriedAt = 0;
bool g_missSaid = false;

void* LoadAsset(Asset& a, const std::wstring& path) {
    if (a.p && R::IsLiveByIndex(a.p, a.idx)) return a.p;
    a.p = nullptr;
    if (a.tried) return nullptr;
    a.tried = true;
    void* o = ue_wrap::asset_load::LoadObjectByPath(path.c_str());
    if (!o || !R::IsLive(o)) return nullptr;
    a.pin.Pin(o);
    a.p = o;
    a.idx = R::InternalIndexOf(o);
    return o;
}
std::wstring KitPath(const wchar_t* sub, const wchar_t* name) {
    return std::wstring(L"/Game/Mods/VOTVCoop/goku_kit/") + sub + name + L"." + name;
}
void* ClipAsset(uint8_t c) {
    return c < kClips ? LoadAsset(g_clips[c], KitPath(L"", (std::wstring(L"goku_kit_tp_") + kClipDefs[c].name).c_str()))
                      : nullptr;
}
void* SfxAsset(uint8_t s) { return s < kSfxCount ? LoadAsset(g_sfx[s], KitPath(L"sfx/", kSfxNames[s])) : nullptr; }
void* MeshAsset(uint8_t m) { return m < kMeshCount ? LoadAsset(g_meshes[m], KitPath(L"fx/", kMeshDefs[m].mesh)) : nullptr; }
void* MiAsset(uint8_t m) { return m < kMeshCount ? LoadAsset(g_mis[m], KitPath(L"fx/", kMeshDefs[m].mi)) : nullptr; }

// A missing pak is asked again every 30 s (the asset tries reset), and said once.
void RetryAssets() {
    const int64_t now = NowMs();
    if (now - g_assetsTriedAt < 30000) return;
    g_assetsTriedAt = now;
    bool any = false;
    for (Asset& a : g_clips) { any |= a.p != nullptr; if (!a.p) a.tried = false; }
    for (Asset& a : g_sfx) if (!a.p) a.tried = false;
    for (Asset& a : g_meshes) if (!a.p) a.tried = false;
    for (Asset& a : g_mis) if (!a.p) a.tried = false;
    if (!any && !g_missSaid && g_clips[kHover].tried) {
        g_missSaid = true;
        UE_LOGW("goku_kit: goku_ssj_kit.pak's clips did not load -- the kit runs without its takes");
    }
}

// ---- sound ----
void* Atten() {
    if (g_atten) return g_atten;
    E::SoundAttenuationConfig cfg;
    cfg.extents[0] = 1500.f;
    cfg.falloffDistance = 9000.f;
    g_atten = E::SpawnSoundAttenuation(cfg);
    return g_atten;
}
void PlayAt(uint8_t s, const ue_wrap::FVector& at, float vol = 1.f) {
    void* snd = SfxAsset(s);
    void* ctx = coop::players::Registry::Get().Local();
    if (!snd || !ctx || !R::IsLive(ctx)) return;
    E::PlaySoundAtLocation(ctx, snd, at, Atten(), vol, 1.f);
}

void* g_gsCdo = nullptr;
void* g_soundAttachedFn = nullptr;
void* LoopOn(void* comp, float vol) {
    void* snd = SfxAsset(kSAuraLoop);
    if (!snd || !comp) return nullptr;
    if (!g_soundAttachedFn) {
        if (!g_gsCdo) g_gsCdo = R::FindClassDefaultObject(P::name::GameplayStaticsClass);
        if (g_gsCdo)
            if (void* cls = R::ClassOf(g_gsCdo)) g_soundAttachedFn = R::FindFunction(cls, L"SpawnSoundAttached");
    }
    if (!g_soundAttachedFn) return nullptr;
    ue_wrap::ParamFrame f(g_soundAttachedFn);
    if (!f.valid()) return nullptr;
    f.Set<void*>(L"Sound", snd);
    f.Set<void*>(L"AttachToComponent", comp);
    const ue_wrap::FVector loc{};
    const ue_wrap::FRotator rot{};
    f.SetRaw(L"Location", &loc, sizeof(loc));
    f.SetRaw(L"Rotation", &rot, sizeof(rot));
    f.Set<uint8_t>(L"LocationType", 0);
    f.Set<bool>(L"bStopWhenAttachedToDestroyed", true);
    f.Set<float>(L"VolumeMultiplier", vol);
    f.Set<float>(L"PitchMultiplier", 1.f);
    f.Set<float>(L"StartTime", 0.f);
    f.Set<void*>(L"AttenuationSettings", Atten());
    f.Set<void*>(L"ConcurrencySettings", nullptr);
    f.Set<bool>(L"bAutoDestroy", true);
    if (!ue_wrap::Call(g_gsCdo, f)) return nullptr;
    void* ac = f.Get<void*>(L"ReturnValue");
    return ac && R::IsLive(ac) ? ac : nullptr;
}
void LoopOff(void*& ac, int32_t& idx, void* owner) {
    if (ac && R::IsLiveByIndex(ac, idx)) E::DestroyComponent(ac, owner);
    ac = nullptr;
    idx = -1;
}

// ---- the body's takes ----
void* g_playSlotFn = nullptr;
void* g_stopSlotFn = nullptr;
R::FName g_slotName{};
bool g_slotResolved = false;

void* AnimOf(void* meshComp) {
    if (!meshComp || !R::IsLive(meshComp)) return nullptr;
    void* anim = *reinterpret_cast<void**>(static_cast<uint8_t*>(meshComp) + P::off::USkeletalMesh_AnimScriptInstance);
    return anim && R::IsLive(anim) ? anim : nullptr;
}
bool ResolveSlotFns() {
    if (g_slotResolved) return g_playSlotFn != nullptr;
    if (void* cls = R::FindClass(L"AnimInstance")) {
        g_playSlotFn = R::FindFunction(cls, L"PlaySlotAnimationAsDynamicMontage");
        g_stopSlotFn = R::FindFunction(cls, L"StopSlotAnimation");
        g_slotName = ue_wrap::fname_utils::StringToFName(L"DefaultSlot");
        g_slotResolved = true;
    }
    return g_playSlotFn != nullptr;
}
// The body's TP meshes: the character's own Mesh and mesh_playerVisible over it (puppet_punch's pair).
int Bodies(void* actor, void* out[2]) {
    int n = 0;
    if (!actor || !R::IsLive(actor)) return 0;
    void* a = ue_wrap::puppet::GetNativeBodyMeshComponent(actor);
    if (a && R::IsLive(a)) out[n++] = a;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(actor), L"mesh_playerVisible");
    if (off >= 0) {
        void* b = *reinterpret_cast<void**>(static_cast<uint8_t*>(actor) + off);
        if (b && R::IsLive(b) && (n == 0 || b != out[0])) out[n++] = b;
    }
    return n;
}
void PlayOn(void* actor, uint8_t clip) {
    if (!ResolveSlotFns()) return;
    void* bodies[2];
    const int n = Bodies(actor, bodies);
    void* anim = clip < kClips ? ClipAsset(clip) : nullptr;
    for (int i = 0; i < n; ++i) {
        void* ai = AnimOf(bodies[i]);
        if (!ai) continue;
        if (!anim) {
            if (!g_stopSlotFn) continue;
            ue_wrap::ParamFrame f(g_stopSlotFn);
            if (!f.valid()) continue;
            f.Set<float>(L"InBlendOutTime", 0.2f);
            f.SetRaw(L"SlotNodeName", &g_slotName, sizeof(g_slotName));
            ue_wrap::Call(ai, f);
            continue;
        }
        ue_wrap::ParamFrame f(g_playSlotFn);
        if (!f.valid()) continue;
        f.Set<void*>(L"Asset", anim);
        f.SetRaw(L"SlotNodeName", &g_slotName, sizeof(g_slotName));
        f.Set<float>(L"BlendInTime", 0.12f);
        f.Set<float>(L"BlendOutTime", 0.18f);
        f.Set<float>(L"InPlayRate", 1.f);
        f.Set<int32_t>(L"LoopCount", kClipDefs[clip].loop ? 100000 : 1);
        f.Set<float>(L"BlendOutTriggerTime", -1.f);
        f.Set<float>(L"InTimeToStartMontageAt", 0.f);
        ue_wrap::Call(ai, f);
    }
}

// ---- the FX meshes ----
struct FxActor { void* a = nullptr; int32_t idx = -1; };
bool FxLive(const FxActor& f) { return f.a && R::IsLiveByIndex(f.a, f.idx); }
void FxKill(FxActor& f) {
    if (FxLive(f)) E::DestroyActor(f.a);
    f = FxActor{};
}
bool FxMake(FxActor& f, uint8_t m, const ue_wrap::FVector& at) {
    if (FxLive(f)) return true;
    void* mesh = MeshAsset(m);
    void* cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || !cls) return false;
    void* a = E::SpawnActor(cls, at);
    void* comp = a ? E::GetStaticMeshComponent(a) : nullptr;
    if (!a || !comp) {
        if (a) E::DestroyActor(a);
        return false;
    }
    E::SetComponentMobility(comp, 2);
    E::SetStaticMesh(comp, mesh);
    if (void* mi = MiAsset(m)) E::SetComponentMaterial(comp, 0, mi);
    E::SetComponentCastShadow(comp, false);
    E::SetActorEnableCollision(a, false);
    f.a = a;
    f.idx = R::InternalIndexOf(a);
    return true;
}
void FxPlace(FxActor& f, const ue_wrap::FVector& at, const ue_wrap::FRotator& rot, const ue_wrap::FVector& scale) {
    if (!FxLive(f)) return;
    E::SetActorLocation(f.a, at);
    E::SetActorRotation(f.a, rot);
    E::SetActorScale3D(f.a, scale);
}

ue_wrap::FVector Add(const ue_wrap::FVector& a, const ue_wrap::FVector& b) { return {a.X + b.X, a.Y + b.Y, a.Z + b.Z}; }
ue_wrap::FVector Mul(const ue_wrap::FVector& a, float k) { return {a.X * k, a.Y * k, a.Z * k}; }
float Len(const ue_wrap::FVector& a) { return std::sqrt(a.X * a.X + a.Y * a.Y + a.Z * a.Z); }
ue_wrap::FVector Unit(const ue_wrap::FVector& a) {
    const float l = Len(a);
    return l > 1e-3f ? Mul(a, 1.f / l) : ue_wrap::FVector{1.f, 0.f, 0.f};
}
ue_wrap::FRotator RotOf(const ue_wrap::FVector& d) {
    const float yaw = std::atan2(d.Y, d.X) * 57.2957795f;
    const float pitch = std::atan2(d.Z, std::sqrt(d.X * d.X + d.Y * d.Y)) * 57.2957795f;
    return ue_wrap::FRotator{pitch, yaw, 0.f};
}
ue_wrap::FVector DirOf(const ue_wrap::FRotator& r) {
    const float p = r.Pitch * 0.0174532925f, y = r.Yaw * 0.0174532925f;
    return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), std::sin(p)};
}

// One body's kit look (the local player's, or a puppet's): its ball, its beam, its aura.
struct Look {
    FxActor ball, ballCore, beam, beamCore, head;
    FxActor dome, curves[3];
    void* auraSound = nullptr;
    int32_t auraSoundIdx = -1;   // its object index: a pointer alone may name a recycled object once it auto-destroyed
    bool ballOn = false, beamOn = false, auraOn = false;
    uint8_t clip = kClipNone;
};

// The ball at `body`'s right hand, toward `dir`.
void DrawBall(Look& l, void* body, const ue_wrap::FVector& dir) {
    void* bodies[2];
    ue_wrap::FVector hand{};
    bool have = Bodies(body, bodies) > 0 && E::GetBoneWorldLocationByName(bodies[0], L"hand_R", hand);
    if (!have && !E::TryGetActorLocation(body, hand)) return;
    // Kakarot's charge point: 10 cm out and 10 cm under the hand.
    const ue_wrap::FVector c = Add(Add(hand, Mul(dir, 10.f)), ue_wrap::FVector{0.f, 0.f, -10.f});
    if (FxMake(l.ball, kMBall, c)) FxPlace(l.ball, Add(c, Mul(dir, -50.f * kBallScale)), RotOf(dir),
                                         ue_wrap::FVector{kBallScale, kBallScale, kBallScale});
    if (FxMake(l.ballCore, kMBallCore, c)) FxPlace(l.ballCore, Add(c, Mul(dir, -28.f * kBallScale)), RotOf(dir),
                                                 ue_wrap::FVector{kBallScale, kBallScale, kBallScale});
}
void DrawBeam(Look& l, const ue_wrap::FVector& from, const ue_wrap::FVector& to) {
    const ue_wrap::FVector d = {to.X - from.X, to.Y - from.Y, to.Z - from.Z};
    const float len = (std::max)(50.f, Len(d));
    const ue_wrap::FVector u = Unit(d);
    const ue_wrap::FRotator r = RotOf(u);
    if (FxMake(l.beam, kMBeam, from)) FxPlace(l.beam, from, r, ue_wrap::FVector{len / 100.f, kBeamWidth, kBeamWidth});
    if (FxMake(l.beamCore, kMBeamCore, from)) FxPlace(l.beamCore, from, r, ue_wrap::FVector{len / 100.f, 1.f, 1.f});
    if (FxMake(l.head, kMHead, to)) FxPlace(l.head, Add(to, Mul(u, -53.f)), r, ue_wrap::FVector{1.f, 1.f, 1.f});
}
void LookBallOff(Look& l) { FxKill(l.ball); FxKill(l.ballCore); l.ballOn = false; }
void LookBeamOff(Look& l) { FxKill(l.beam); FxKill(l.beamCore); FxKill(l.head); l.beamOn = false; }
void LookAuraOff(Look& l, void* owner, bool sound) {
    FxKill(l.dome);
    for (FxActor& c : l.curves) FxKill(c);
    LoopOff(l.auraSound, l.auraSoundIdx, owner);
    if (l.auraOn && sound && owner && R::IsLive(owner)) {
        ue_wrap::FVector at{};
        if (E::TryGetActorLocation(owner, at)) PlayAt(kSAuraOff, at);
    }
    l.auraOn = false;
}
// The aura around `body` (a puppet: the local player would see the inside of it): the dome over him, three flames
// around, and the loop.
void DrawAura(Look& l, void* body, bool meshes) {
    ue_wrap::FVector c{};
    if (!E::TryGetActorLocation(body, c)) return;
    float half = E::GetActorCharacterHalfHeight(body);
    if (!(half > 10.f)) half = 90.f;
    const ue_wrap::FVector feet{c.X, c.Y, c.Z - half};
    // (again when the last one ended: an auto-destroyed component, or one that went with a respawned body's root)
    if (!l.auraSound || !R::IsLiveByIndex(l.auraSound, l.auraSoundIdx)) {
        void* root = E::RootComponentOf(body);
        l.auraSound = LoopOn(root, kAuraVolume);
        l.auraSoundIdx = l.auraSound ? R::InternalIndexOf(l.auraSound) : -1;
    }
    l.auraOn = true;
    if (!meshes) return;
    // The dome (X -50..0) turned so its -X points up: 0..50 x sx over his feet.
    if (FxMake(l.dome, kMDome, feet)) FxPlace(l.dome, feet, ue_wrap::FRotator{-90.f, 0.f, 0.f}, ue_wrap::FVector{4.4f, 1.5f, 1.5f});
    const float spin = static_cast<float>(NowMs() % 3600) * 0.1f;
    for (int i = 0; i < 3; ++i) {
        const float yaw = spin + 120.f * static_cast<float>(i);
        const ue_wrap::FVector out = DirOf(ue_wrap::FRotator{0.f, yaw, 0.f});
        if (FxMake(l.curves[i], kMCurve, feet))
            FxPlace(l.curves[i], Add(feet, Mul(out, 35.f)), ue_wrap::FRotator{0.f, yaw, 0.f},
                    ue_wrap::FVector{1.f, 1.f, 4.f});
    }
}
void LookAllOff(Look& l, void* owner) {
    LookBallOff(l);
    LookBeamOff(l);
    LookAuraOff(l, owner, false);
}

// The beam's line from `eye` along `dir`: its end (the first blocking hit, else kBeamCm out), and what it hit.
ue_wrap::FVector BeamEnd(const ue_wrap::FVector& eye, const ue_wrap::FVector& dir, void* ignoreBody,
                         ue_wrap::trace::Hit* hitOut) {
    const ue_wrap::FVector end = Add(eye, Mul(dir, kBeamCm));
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return end;
    const uint8_t types[] = {0, 1, 2, 3};
    void* ignore[1] = {ignoreBody};
    ue_wrap::trace::Hit h;
    if (ue_wrap::trace::LineHitForObjects(ctx, eye, end, types, 4, ignore, ignoreBody ? 1 : 0, &h) && h.blocked) {
        if (hitOut) *hitOut = h;
        return h.point;
    }
    return end;
}
// Kakarot's beam point (EFF_root at the feet, (0, 60, 138) with the mesh facing +Y): 60 cm ahead, 138 cm up.
ue_wrap::FVector BeamStart(void* body, const ue_wrap::FVector& dir) {
    ue_wrap::FVector c{};
    E::TryGetActorLocation(body, c);
    float half = E::GetActorCharacterHalfHeight(body);
    if (!(half > 10.f)) half = 90.f;
    ue_wrap::FVector flat{dir.X, dir.Y, 0.f};
    flat = Unit(flat);
    return Add(Add(c, Mul(flat, 60.f)), ue_wrap::FVector{0.f, 0.f, 138.f - half});
}

// ---- the wire ----
void SendCue(uint8_t kind, uint8_t pick) {
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected()) return;
    N::HeroCuePayload p{};
    p.kind = kind;
    p.pick = pick;
    s->SendReliable(N::ReliableKind::HeroCue, &p, sizeof(p));
}
enum FxOp : uint8_t { kFxBallOn = 1, kFxBallOff, kFxBeamOn, kFxBeamOff, kFxTransform };

// ---- the local player ----
enum class Kame : uint8_t { Idle, ChargeStart, Charge, FireStart, Fire, End };
struct Local {
    void* me = nullptr;
    bool goku = false, ssj = false;
    bool transformPlayed = false;
    bool voiceTransformAt = false;
    int64_t voiceTransformMs = 0;
    // flight
    bool flying = false;
    int64_t lastSpaceDown = 0;
    bool spaceWas = false;
    float baseFlySpeed = -1.f, baseFlyBraking = -1.f;
    uint8_t flyClip = kClipNone;
    int64_t oneShotUntil = 0;
    uint8_t afterOneShot = kClipNone;
    bool dropGuard = false;          // a flight ended in the air: the fall guard follows him down
    int64_t clipStateAt = 0;         // the last kGokuKitCueClipState sent
    // the Kamehameha
    Kame kame = Kame::Idle;
    int64_t kameAt = 0, chargeAt = 0, readyAt = 0;
    bool kameAir = false, beamHit = false;
    Look look;
};
Local g_l;

struct Offsets { void* cls = nullptr; int32_t mode = -1, vel = -1, maxFly = -1, brakeFly = -1; };
Offsets g_o;
void* Cmc(void* me) {
    void* cm = me ? E::GetCharacterMovementComponent(me) : nullptr;
    if (!cm) return nullptr;
    if (R::ClassOf(cm) != g_o.cls) {
        g_o.cls = R::ClassOf(cm);
        g_o.mode = R::FindPropertyOffset(g_o.cls, L"MovementMode");
        g_o.vel = R::FindPropertyOffset(g_o.cls, L"Velocity");
        g_o.maxFly = R::FindPropertyOffset(g_o.cls, L"MaxFlySpeed");
        g_o.brakeFly = R::FindPropertyOffset(g_o.cls, L"BrakingDecelerationFlying");
        UE_LOGI("goku_kit: movement mode=%d velocity=%d maxFly=%d brakeFly=%d", g_o.mode, g_o.vel, g_o.maxFly,
                g_o.brakeFly);
    }
    return cm;
}
float* FloatAt(void* p, int32_t off) { return p && off >= 0 ? reinterpret_cast<float*>(static_cast<uint8_t*>(p) + off) : nullptr; }
int ModeOf(void* me) {
    void* cm = Cmc(me);
    return cm && g_o.mode >= 0 ? static_cast<int>(static_cast<uint8_t*>(cm)[g_o.mode]) : -1;
}
void SetMode(void* me, uint8_t mode) {
    void* cm = Cmc(me);
    if (!cm) return;
    static void* fn = nullptr;
    if (!fn) if (void* c = R::FindClass(L"CharacterMovementComponent")) fn = R::FindFunction(c, L"SetMovementMode");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return;
    f.Set<uint8_t>(L"NewMovementMode", mode);
    f.Set<uint8_t>(L"NewCustomMode", uint8_t{0});
    ue_wrap::Call(cm, f);
}
constexpr uint8_t kModeWalking = 1, kModeFalling = 3, kModeFlying = 5;

void LocalClip(uint8_t clip) {
    if (clip == g_l.look.clip) return;
    g_l.look.clip = clip;
    PlayOn(g_l.me, clip);
    SendCue(N::kGokuKitCueClip, clip);
}
void LocalOneShot(uint8_t clip, uint8_t after) {
    g_l.look.clip = kClipNone;   // a one-shot restarts even when it is the same take
    LocalClip(clip);
    g_l.oneShotUntil = NowMs() + ClipMs(clip);
    g_l.afterOneShot = after;
}

bool KeyDown(int vk) { return (::GetAsyncKeyState(vk) & 0x8000) != 0; }
bool InputOk() {
    // Not while asleep (Update 7 stability): the body lies in the bed unpossessed, and a double-tap or Q there would
    // lift it out of the bed or fire from it.
    return coop::input::input_owner::IsForeground() && !coop::input::input_owner::GameOwnsText() &&
           !coop::input::input_owner::OverlayOwnsText() && !E::IsGamePaused() &&
           !(ue_wrap::sleep::EnsureResolved() && ue_wrap::sleep::IsSleeping());
}

void EndFlight(bool land) {
    if (!g_l.flying) return;
    g_l.flying = false;
    void* me = g_l.me;
    if (me && R::IsLive(me)) {
        void* cm = Cmc(me);
        if (float* f = FloatAt(cm, g_o.maxFly); f && g_l.baseFlySpeed >= 0.f) *f = g_l.baseFlySpeed;
        if (float* f = FloatAt(cm, g_o.brakeFly); f && g_l.baseFlyBraking >= 0.f) *f = g_l.baseFlyBraking;
        if (ModeOf(me) == kModeFlying) SetMode(me, land ? kModeWalking : kModeFalling);
    }
    coop::goku_quirks::HoldFallGuardUntil(NowMs() + kFallGuardMs);
    g_l.dropGuard = !land;
    if (g_l.kame == Kame::Idle) LocalOneShot(land ? kLand : kFlyStop, kClipNone);
    UE_LOGI("goku_kit: flight ends (%s)", land ? "landed" : "in the air: he drops, no fall damage");
}
void StartFlight() {
    void* me = g_l.me;
    void* cm = Cmc(me);
    if (!cm || g_o.maxFly < 0) return;
    g_l.baseFlySpeed = *FloatAt(cm, g_o.maxFly);
    g_l.baseFlyBraking = g_o.brakeFly >= 0 ? *FloatAt(cm, g_o.brakeFly) : -1.f;
    SetMode(me, kModeFlying);
    g_l.flying = true;
    if (g_l.kame == Kame::Idle) LocalOneShot(kFlyStart, kHover);
    UE_LOGI("goku_kit: flight on (double-tap Space)");
}

bool GroundUnder(void* me) {
    ue_wrap::FVector c{};
    if (!E::TryGetActorLocation(me, c)) return false;
    float half = E::GetActorCharacterHalfHeight(me);
    if (!(half > 10.f)) half = 90.f;
    const uint8_t statDyn[] = {0, 1};
    void* ignore[1] = {me};
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector a{c.X, c.Y, c.Z - half + 5.f}, b{c.X, c.Y, c.Z - half - kLandProbeCm};
    return ue_wrap::trace::LineHitForObjects(me, a, b, statDyn, 2, ignore, 1, &h) && h.blocked && h.normal.Z >= 0.6f;
}

void TickFlight(bool input) {
    void* me = g_l.me;
    const int64_t now = NowMs();
    const bool space = input && KeyDown(VK_SPACE);
    if (space && !g_l.spaceWas) {
        if (now - g_l.lastSpaceDown <= kDoubleTapMs) {
            g_l.lastSpaceDown = 0;
            if (g_l.flying) EndFlight(false);
            else if (g_l.ssj) StartFlight();
        } else {
            g_l.lastSpaceDown = now;
        }
    }
    g_l.spaceWas = space;
    if (!g_l.flying) return;
    if (!g_l.ssj) { EndFlight(false); return; }
    if (ModeOf(me) != kModeFlying) {   // the game took him out of the air (a ragdoll, a seat, the rage)
        g_l.flying = false;
        // Update 7 stability: the flying speeds back to the game's own (EndFlight's restore), or a later flying mode
        // the game sets (a ladder, a swim's exit) would run at the kit's dash speed.
        void* cm = Cmc(me);
        if (float* f = FloatAt(cm, g_o.maxFly); f && g_l.baseFlySpeed >= 0.f) *f = g_l.baseFlySpeed;
        if (float* f = FloatAt(cm, g_o.brakeFly); f && g_l.baseFlyBraking >= 0.f) *f = g_l.baseFlyBraking;
        coop::goku_quirks::HoldFallGuardUntil(now + kFallGuardMs);
        g_l.dropGuard = true;
        if (g_l.kame == Kame::Idle) LocalClip(kClipNone);
        UE_LOGI("goku_kit: flight ended by the game (movement mode %d)", ModeOf(me));
        return;
    }
    const bool ctrl = input && (KeyDown(VK_CONTROL) || KeyDown(VK_LCONTROL));
    const bool shift = input && KeyDown(VK_SHIFT);
    void* cm = Cmc(me);
    if (float* f = FloatAt(cm, g_o.maxFly)) *f = shift ? kDashSpeed : kFlySpeed;
    if (float* f = FloatAt(cm, g_o.brakeFly)) *f = kFlyBraking;
    float vz = 0.f;
    if (space) vz = shift ? kRiseSpeed * 2.f : kRiseSpeed;
    else if (ctrl) vz = -(shift ? kRiseSpeed * 2.f : kRiseSpeed);
    float horiz = 0.f;
    if (float* v = FloatAt(cm, g_o.vel)) {
        v[2] = vz;
        horiz = std::sqrt(v[0] * v[0] + v[1] * v[1]);
    }
    if (ctrl && !space && GroundUnder(me)) { EndFlight(true); return; }
    // the take
    uint8_t want;
    const bool moving = horiz > kMovingCm;
    if (moving && shift) want = kDash;
    else if (moving) want = vz > 0.f ? kFlyUp : vz < 0.f ? kFlyDown : kFly;
    else want = vz > 0.f ? kAscend : vz < 0.f ? kDescend : kHover;
    if (g_l.kame != Kame::Idle) return;   // the Kamehameha's takes win
    if (now < g_l.oneShotUntil) { g_l.afterOneShot = want; return; }
    if (want == kDash && g_l.flyClip != kDash && g_l.look.clip != kDashStart) { LocalOneShot(kDashStart, kDash); g_l.flyClip = kDash; return; }
    if (want != kDash && g_l.flyClip == kDash) { LocalOneShot(kDashStop, want); g_l.flyClip = want; return; }
    g_l.flyClip = want;
    LocalClip(want);
}

void KameCancel(const char* why) {
    if (g_l.kame == Kame::Idle) return;
    g_l.kame = Kame::Idle;
    LookBallOff(g_l.look);
    LookBeamOff(g_l.look);
    SendCue(N::kGokuKitCueFx, kFxBallOff);
    SendCue(N::kGokuKitCueFx, kFxBeamOff);
    LocalClip(g_l.flying ? kHover : kClipNone);
    UE_LOGI("goku_kit: Kamehameha cancelled (%s)", why);
}

// The beam's hit: the first thing on the camera's line takes the game's own addDamage from him; the scares along it
// take theirs through scare_fights.
void KameHit() {
    void* me = g_l.me;
    const ue_wrap::FVector eye = E::GetCameraLocation();
    const ue_wrap::FVector dir = DirOf(E::GetCameraRotation());
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector end = BeamEnd(eye, dir, me, &h);
    coop::scare_fights::OnLocalKiBeam(eye.X, eye.Y, eye.Z, end.X, end.Y, end.Z, kScareRadiusCm, kScareDamage);
    if (void* fx = coop::goku_quirks::HardGroundImpactFx(); fx && h.blocked)
        coop::goku_quirks::SpawnFxAt(me, fx, h.point, ue_wrap::FRotator{}, 1.2f);
    if (h.blocked && h.actor && h.actor != me && R::IsLive(h.actor)) {
        coop::hit_intent::KiScope ki;   // a client's addDamage goes to the host as the Kamehameha's
        const bool ok = ue_wrap::int_objects::InvokeAddDamage(h.actor, me, kBeamDamage, h.point, Mul(dir, kBeamImpulse));
        UE_LOGI("goku_kit: the Kamehameha hit %ls at %.0f cm%s", R::ClassNameOf(h.actor).c_str(), Len(
                    ue_wrap::FVector{h.point.X - eye.X, h.point.Y - eye.Y, h.point.Z - eye.Z}),
                ok ? "" : " (it takes no addDamage)");
    }
}

void TickKame(bool input) {
    void* me = g_l.me;
    const int64_t now = NowMs();
    const bool q = input && KeyDown('Q');
    const ue_wrap::FVector dir = DirOf(E::GetCameraRotation());
    const int64_t in = now - g_l.kameAt;
    if (g_l.kame != Kame::Idle && !g_l.ssj) { KameCancel("Super Saiyan ended"); return; }
    switch (g_l.kame) {
    case Kame::Idle:
        if (q && g_l.ssj && now >= g_l.readyAt && now >= g_l.oneShotUntil) {
            g_l.kame = Kame::ChargeStart;
            g_l.kameAt = g_l.chargeAt = now;
            g_l.kameAir = g_l.flying;
            LocalOneShot(g_l.kameAir ? kKChargeStartAir : kKChargeStart, kClipNone);
            ue_wrap::FVector at{};
            E::TryGetActorLocation(me, at);
            PlayAt(kSCharge, at);
            PlayAt(kSVoiceCharge, at);
            g_l.look.ballOn = true;
            SendCue(N::kGokuKitCueFx, kFxBallOn);
        }
        break;
    case Kame::ChargeStart:
    case Kame::Charge:
        if (g_l.kame == Kame::ChargeStart && in >= ClipMs(kKChargeStart)) {
            g_l.kame = Kame::Charge;
            LocalClip(g_l.kameAir ? kKChargeAir : kKCharge);
        }
        if (!q) {
            if (now - g_l.chargeAt < kMinChargeMs) { KameCancel("let go under 1 s"); break; }
            g_l.kame = Kame::FireStart;
            g_l.kameAt = now;
            g_l.beamHit = false;
            LocalOneShot(g_l.kameAir ? kKFireStartAir : kKFireStart, kClipNone);
            g_l.readyAt = now + kCooldownMs;
        }
        break;
    case Kame::FireStart:
        if (!g_l.beamHit && in >= kBeamAtMs) {
            g_l.beamHit = true;
            LookBallOff(g_l.look);
            g_l.look.beamOn = true;
            SendCue(N::kGokuKitCueFx, kFxBallOff);
            SendCue(N::kGokuKitCueFx, kFxBeamOn);
            ue_wrap::FVector at{};
            E::TryGetActorLocation(me, at);
            PlayAt(kSFire, at);
            PlayAt(kSVoiceFire, at);
            KameHit();
        }
        if (in >= ClipMs(kKFireStart)) {
            g_l.kame = Kame::Fire;
            g_l.kameAt = now;
            LocalClip(g_l.kameAir ? kKFireAir : kKFire);
        }
        break;
    case Kame::Fire:
        if (in >= kBeamHoldMs) {
            g_l.kame = Kame::End;
            g_l.kameAt = now;
            LookBeamOff(g_l.look);
            SendCue(N::kGokuKitCueFx, kFxBeamOff);
            LocalOneShot(g_l.kameAir ? kKEndAir : kKEnd, g_l.flying ? kHover : kClipNone);
        }
        break;
    case Kame::End:
        if (in >= ClipMs(kKEnd)) g_l.kame = Kame::Idle;
        break;
    }
    // the look follows him
    if (g_l.look.ballOn) DrawBall(g_l.look, me, dir);
    if (g_l.look.beamOn) {
        const ue_wrap::FVector end = BeamEnd(E::GetCameraLocation(), dir, me, nullptr);
        DrawBeam(g_l.look, BeamStart(me, dir), end);
    }
}

void TickTransform() {
    const int phase = coop::goku_quirks::FormPhase();
    const int64_t inPhase = coop::goku_quirks::FormPhaseMs();
    const int64_t now = NowMs();
    if (phase != 1) { g_l.transformPlayed = false; }
    if (phase == 1 && !g_l.transformPlayed && inPhase >= kTransformLeadMs) {
        g_l.transformPlayed = true;
        LocalOneShot(kTransform, kClipNone);
        ue_wrap::FVector at{};
        E::TryGetActorLocation(g_l.me, at);
        PlayAt(kSTransform, at);
        PlayAt(kSPowerUp, at, 0.8f);
        g_l.voiceTransformAt = true;
        g_l.voiceTransformMs = now + 1000;
        SendCue(N::kGokuKitCueFx, kFxTransform);
    }
    if (g_l.voiceTransformAt && now >= g_l.voiceTransformMs) {
        g_l.voiceTransformAt = false;
        ue_wrap::FVector at{};
        E::TryGetActorLocation(g_l.me, at);
        PlayAt(kSVoiceTransform, at);
    }
}

void LocalReset(const char* why) {
    if (g_l.flying) EndFlight(false);
    KameCancel(why);
    LookAllOff(g_l.look, g_l.me);
    if (g_l.look.clip != kClipNone) LocalClip(kClipNone);
}

void TickLocal() {
    auto& reg = coop::players::Registry::Get();
    void* me = reg.Local();
    if (me != g_l.me) {
        if (g_l.me) LocalReset("a new body");
        g_l = Local{};
        g_l.me = me;
    }
    if (!me || !R::IsLive(me)) { g_qOwned.store(false, std::memory_order_release); return; }
    const std::string& skin = coop::local_body::LocalSkinName();
    g_l.goku = skin.rfind("goku_kakarot_", 0) == 0;
    const int phase = g_l.goku ? coop::goku_quirks::FormPhase() : 0;
    const bool ssj = g_l.goku && (phase >= 2 || (phase == 1 && coop::goku_quirks::FormPhaseMs() >= 2900));
    const bool wasSsj = g_l.ssj;
    g_l.ssj = ssj && phase >= 2;   // flight and the Kamehameha once the change is done
    g_qOwned.store(g_l.ssj, std::memory_order_release);
    if (!g_l.goku) {
        if (wasSsj || g_l.flying || g_l.look.auraOn) LocalReset("not Goku");
        return;
    }
    RetryAssets();
    TickTransform();
    // the aura's loop (the local player hears it; his own aura meshes are not drawn, they would fill his view)
    if (ssj && !g_l.look.auraOn) DrawAura(g_l.look, me, false);
    else if (!ssj && g_l.look.auraOn) LookAuraOff(g_l.look, me, true);
    const bool input = InputOk();
    TickFlight(input);
    TickKame(input);
    // A drop from high up outlasts kFallGuardMs: while he still falls from a flight, the guard stays ahead of him.
    if (g_l.dropGuard) {
        if (!g_l.flying && ModeOf(me) == kModeFalling) coop::goku_quirks::HoldFallGuardUntil(NowMs() + kFallGuardTailMs);
        else g_l.dropGuard = false;
    }
    // A looping flight take, repeated for a peer that joined (or respawned his puppet) after it began.
    if (g_l.flying && g_l.look.clip < kClips && kClipDefs[g_l.look.clip].loop) {
        const int64_t now = NowMs();
        if (now - g_l.clipStateAt >= kClipStateEveryMs) {
            g_l.clipStateAt = now;
            SendCue(N::kGokuKitCueClipState, g_l.look.clip);
        }
    }
    // a one-shot over: the take after it
    if (g_l.oneShotUntil != 0 && NowMs() >= g_l.oneShotUntil) {
        g_l.oneShotUntil = 0;
        if (g_l.kame == Kame::Idle) LocalClip(g_l.flying ? (g_l.afterOneShot != kClipNone ? g_l.afterOneShot : kHover)
                                                         : g_l.afterOneShot);
    }
}

// ---- the others ----
struct Remote {
    void* body = nullptr;
    Look look;
    int64_t beamUntil = 0;
};
Remote g_r[coop::players::kMaxPeers];

void* PuppetOf(uint8_t slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot >= coop::players::kMaxPeers || reg.LifeOf(slot) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(slot);
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}

void TickRemotes() {
    for (int i = 0; i < coop::players::kMaxPeers; ++i) {
        const uint8_t slot = static_cast<uint8_t>(i);
        Remote& r = g_r[i];
        void* body = PuppetOf(slot);
        if (body != r.body) {
            LookAllOff(r.look, r.body);
            r = Remote{};
            r.body = body;
        }
        if (!body) continue;
        const std::string& skin = coop::player_handshake::SkinForSlot(i);
        const bool ssj = skin.rfind("goku_kakarot_ssj", 0) == 0;
        if (ssj) DrawAura(r.look, body, true);
        else if (r.look.auraOn) LookAuraOff(r.look, body, true);
        if (!r.look.ballOn && !r.look.beamOn) continue;
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
        ue_wrap::FVector dir = rp ? rp->GetLatestAimDirection() : ue_wrap::FVector{};
        if (Len(dir) < 0.5f) dir = E::GetActorForwardVector(body);
        dir = Unit(dir);
        if (r.look.ballOn) DrawBall(r.look, body, dir);
        if (r.look.beamOn) {
            ue_wrap::FVector eye{};
            if (!rp || !rp->TryGetEyePosition(eye)) eye = BeamStart(body, dir);
            DrawBeam(r.look, BeamStart(body, dir), BeamEnd(eye, dir, body, nullptr));
            if (NowMs() >= r.beamUntil) LookBeamOff(r.look);   // a lost "off"
        }
    }
}

}  // namespace

void SetSession(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    TickLocal();
    TickRemotes();
}

bool IsKitCue(uint8_t kind) {
    return kind == N::kGokuKitCueClip || kind == N::kGokuKitCueFx || kind == N::kGokuKitCueClipState;
}

void OnCue(uint8_t slot, uint8_t kind, uint8_t pick) {
    if (slot >= coop::players::kMaxPeers || slot == coop::players::Registry::Get().LocalPeerId()) return;
    void* body = PuppetOf(slot);
    if (!body) return;
    Remote& r = g_r[slot];
    if (r.body != body) {
        LookAllOff(r.look, r.body);
        r = Remote{};
        r.body = body;
    }
    ue_wrap::FVector at{};
    E::TryGetActorLocation(body, at);
    if (kind == N::kGokuKitCueClipState) {   // a repeat: only a looping take this puppet does not play yet
        if (pick >= kClips || !kClipDefs[pick].loop || r.look.clip == pick) return;
        r.look.clip = pick;
        PlayOn(body, pick);
        return;
    }
    if (kind == N::kGokuKitCueClip) {
        if (pick != kClipNone && pick >= kClips) return;
        r.look.clip = pick;
        PlayOn(body, pick);
        return;
    }
    switch (pick) {
    case kFxBallOn:
        r.look.ballOn = true;
        PlayAt(kSCharge, at);
        PlayAt(kSVoiceCharge, at);
        break;
    case kFxBallOff:
        LookBallOff(r.look);
        break;
    case kFxBeamOn:
        r.look.beamOn = true;
        r.beamUntil = NowMs() + kBeamHoldMs + 2000;
        PlayAt(kSFire, at);
        PlayAt(kSVoiceFire, at);
        break;
    case kFxBeamOff:
        LookBeamOff(r.look);
        break;
    case kFxTransform:
        PlayAt(kSTransform, at);
        PlayAt(kSPowerUp, at, 0.8f);
        PlayAt(kSVoiceTransform, at);
        break;
    default:
        break;
    }
}

void OnSessionEnd() {
    // The kit ticks only inside a session: whatever it holds is let go now, or a host who stops hosting in flight
    // stays in the air at the kit's speeds with Q swallowed, and the others' ball / beam / aura meshes stay standing.
    void* me = g_l.me;
    if (me && R::IsLive(me)) LocalReset("the session ended");
    else LookAllOff(g_l.look, nullptr);
    g_l = Local{};
    g_qOwned.store(false, std::memory_order_release);
    for (Remote& r : g_r) {
        LookAllOff(r.look, r.body && R::IsLive(r.body) ? r.body : nullptr);
        r = Remote{};
    }
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t) {
    if ((msg != WM_KEYDOWN && msg != WM_KEYUP) || wParam != 'Q') return false;
    if (!g_qOwned.load(std::memory_order_acquire)) return false;
    return coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam));
}

}  // namespace coop::goku_kit
