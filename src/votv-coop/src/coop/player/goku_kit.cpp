// coop/player/goku_kit.cpp -- see coop/player/goku_kit.h.
//
// Reused (template rule): goku_quirks' movement verbs (CharacterMovementComponent.SetMovementMode, the member offsets
// read by name) and its fall-damage guard; puppet_punch's AnimInstance read off a body mesh and the two puppet bodies;
// teto_visit's StaticMeshActor props (mobility 2, SetStaticMesh, collision off) for the FX meshes; hero_voice's
// HeroCue for the wire; hit_intent's client addDamage watch (a ki verb added) for the beam's hit; scare_fights'
// OnLocalKiHit path for the scares; goku_quirks' SpawnFxAt / HardGroundImpactFx for the impact; skin_effects'
// GameplayStatics.SpawnSoundAttached for the aura's loop; freecam's GetAsyncKeyState read behind the foreground gate.
// The Kamehameha's impact blast (Kam 12-12): perfect_cell's / hyperion_bots' host explosion_C through the explosion
// lane (LaneSpawnScope + SpawnDeferred, captured and sent to every peer), the game's own explosionEcho_Cue and
// shake_explosion_C for the map-wide boom and the camera.

#include "coop/player/goku_kit.h"

#include "coop/comms/chat_feed.h"
#include "coop/input/input_owner.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/goku_quirks.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_passives.h"
#include "coop/player/jack_calls.h"
#include "coop/player/hero_voice.h"
#include "coop/player/ki_fx.h"
#include "coop/player/hit_intent.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/explosion_sync.h"
#include "coop/world/scare_fights.h"

#include "ue_wrap/actors/int_objects.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/actors/vitals.h"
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
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_widget.h"
#include "ue_wrap/engine/scs_rig.h"
#include "ue_wrap/world/explosion.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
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

enum Mesh : uint8_t { kMBeam, kMBeamCore, kMBall, kMBallCore, kMHead, kMAura, kMeshCount };
struct MeshDef { const wchar_t* mesh; const wchar_t* mi; };
const MeshDef kMeshDefs[kMeshCount] = {
    {L"STM_useful_beam_03_00", L"MI_GokuKit_KameBeam"},          // X 0..100, YZ +-50
    {L"STM_useful_kameha_03_00_disp", L"MI_GokuKit_KameBeam"},   // X 0..100, YZ +-25
    {L"STM_useful_kameha_01_00", L"MI_GokuKit_KameBall"},        // X 0..100, YZ +-50
    {L"STM_useful_kameha_10_00", L"MI_GokuKit_KameCore"},        // X 4..53
    {L"STM_useful_kameha_12_00", L"MI_GokuKit_KameBall"},        // X -7..114, YZ +-67
    // The Valheim mod's SS aura tube (RacesPoC GokuFx): open both ends, the ends faded out in its vertex colour.
    {L"STM_useful_kameha_05_00", L"MI_GokuKit_SSJAuraTube"},     // X 0..30.5 (its length), YZ +-68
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
constexpr float kBeamCm = 100000.f;          // 1 km: the beam's trace (and its look) reaches this far (Kam 12-12: it was
                                            // 60 m, and a shot past that blew up in the air at its end)
constexpr float kBeamDamage = 1500.f;        // the game's addDamage on what it hits (hit_intent::kKiMaxDamage on a client)
constexpr float kBeamImpulse = 60000.f;
constexpr float kScareDamage = 10.f;         // Kam: "10 HP to the Krampus, Insomniac or figura"
constexpr float kScareRadiusCm = 200.f;
constexpr float kBeamWidth = 0.7f;           // x 100 cm
constexpr float kAuraVolume = 0.6f;
float g_beamWidthNow = 1.f;                  // DrawBeam's width factor, set by its caller to that Kamehameha's power

// ---- the Kamehameha's charge (Kam 12-12: a short under-powered "Kamehame-HA!" and the long chant) ----
// Q held kMinChargeMs..kShortMaxMs: the short one (its "Kamehame..." then the beam's "HA!"), half damage, a thinner
// beam. Held past the chant's build (kChantBuildMs): the full one, "HAAAAA!" on the release. Between: the chant is cut
// and the short "HA!" fires, the power between. The charge's level (0..kLevelMax, by the hold time) rides the fire
// cue: the shake's reach, the shockwave ring and the host's push grow with it.
constexpr int64_t kShortMaxMs = 2500;
constexpr int64_t kChantBuildMs = 5000;      // goku_kit_vo_chant: "Ka...me...ha...me..." is said by here (measured)
constexpr int64_t kShortSayMs = 700;         // the short "Kamehame..." (0.91 s) runs this long before the fire starts
constexpr uint8_t kLevelMax = 31;
constexpr uint8_t kLevelShortMax = 11;       // a level at or under this is a short release (kShortMaxMs)
float KamePower(uint8_t level) {             // the damage and width factor: 0.5 short .. 1 full
    if (level >= kLevelMax) return 1.f;
    if (level <= kLevelShortMax) return 0.5f;
    return 0.5f + 0.5f * static_cast<float>(level) / static_cast<float>(kLevelMax);
}
int64_t KameHoldMs(uint8_t level) {          // kame_fire is held this long: 1 s .. 3 s
    return 1000 + 2000 * static_cast<int64_t>(level) / kLevelMax;
}
// The Kamehameha's hunger (Kam 12-12 "3 debuffs": "when Goku uses Kame his Hunger gets CHUGGED (When in SS Min to have
// is 10% and wont go down any more)"): each one fired takes food (the 0..100 meter) by its level, a short one
// kKameFoodShort, the full chant kKameFoodFull, between them by the level. While Super Saiyan this never takes him under
// kKameFoodSsFloor (it leaves him where he is if he is already under it); out of SS it may reach 0, and the game's own
// starving follows. His own machine, his own pawn (vitals Field::Food), with the host's net.hero_passives rule on.
constexpr float kKameFoodShort = 8.f, kKameFoodFull = 25.f, kKameFoodSsFloor = 10.f;
float KameFood(uint8_t level) {
    if (level >= kLevelMax) return kKameFoodFull;
    if (level <= kLevelShortMax) return kKameFoodShort;
    return kKameFoodShort + (kKameFoodFull - kKameFoodShort) * static_cast<float>(level) / static_cast<float>(kLevelMax);
}
void KameHunger(uint8_t level, bool ssj) {
    namespace V = ue_wrap::vitals;
    if (!coop::hero_passives::RuleOn()) return;
    float food = 0.f;
    if (!V::Read(V::Field::Food, &food) || !std::isfinite(food)) return;
    const float bottom = ssj ? (std::min)(kKameFoodSsFloor, food) : 0.f;
    const float want = (std::max)(bottom, food - KameFood(level));
    if (want < food && V::Write(V::Field::Food, want))
        UE_LOGI("goku_kit: the Kamehameha (level %d) ate %.1f food: %.1f -> %.1f%s", level,
                static_cast<double>(food - want), static_cast<double>(food), static_cast<double>(want),
                ssj ? " (SS floor 10)" : "");
}
constexpr float kShakeMinCm = 1500.f, kShakeFullCm = 4000.f;   // the camera shake's reach (Kam: full = ~40 m)
constexpr float kRingMinCm = 300.f, kRingFullCm = 2000.f;      // the shockwave ring's and the push's radius
constexpr float kPushMin = 2000.f, kPushFull = 12000.f;        // RadialForceComponent.ImpulseStrength (kg cm/s)
constexpr int64_t kRingMs = 600;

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
struct FxActor { void* a = nullptr; int32_t idx = -1; void* mid = nullptr; };   // mid: its slot 0's MID (owned by its component)
bool FxLive(const FxActor& f) { return f.a && R::IsLiveByIndex(f.a, f.idx); }
void FxKill(FxActor& f) {
    if (FxLive(f)) E::DestroyActor(f.a);
    f = FxActor{};
}
bool FxMake(FxActor& f, uint8_t m, const ue_wrap::FVector& at) {
    if (FxLive(f)) return true;
    f.mid = nullptr;   // a dead actor's MID went with it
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
    FxActor ball, ballCore, ballShell, beam, beamCore, head;
    FxActor auraTubes[2];
    void* auraSound = nullptr;
    int32_t auraSoundIdx = -1;   // its object index: a pointer alone may name a recycled object once it auto-destroyed
    void* ballLight = nullptr;   // the ball's point light: a component on ballCore's actor, gone with it
    int32_t ballLightIdx = -1;
    void* ballLightOn = nullptr; // the core actor the light was added to (one add per core spawn)
    bool ballOn = false, beamOn = false, auraOn = false;
    uint8_t clip = kClipNone;
};

// ---- the charging ball (Kam 12-12: "a glowing blue ball with glow effects when held") ----
// Before (u7_rips prev\ball\ball_before.png): kameha_01 + kameha_10 at a fixed 0.35 with the MIs' own strengths (x4 / x3):
// a flat pale-cyan disc. Now (ball_after_half / _full): it grows with the hold from kBallMinCm to kBallFullCm across at
// the full charge (kChantBuildMs), breathing; the ball's MID is a deeper cyan-blue at a lower strength (M_GokuKit_FX_Add
// is additive: the edge reads by its noise, no opaque blob), the water core inside it pulses, and kameha_12 (the beam's
// head) at kBallShellK of it is a faint spinning glow shell. A blue point light on the core lights the ground, rising with
// the charge. The local Goku in first person sees his own ball in front of his view (his body's hands are not on his
// screen); the others see it at his puppet's right hand.
constexpr float kBallMinCm = 10.f, kBallFullCm = 45.f;
constexpr float kBallCoreK = 0.3f, kBallShellK = 1.35f;
constexpr float kBallColor[4] = {0.04f, 0.42f, 1.f, 1.f};      // MI_GokuKit_KameBall's "color" (its own 0.1, 0.35, 1)
constexpr uint32_t kBallLightColor = 0xFF46B4FFu;              // ARGB: cyan-blue
constexpr float kBallLightMin = 1500.f, kBallLightFull = 24000.f, kBallLightRadiusCm = 1200.f;
constexpr float kFpBallAheadCm = 55.f, kFpBallDownCm = 22.f;   // first person: ahead (+0.6 x its size) and under the view
constexpr float kFpBallGain = 0.75f, kFpLightK = 0.4f;         // ... a little dimmer so close to the eye
constexpr float kFpEyeCm = 100.f;                              // the camera this near his head: first person

void* g_setVecFn = nullptr;
// The FX actor's slot 0 MID (made once; the first time it is tinted to `rgba` when given).
void* FxMid(FxActor& f, const float* rgba) {
    if (f.mid || !FxLive(f)) return f.mid;
    void* comp = E::GetStaticMeshComponent(f.a);
    f.mid = comp ? E::CreateDynamicMaterialInstance(comp, 0) : nullptr;
    if (f.mid && rgba) {
        if (!g_setVecFn)
            if (void* c = R::FindClass(L"MaterialInstanceDynamic")) g_setVecFn = R::FindFunction(c, L"SetVectorParameterValue");
        if (g_setVecFn) {
            ue_wrap::ParamFrame fr(g_setVecFn);
            const R::FName n = ue_wrap::fname_utils::StringToFName(L"color");
            if (fr.valid() && fr.SetRaw(L"ParameterName", &n, sizeof(n)) && fr.SetRaw(L"Value", rgba, 16))
                ue_wrap::Call(f.mid, fr);
        }
    }
    return f.mid;
}
void FxStrength(FxActor& f, float strength, const float* rgba = nullptr) {
    if (void* mid = FxMid(f, rgba)) E::SetScalarParameterValue(mid, L"strength", strength);
}

// The charge's share (0..1) of the full one, from its start.
float ChargeFrac(int64_t chargeAt) {
    if (chargeAt == 0) return 0.f;
    const float t = static_cast<float>(NowMs() - chargeAt) / static_cast<float>(kChantBuildMs);
    return t < 0.f ? 0.f : t > 1.f ? 1.f : t;
}
float BallCm(float cf) { return kBallMinCm + (kBallFullCm - kBallMinCm) * cf; }

// The ball centred at `c`, toward `dir`, at the charge's share `cf`; `gain` its brightness, `lightK` its light's.
void DrawBallAt(Look& l, const ue_wrap::FVector& c, const ue_wrap::FVector& dir, float cf, float gain, float lightK) {
    const float t = static_cast<float>(NowMs() % 3600000) * 0.001f;
    const float pulse = 1.f + 0.05f * std::sin(t * 9.f) + 0.03f * std::sin(t * 23.f);
    const float core = 0.75f + 0.25f * std::sin(t * 14.f);
    const float d = BallCm(cf) * pulse;
    const ue_wrap::FRotator r = RotOf(dir);
    const float sb = d / 100.f;                   // kameha_01: X 0..100, YZ +-50
    const float sk = kBallCoreK * d / 49.f;       // kameha_10: X 4..53
    const float ss = kBallShellK * d / 134.f;     // kameha_12: X -7..114, YZ +-67
    if (FxMake(l.ball, kMBall, c)) {
        FxPlace(l.ball, Add(c, Mul(dir, -50.f * sb)), r, ue_wrap::FVector{sb, sb, sb});
        FxStrength(l.ball, (0.7f + 0.6f * cf) * gain, kBallColor);
    }
    if (FxMake(l.ballCore, kMBallCore, c)) {
        FxPlace(l.ballCore, Add(c, Mul(dir, -28.5f * sk)), r, ue_wrap::FVector{sk, sk, sk});
        FxStrength(l.ballCore, (1.2f + 1.0f * cf) * core * gain);
    }
    if (FxMake(l.ballShell, kMHead, c)) {
        const ue_wrap::FRotator spin{r.Pitch, r.Yaw, std::fmod(t * 90.f, 360.f)};
        FxPlace(l.ballShell, Add(c, Mul(dir, -53.5f * ss)), spin, ue_wrap::FVector{ss, ss, ss});
        FxStrength(l.ballShell, (0.22f + 0.28f * cf) * (0.85f + 0.15f * std::sin(t * 6.f)) * gain, kBallColor);
    }
    // the light: once per core actor (scs_rig adds a component each call), then its intensity each tick
    if (FxLive(l.ballCore)) {
        if (l.ballLightOn != l.ballCore.a) {
            l.ballLightOn = l.ballCore.a;
            void* comp = E::GetStaticMeshComponent(l.ballCore.a);
            l.ballLight = comp ? ue_wrap::scs_rig::AddGlowLightAt(l.ballCore.a, comp, kBallLightColor, kBallLightMin * lightK,
                                                                  kBallLightRadiusCm, 28.5f, 0.f, 0.f)
                               : nullptr;
            l.ballLightIdx = l.ballLight ? R::InternalIndexOf(l.ballLight) : -1;
            if (!l.ballLight) UE_LOGW("goku_kit: the Kamehameha ball's light could not be added");
        }
        if (l.ballLight && R::IsLiveByIndex(l.ballLight, l.ballLightIdx))
            E::SetLightIntensity(l.ballLight, (kBallLightMin + (kBallLightFull - kBallLightMin) * cf) * (0.8f + 0.2f * core) * lightK);
    }
}
// The ball at `body`'s right hand, toward `dir` (Kakarot's charge point: 10 cm out and 10 cm under the hand, plus its
// growing radius).
void DrawBall(Look& l, void* body, const ue_wrap::FVector& dir, float cf) {
    void* bodies[2];
    ue_wrap::FVector hand{};
    bool have = Bodies(body, bodies) > 0 && E::GetBoneWorldLocationByName(bodies[0], L"hand_R", hand);
    if (!have && !E::TryGetActorLocation(body, hand)) return;
    const ue_wrap::FVector c = Add(Add(hand, Mul(dir, 10.f + 0.5f * BallCm(cf))), ue_wrap::FVector{0.f, 0.f, -10.f});
    DrawBallAt(l, c, dir, cf, 1.f, 1.f);
}
// The local Goku's: in front of his view in first person, else at his hand.
void DrawLocalBall(Look& l, void* me, float cf) {
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const ue_wrap::FRotator cr = E::GetCameraRotation();
    const ue_wrap::FVector fwd = DirOf(cr);
    ue_wrap::FVector c{};
    float half = E::GetActorCharacterHalfHeight(me);
    if (!(half > 10.f)) half = 90.f;
    bool fp = false;
    if (E::TryGetActorLocation(me, c)) {
        const ue_wrap::FVector head{c.X, c.Y, c.Z + half * 0.8f};
        fp = Len(ue_wrap::FVector{cam.X - head.X, cam.Y - head.Y, cam.Z - head.Z}) <= kFpEyeCm;
    }
    if (!fp) { DrawBall(l, me, fwd, cf); return; }
    const float p = cr.Pitch * 0.0174532925f, y = cr.Yaw * 0.0174532925f;
    const ue_wrap::FVector up{-std::sin(p) * std::cos(y), -std::sin(p) * std::sin(y), std::cos(p)};
    const ue_wrap::FVector at = Add(Add(cam, Mul(fwd, kFpBallAheadCm + 0.6f * BallCm(cf))), Mul(up, -kFpBallDownCm));
    DrawBallAt(l, at, fwd, cf, kFpBallGain, kFpLightK);
}
void DrawBeam(Look& l, const ue_wrap::FVector& from, const ue_wrap::FVector& to) {
    const ue_wrap::FVector d = {to.X - from.X, to.Y - from.Y, to.Z - from.Z};
    const float len = (std::max)(50.f, Len(d));
    const ue_wrap::FVector u = Unit(d);
    const ue_wrap::FRotator r = RotOf(u);
    const float w = kBeamWidth * g_beamWidthNow;   // the Kamehameha's power (KamePower): a short one is thinner
    if (FxMake(l.beam, kMBeam, from)) FxPlace(l.beam, from, r, ue_wrap::FVector{len / 100.f, w, w});
    const float c = g_beamWidthNow;
    if (FxMake(l.beamCore, kMBeamCore, from)) FxPlace(l.beamCore, from, r, ue_wrap::FVector{len / 100.f, c, c});
    if (FxMake(l.head, kMHead, to)) FxPlace(l.head, Add(to, Mul(u, -53.f * c)), r, ue_wrap::FVector{c, c, c});
}
void LookBallOff(Look& l) {
    FxKill(l.ball);
    FxKill(l.ballCore);   // its light goes with it
    FxKill(l.ballShell);
    l.ballLight = nullptr;
    l.ballLightIdx = -1;
    l.ballLightOn = nullptr;
    l.ballOn = false;
}
void LookBeamOff(Look& l) { FxKill(l.beam); FxKill(l.beamCore); FxKill(l.head); l.beamOn = false; }
void LookAuraOff(Look& l, void* owner, bool sound) {
    for (FxActor& t : l.auraTubes) FxKill(t);
    LoopOff(l.auraSound, l.auraSoundIdx, owner);   // (an older loop; the aura's sounds are TickKitSounds' now)
    (void)sound;   // the "off" sound: TickKitSounds, when the aura ends on the same body
    l.auraOn = false;
}
// The aura (Kam 12-12 "polish the Ki Aura like Valheims"): RacesPoC GokuFx's SS aura, two of Kakarot's aura tubes stood
// up over his feet, additive gold (1, 0.62, 0.1; GokuFx's 0.82 / 0.25 tonemaps to cream) at GokuFx's strength (legacy Particles/Additive: 2 x tint 0.55 ~ 1.1 for
// the outer, x 0.6 for the second), the lines scrolling up (PanV, UE V runs down the tube), one spinning 140 deg/s, the
// other -95, flickering against each other (0.85 + 0.15 sin 37t sin 13t). Hugging him: ~0.9 / ~1.05 m across (GokuFx's
// 1.4 / 1.7 m read as a wall at VotV's camera distances) and up to just over his head (Goku 187 cm, Vegeta's
// kHeightCm; fixed cm, as the capsule's half height undershoots the skin), with a slight breathing pulse.
struct AuraTube { float spinDps, lengthCm, widthCm, strength, panV; };
constexpr AuraTube kAuraTubes[2] = {{140.f, 210.f, 90.f, 0.9f, 1.7f}, {-95.f, 180.f, 104.f, 0.55f, 2.3f}};
constexpr float kAuraTubeLenCm = 30.5f, kAuraTubeWideCm = 137.f;   // STM_useful_kameha_05_00 at scale 1

void AuraTubeMid(FxActor& f, const AuraTube& t) {
    if (f.mid || !FxLive(f)) return;
    void* comp = E::GetStaticMeshComponent(f.a);
    f.mid = comp ? E::CreateDynamicMaterialInstance(comp, 0) : nullptr;
    if (f.mid) E::SetScalarParameterValue(f.mid, L"PanV", t.panV);
}

// The aura around `body` (a puppet: the local player would see the inside of it): the two tubes, and the loop.
void DrawAura(Look& l, void* body, bool meshes) {
    ue_wrap::FVector c{};
    if (!E::TryGetActorLocation(body, c)) return;
    float half = E::GetActorCharacterHalfHeight(body);
    if (!(half > 10.f)) half = 90.f;
    const ue_wrap::FVector feet{c.X, c.Y, c.Z - half};
    l.auraOn = true;   // its loop: TickKitSounds (hero_voice's goku_kit_aura_loop, not a UE AudioComponent)
    if (!meshes) return;
    const int64_t ms = NowMs();
    const float t = static_cast<float>(ms % 3600000) * 0.001f;   // an hour's wrap keeps the float's seconds fine
    const float flick = 0.85f + 0.15f * std::sin(t * 37.f) * std::sin(t * 13.f);
    const float pulse = 1.f + 0.035f * std::sin(t * 7.3f) * std::sin(t * 2.9f + 1.f);
    const ue_wrap::FVector base{feet.X, feet.Y, feet.Z - 4.f};   // the faded bottom rim just under his soles
    for (int i = 0; i < 2; ++i) {
        const AuraTube& a = kAuraTubes[i];
        FxActor& f = l.auraTubes[i];
        if (!FxMake(f, kMAura, base)) continue;
        AuraTubeMid(f, a);
        const float spin = std::fmod(t * a.spinDps, 360.f);
        const float wide = a.widthCm / kAuraTubeWideCm * pulse;
        const float len = a.lengthCm / kAuraTubeLenCm * (1.f + 0.5f * (pulse - 1.f));
        // pitch 90 stands its +X (the length) up; the roll then turns it about that axis
        FxPlace(f, base, ue_wrap::FRotator{90.f, 0.f, spin}, ue_wrap::FVector{len, wide, wide});
        if (f.mid) E::SetScalarParameterValue(f.mid, L"strength", a.strength * (i == 0 ? flick : 2.f - flick));
    }
}
void LookAllOff(Look& l, void* owner) {
    LookBallOff(l);
    LookBeamOff(l);
    LookAuraOff(l, owner, false);
}

// The beam's line from `eye` along `dir`: its end (the first blocking hit, else kBeamCm out), and what it hit.
// The impact uses only a real hit (KameImpactTick): nothing on the line, no blast.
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
enum FxOp : uint8_t { kFxBallOn = 1, kFxBallOff, kFxBeamOn, kFxBeamOff, kFxTransform,
                      kFxShortSay,           // a short release: the chant cut, "Kamehame..." said before the fire
                      kFxFireLevel = 0x40 }; // | the charge's level (0..kLevelMax): the beam on, its sounds, shake, ring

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

// ---- the Super Saiyan lines (Kam 12-12, Fish "Goku: SS": chatter.tsv SS_* scenes, role GOKU) ----
// One random line of a moment, said by the local Goku only (an aside on his body at the hero lines level) and sent as a
// kGokuKitCueFx pick kFxSsLine | scene << 3 | order, so every other peer says it at his body (3D). A line waits for his
// body to be quiet (no chatter / event line, no GOKU_*_FIGHT line, no kit shout, no story event) or is dropped.
enum SsScene : uint8_t { kSsTransform, kSsIdle, kSsFly, kSsKameFull, kSsFight, kSsWin, kSsFriend, kSsEnd, kSsScenes };
constexpr const char* const kSsIds[kSsScenes] = {"SS_TRANSFORM", "SS_IDLE",   "SS_FLY",    "SS_KAME_FULL",
                                                 "SS_FIGHT",     "SS_WIN",    "SS_FRIEND", "SS_END"};
constexpr uint8_t kFxSsLine = 0x80;   // | scene << 3 | order (1..7): 0x80..0xBF, past the fire levels' 0x40..0x7F
constexpr int kSsMaxOrder = 7;
constexpr int64_t kSsIdleMinMs = 60000, kSsIdleSpanMs = 60000;   // every 60-120 s while Super Saiyan and idle
constexpr int64_t kSsNotFightingMs = 15000;                      // idle: no blow on a scare for this long
constexpr int64_t kSsFlyGapMs = 45000;
constexpr int64_t kSsKameFullHeldMs = 5000, kSsKameAfterMs = 1500;
constexpr unsigned kSsFightPct = 30;
constexpr int64_t kSsFightGapMs = 8000, kSsFightDelayMs = 700;   // the delay: a GOKU_*_FIGHT line cued by the host first
constexpr int64_t kSsWinQuietMs = 1200;                          // the fight queue's gap between two lines is <= 1 s
constexpr float kSsFriendCm = 500.f;
constexpr int64_t kSsFriendGapMs = 3 * 60 * 1000;
struct SsLocal {
    void* me = nullptr;
    bool wasSsj = false;
    int64_t busyUntil = 0, quietSince = 0;
    int64_t transformDue = 0, transformGiveUp = 0;
    int64_t idleAt = 0;
    int64_t flyNext = 0, flyDue = 0;
    int64_t kameDue = 0, kameGiveUp = 0;
    int64_t lastHitMs = 0, fightNext = 0, fightDue = 0;
    int64_t winDue = 0, winGiveUp = 0;
    bool winAfter = false, winSeen = false;
    int64_t friendNext = 0, friendDue = 0, friendScanAt = 0;
    bool nearPeer[coop::players::kMaxPeers] = {};
    int64_t endDue = 0, endGiveUp = 0;
};
SsLocal g_ss;
std::minstd_rand g_ssRng{std::random_device{}()};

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
    if (NowMs() >= g_ss.flyNext) g_ss.flyDue = NowMs() + 250;   // SS_FLY, at most once per 45 s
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

// ---- the kit's own sounds (Kam 12-12 "missing Kamehame sounds" + flight) ----
// The pak's SoundWaves (PlayAt: UE's PlaySoundAtLocation) loaded and were played in Kam's test, yet nothing was
// heard, and they never followed the mod's sliders: every other mod sound is a loose WAV played by hero_voice's own
// device. So the Kamehameha's lines, its ki and the flight's wind are loose WAVs too (u7_rips\audio_loose, built by
// scripts\make_kit_loose_u7.py), through hero_voice::KitPlay: lines at the "Hero lines" level, the rest at "Mod
// effects", 3D at the body for the others, unplaced for him. Each peer plays them off the kit's own cues.
namespace HV = coop::hero_voice;
constexpr int kLaneVoice = 0, kLaneKi = 1, kLaneFlyLoop = 2, kLaneFly = 3;
constexpr const char* kVoShortCharge = "goku_kit_vo_short_charge";   // "Kamehame..." 0.91 s (V_C001A_SKL_01)
constexpr const char* kVoShortFire = "goku_kit_vo_short_fire";       // "HAAAA!" 1.49 s (V_C001A_SKL_02)
constexpr const char* kVoChant = "goku_kit_vo_chant";                // "Ka...me...ha...me..." 7.85 s (DLC06 C6_010_6310)
constexpr const char* kVoChantFire = "goku_kit_vo_chant_fire";       // "HAAAAAAAAAAA!" 5.26 s (C6_010_6320)
constexpr const char* kKiChargeSnd = "goku_kit_kame_charge";         // 2.66 s
constexpr const char* kKiFireSnd = "goku_kit_kame_fire";             // 2.95 s
constexpr const char* kFlyLoopSnd = "goku_kit_fly_loop";             // Kakarot's field flight wind, looped
constexpr const char* kFlyWhooshSnd = "goku_kit_fly_whoosh";         // take-off and dash
constexpr const char* kFlyStopSnd = "goku_kit_fly_stop";
// The Super Saiyan's (scripts\make_kit_ssj_loose_u7.py: the pak's own takes, loose)
constexpr int kLaneAura = 4, kLaneSsj = 5, kLaneSsj2 = 6;
constexpr const char* kSsjTransformSnd = "goku_kit_ssj_transform";   // 2.35 s
constexpr const char* kSsjPowerUpSnd = "goku_kit_ssj_powerup";       // 2.64 s
constexpr const char* kVoTransform = "goku_kit_vo_transform";        // 0.80 s
constexpr const char* kAuraLoopSnd = "goku_kit_aura_loop";           // 3.75 s loop
constexpr const char* kAuraOffSnd = "goku_kit_aura_off";             // 1.35 s
constexpr float kAuraGain = 0.25f, kAuraOffGain = 0.5f, kAuraRangeCm = 2000.f;
constexpr float kPowerUpGain = 0.8f, kSsjRangeCm = 4500.f;
constexpr int64_t kVoTransformDelayMs = 1000;   // the voice a second after the transform's start (as the local's was)
constexpr const char* const kKitSnds[] = {kVoShortCharge, kVoShortFire, kVoChant, kVoChantFire, kKiChargeSnd,
                                          kKiFireSnd, kFlyLoopSnd, kFlyWhooshSnd, kFlyStopSnd, kSsjTransformSnd,
                                          kSsjPowerUpSnd, kVoTransform, kAuraLoopSnd, kAuraOffSnd};
constexpr float kVoiceRangeCm = 6000.f;      // the shouts carry 60 m
constexpr float kKiRangeCm = 4500.f;
// The full Kamehameha (Kam 12-12: "shake the whole map and he should be heard across the whole map when full charge").
// kMapFarCm: past the map's far corner from anywhere on it. hero_voice's fall-off is 1 - distance / range, so at
// kKameWorldRangeCm a player at kMapFarCm still hears it at ~60%, nobody on the map at 0. The chant's reach grows to it
// from the short one's end (kShortMaxMs: no short release is changed) to the full one's (kChantBuildMs); the full
// release's "HAAAAA!" and blast start at it.
constexpr float kMapFarCm = 300000.f;          // 3 km
constexpr float kKameWorldRangeCm = 750000.f;  // ~60% left at kMapFarCm
int64_t g_chantAt[coop::players::kMaxPeers] = {};   // a remote Goku's charge start (his chant on our side), or 0
constexpr float kFlyGain = 0.12f, kFlyFxGain = 0.15f;   // Kam: the flight "pretty silent"
constexpr float kFlyRangeCm = 1500.f;
size_t g_kitWarm = 0;                        // the next clip KitWarm loads (one a tick)
// The local Kamehameha's release: the short "Kamehame..." being said before the fire (saying, until fireAt), and the
// level the fire carries.
struct KameRelease { bool saying = false; int64_t fireAt = 0; uint8_t level = 0; int64_t heldMs = 0; };
KameRelease g_kx;
uint8_t g_rLevel[coop::players::kMaxPeers] = {};   // the others' last fire level (their beam's width)

// `slot` < 0: the local player.
void KitSay(int lane, int slot, const char* name, float gain, bool line, float range, bool loop = false) {
    HV::KitPlay(lane, slot < 0 ? 0 : slot, slot < 0, name, gain, line, loop, range);
}
void KitHush(int lane, int slot) { HV::KitStop(lane, slot < 0 ? 0 : slot, slot < 0); }
void KitWarm() {
    if (g_kitWarm < sizeof(kKitSnds) / sizeof(kKitSnds[0])) HV::KitLoad(kKitSnds[g_kitWarm++]);
}

// ---- the charge's hum (Kam 12-12: "a charge up sound for goku to hear of the blast charging") ----
// goku_kit_kame_charge (2.66 s) once was over long before a held charge was. Now it loops for the whole hold, in two
// layers half a clip apart (kLaneKi and kLaneHum2: each loop's 5 ms seam fade and its attack fall in the other's middle,
// so the hum never dips), the gain rising from kHumGainMin at the press to 1 at the full charge (kChantBuildMs), where
// the Super Saiyan power-up burst marks it. Unplaced for the local Goku (he hears it clearly), 3D at the body for the
// others. It stops with the fire (whose ki sound takes kLaneKi), on a cancel, and when a puppet goes.
constexpr int kLaneHum2 = kLaneSsj;   // free while he charges (the transform is over before Q is his)
constexpr float kHumGainMin = 0.45f, kHumGain2 = 0.7f;   // the second layer under the first
constexpr int64_t kHumLayerMs = 1330;                    // half of goku_kit_kame_charge
constexpr int64_t kHumWatchdogMs = 30000;                // a remote's hum with no "off" this long: stopped
struct Hum { int64_t at = 0; bool layer2 = false, fullSaid = false; };
Hum g_hum[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
int HumIdx(int slot) { return slot < 0 ? coop::players::kMaxPeers : slot; }
void HumStop(int slot) {
    Hum& h = g_hum[HumIdx(slot)];
    if (h.at == 0) return;
    KitHush(kLaneHum2, slot);
    h = Hum{};
}

// The charge's start on a body: the long chant from the press, and the ki gathering (the hum's first layer).
void KameChargeSounds(int slot) {
    KitSay(kLaneVoice, slot, kVoChant, 1.f, true, kVoiceRangeCm);
    KitSay(kLaneKi, slot, kKiChargeSnd, kHumGainMin, false, kKiRangeCm, true);
    Hum& h = g_hum[HumIdx(slot)];
    h = Hum{};
    h.at = NowMs();
}
// The hum on every charging body: its second layer, its rising gain, its full-charge burst, a lost loop restarted.
void TickHum(int64_t now) {
    for (int i = 0; i <= coop::players::kMaxPeers; ++i) {
        Hum& h = g_hum[i];
        if (h.at == 0) continue;
        const int slot = i == coop::players::kMaxPeers ? -1 : i;
        const bool local = slot < 0;
        const int64_t held = now - h.at;
        if (!local && held > kHumWatchdogMs) {   // a lost "off"
            KitHush(kLaneKi, slot);
            HumStop(slot);
            continue;
        }
        const float cf = (std::min)(1.f, static_cast<float>(held) / static_cast<float>(kChantBuildMs));
        const float g = kHumGainMin + (1.f - kHumGainMin) * cf;
        if (!HV::KitPlaying(kLaneKi, local ? 0 : slot, local)) KitSay(kLaneKi, slot, kKiChargeSnd, g, false, kKiRangeCm, true);
        if (held >= kHumLayerMs && (!h.layer2 || !HV::KitPlaying(kLaneHum2, local ? 0 : slot, local))) {
            h.layer2 = true;
            KitSay(kLaneHum2, slot, kKiChargeSnd, g * kHumGain2, false, kKiRangeCm, true);
        }
        HV::KitGain(kLaneKi, local ? 0 : slot, local, g);
        HV::KitGain(kLaneHum2, local ? 0 : slot, local, g * kHumGain2);
        // (not once the local Goku let go: his hum runs on to the beam, past kChantBuildMs on a level-30 release)
        if (cf >= 1.f && !h.fullSaid && !(local && g_kx.heldMs != 0)) {
            h.fullSaid = true;
            KitSay(kLaneSsj2, slot, kSsjPowerUpSnd, kPowerUpGain, false, kSsjRangeCm);
        }
    }
}
// The fire on a body: the full "HAAAAA!" or the short "HA!", and the blast.
void KameFireSounds(int slot, uint8_t level) {
    HumStop(slot);   // (its first layer: the fire's ki sound below takes kLaneKi)
    const bool full = level >= kLevelMax;   // the full one is heard across the whole map
    KitSay(kLaneVoice, slot, full ? kVoChantFire : kVoShortFire, 1.f, true, full ? kKameWorldRangeCm : kVoiceRangeCm);
    KitSay(kLaneKi, slot, kKiFireSnd, 1.f, false, full ? kKameWorldRangeCm : kKiRangeCm);
}
// A remote Goku's chant on our side: its reach grows with his hold, the short one's untouched (see kKameWorldRangeCm).
void TickChantReach(int64_t now) {
    for (int i = 0; i < coop::players::kMaxPeers; ++i) {
        if (g_chantAt[i] == 0) continue;
        const int64_t held = now - g_chantAt[i];
        if (held <= kShortMaxMs) continue;
        const float t = (std::min)(1.f, static_cast<float>(held - kShortMaxMs) / static_cast<float>(kChantBuildMs - kShortMaxMs));
        HV::KitRange(kLaneVoice, i, false, kVoiceRangeCm + (kKameWorldRangeCm - kVoiceRangeCm) * t);
        if (t >= 1.f) g_chantAt[i] = 0;   // at the whole map's reach: nothing more to grow
    }
}
void KameHushSounds(int slot) {
    KitHush(kLaneVoice, slot);
    KitHush(kLaneKi, slot);
    HumStop(slot);
}

// The flight's wind on a body: the loop while it flies, a whoosh on the take-off and on a dash, the stop on the end.
struct FlySnd { bool on = false; bool dash = false; };
FlySnd g_flySnd[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
void FlySounds(int slot, bool flying, bool dash) {
    FlySnd& f = g_flySnd[slot < 0 ? coop::players::kMaxPeers : slot];
    if (flying) {
        if (!f.on) KitSay(kLaneFly, slot, kFlyWhooshSnd, kFlyFxGain, false, kFlyRangeCm);
        // (again while it does not sound: the device or the clip may still have been warming)
        if (!f.on || !HV::KitPlaying(kLaneFlyLoop, slot < 0 ? 0 : slot, slot < 0))
            KitSay(kLaneFlyLoop, slot, kFlyLoopSnd, kFlyGain, false, kFlyRangeCm, true);
        if (dash && !f.dash && f.on) KitSay(kLaneFly, slot, kFlyWhooshSnd, kFlyFxGain, false, kFlyRangeCm);
        f.on = true;
        f.dash = dash;
    } else if (f.on) {
        KitHush(kLaneFlyLoop, slot);
        KitSay(kLaneFly, slot, kFlyStopSnd, kFlyFxGain, false, kFlyRangeCm);
        f = FlySnd{};
    }
}
// The transform on a body: the burst and the power-up now, the voice kVoTransformDelayMs on (TickKitSounds).
int64_t g_voTransformAt[coop::players::kMaxPeers + 1] = {};   // index kMaxPeers: the local player
void TransformSounds(int slot) {
    KitSay(kLaneSsj, slot, kSsjTransformSnd, 1.f, false, kSsjRangeCm);
    KitSay(kLaneSsj2, slot, kSsjPowerUpSnd, kPowerUpGain, false, kSsjRangeCm);
    g_voTransformAt[slot < 0 ? coop::players::kMaxPeers : slot] = NowMs() + kVoTransformDelayMs;
}
// The aura's hum on a body while it shows (quiet, "Mod effects"), its "off" when it ends on that same body.
struct AuraSnd { bool on = false; void* body = nullptr; };
AuraSnd g_auraSnd[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
void AuraSounds(int slot, void* body, bool on) {
    AuraSnd& a = g_auraSnd[slot < 0 ? coop::players::kMaxPeers : slot];
    if (on && body) {
        if (!a.on || a.body != body || !HV::KitPlaying(kLaneAura, slot < 0 ? 0 : slot, slot < 0))
            KitSay(kLaneAura, slot, kAuraLoopSnd, kAuraGain, false, kAuraRangeCm, true);
        a.on = true;
        a.body = body;
    } else if (a.on) {
        KitHush(kLaneAura, slot);
        if (body && a.body == body) KitSay(kLaneSsj, slot, kAuraOffSnd, kAuraOffGain, false, kAuraRangeCm);
        a = AuraSnd{};
    }
}
bool FlyingClip(uint8_t c) {
    return (c >= kHover && c <= kDescend) || c == kKChargeStartAir || c == kKChargeAir || c == kKFireStartAir ||
           c == kKFireAir || c == kKEndAir;
}

// ---- the charge's strength on the fire (Kam 12-12: "Full charge will shake the world nearby and shockwave
// depending on how long its charged up for") ----
// Every peer: the game's own camera shake (ki_fx::KiQuake, tentacBallStepShake) at the body, its reach by the level
// (a full charge to ~40 m, twice over), and an expanding shockwave ring (STM_useful_shock_01_00, MI_GokuKit_KameShock,
// the Kamehameha's own ring in Kakarot) at the body. The host alone pushes: an engine RadialForceActor fired once at the
// body (no pawns), so the host's loose props and ragdolls fly and its prop sync carries them.
Asset g_shockMesh, g_shockMi;
struct Ring { FxActor fx; int64_t at = 0; float radius = 0.f; ue_wrap::FVector c{}; int64_t ms = 0; };
Ring g_rings[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
Ring g_impactRings[coop::players::kMaxPeers + 1];   // the impact's own, bigger and slower (Kam 12-12 crazier blast)
void* g_rfClass = nullptr;
void* g_fireImpulseFn = nullptr;
void* g_removeTypeFn = nullptr;
int32_t g_rfCompOff = -2, g_rfRadiusOff = -1, g_rfStrengthOff = -1, g_rfFalloffOff = -1;

float LevelFrac(uint8_t level) { return static_cast<float>((std::min)(level, kLevelMax)) / kLevelMax; }

bool IsHost() {
    N::Session* s = g_session.load(std::memory_order_acquire);
    return s && s->connected() && s->role() == N::Role::Host;
}

void HostPush(const ue_wrap::FVector& at, float radius, float strength, uint8_t level) {
    if (!IsHost()) return;
    if (g_rfCompOff == -2) {
        g_rfClass = R::FindClass(L"RadialForceActor");
        void* comp = R::FindClass(L"RadialForceComponent");
        g_rfCompOff = g_rfClass ? R::FindPropertyOffset(g_rfClass, L"ForceComponent") : -1;
        if (comp) {
            g_rfRadiusOff = R::FindPropertyOffset(comp, L"Radius");
            g_rfStrengthOff = R::FindPropertyOffset(comp, L"ImpulseStrength");
            g_rfFalloffOff = R::FindPropertyOffset(comp, L"Falloff");
            g_fireImpulseFn = R::FindFunction(comp, L"FireImpulse");
            g_removeTypeFn = R::FindFunction(comp, L"RemoveObjectTypeToAffect");
        }
        UE_LOGI("goku_kit: the push's RadialForceActor %p comp=%d radius=%d strength=%d falloff=%d fire=%p", g_rfClass,
                g_rfCompOff, g_rfRadiusOff, g_rfStrengthOff, g_rfFalloffOff, g_fireImpulseFn);
    }
    if (!g_rfClass || g_rfCompOff < 0 || g_rfRadiusOff < 0 || g_rfStrengthOff < 0 || !g_fireImpulseFn) return;
    void* a = E::SpawnActor(g_rfClass, at);
    if (!a) return;
    void* comp = *reinterpret_cast<void**>(static_cast<uint8_t*>(a) + g_rfCompOff);
    if (comp && R::IsLive(comp)) {
        *FloatAt(comp, g_rfRadiusOff) = radius;
        *FloatAt(comp, g_rfStrengthOff) = strength;
        if (g_rfFalloffOff >= 0) static_cast<uint8_t*>(comp)[g_rfFalloffOff] = 1;   // RIF_Linear
        if (g_removeTypeFn) {   // the players keep their feet: their pawns are not pushed (EObjectTypeQuery 2 = Pawn)
            ue_wrap::ParamFrame f2(g_removeTypeFn);
            if (f2.valid()) {
                f2.Set<uint8_t>(L"ObjectType", 2);
                ue_wrap::Call(comp, f2);
            }
        }
        ue_wrap::ParamFrame fi(g_fireImpulseFn);
        if (fi.valid()) ue_wrap::Call(comp, fi);
        UE_LOGI("goku_kit: the Kamehameha's push (level %u) at (%.0f, %.0f, %.0f): %.0f cm, impulse %.0f", level, at.X,
                at.Y, at.Z, radius, strength);
    }
    E::DestroyActor(a);
}

// The full Kamehameha's map-wide shake's outer radius. UE's PlayWorldCameraShake scales by (1 - p)^Falloff, p the
// distance's place between inner and outer (ki_fx: inner 500 cm, Falloff 3): the outer is set so a player at
// kMapFarCm still shakes at kKameWorldShakeFar, full near Goku and easing off gently on the way out.
constexpr float kKameWorldShakeFar = 0.4f;
constexpr float kKiShakeInnerCm = 500.f, kKiShakeFalloff = 3.f;   // ki_fx's kShakeInner / kShakeFalloff
float KameWorldShakeCm() {
    const float p = 1.f - std::pow(kKameWorldShakeFar, 1.f / kKiShakeFalloff);   // ~0.263
    return kKiShakeInnerCm + (kMapFarCm - kKiShakeInnerCm) / p;                    // ~11.4 km
}

// ---- the impact (Kam 12-12: "More explosive force for Kame, should REALLY shake the earth and explode") ----
// HOST: the game's own explosion_C where the beam hits (its first blocking hit, pulled back off the surface; nothing hit,
// no blast), once every kBlastEveryMs while the beam is on (KameImpactTick), its damage split over the ticks,
// through the explosion lane like perfect_cell's blast: the host's capture sends it to every peer, so all see
// its FX and hear its boom (with the game's distance delay and echo). Its scale (the FX size, and the radius and force
// the Blueprint multiplies by it), force and damage grow with the charge; Goku's own body is its ignored actor. A
// second, bigger RadialForceActor impulse (no pawns) at the point throws the loose props and ragdolls.
constexpr float kImpactScaleMin = 1.f, kImpactScaleFull = 3.f;          // the actor's scale
constexpr float kImpactRadiusMin = 600.f, kImpactRadiusFull = 900.f;    // explosion_C.radius (x the scale: 6 .. 27 m)
constexpr float kImpactForceMin = 8000.f, kImpactForceFull = 30000.f;   // explosion_C.force (x the scale)
constexpr float kImpactDamageMin = 40.f, kImpactDamageFull = 250.f;     // explosion_C.damage (a grenade's is 50)
constexpr float kImpactPushRadiusMin = 800.f, kImpactPushRadiusFull = 3000.f;
constexpr float kImpactPushMin = 6000.f, kImpactPushFull = 60000.f;     // the extra impulse (kg cm/s)
constexpr float kImpactLiftCm = 60.f;   // the blast's centre this far back along the beam from the surface it hit

void HostImpact(const ue_wrap::FVector& at, uint8_t level, void* body, int ticks, int tick) {
    if (!IsHost()) return;
    namespace X = ue_wrap::explosion;
    const float f = LevelFrac(level);
    if (X::ResolveNow(X::Cls::Explosion)) {
        const float s = kImpactScaleMin + (kImpactScaleFull - kImpactScaleMin) * f;
        const float loc[3] = {at.X, at.Y, at.Z};
        const float rot[3] = {0.f, 0.f, 0.f}, scale[3] = {s, s, s};
        // the shot's damage over its ticks (KameTicks): the whole beam's total stays the single blast's
        const X::Params p{(kImpactDamageMin + (kImpactDamageFull - kImpactDamageMin) * f) / static_cast<float>((std::max)(1, ticks)),
                          kImpactRadiusMin + (kImpactRadiusFull - kImpactRadiusMin) * f,
                          kImpactForceMin + (kImpactForceFull - kImpactForceMin) * f, 0.f, 0.f, false, false};
        void* blast = nullptr;
        {
            coop::explosion_sync::LaneSpawnScope scope;
            blast = X::SpawnDeferred(X::Cls::Explosion, loc, rot, scale, p, body && R::IsLive(body) ? body : nullptr);
        }
        UE_LOGI("goku_kit: the Kamehameha's impact blast %d/%d (level %u) %p at (%.0f, %.0f, %.0f): scale %.2f, "
                "radius %.0f, force %.0f, damage %.1f", tick, ticks, level, blast, at.X, at.Y, at.Z, s, p.radius, p.force,
                p.damage);
    } else {
        static bool s_said = false;
        if (!s_said) { s_said = true; UE_LOGW("goku_kit: explosion_C does not resolve -- no Kamehameha impact blast"); }
    }
    HostPush(at, kImpactPushRadiusMin + (kImpactPushRadiusFull - kImpactPushRadiusMin) * f,
             kImpactPushMin + (kImpactPushFull - kImpactPushMin) * f, level);
}

// The full one's boom heard over the whole map, on every peer: the game's own explosionEcho_Cue in 2D, quieter and
// deeper with this camera's distance from the impact (on top of explosion_C's own, which fades out with distance).
Asset g_boomEcho;
constexpr float kBoomFarGain = 0.45f, kBoomPitch = 0.8f;
void WorldBoom(void* ctx, const ue_wrap::FVector& at) {
    void* snd = LoadAsset(g_boomEcho, L"/Game/audio/effects/explosionEcho_Cue.explosionEcho_Cue");
    if (!snd || !ctx || !R::IsLive(ctx)) return;
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const float t = (std::min)(1.f, Len(ue_wrap::FVector{cam.X - at.X, cam.Y - at.Y, cam.Z - at.Z}) / kMapFarCm);
    E::PlaySound2D(ctx, snd, 1.f - (1.f - kBoomFarGain) * t, kBoomPitch, 0.f, false);
}

// The quake: the game's shake_explosion_C started on this peer's own camera (PlayerCameraManager.StartCameraShake,
// older engines PlayCameraShake), its Scale by the camera's distance to the nearer of Goku and the impact, again every
// kQuakeEveryMs over the quake's length and fading over it, so the shakes overlap into one long, violent one (a full
// charge ~2.6 s). A full one never drops under kQuakeWorldScale anywhere on the map. Without the camera's call, the
// world shake (ki_fx::KiQuake) at the impact stands in for each pulse.
struct Quake { int64_t at = 0, nextAt = 0, len = 0; ue_wrap::FVector a{}, b{}; float f = 0.f; bool full = false; };
Quake g_quakes[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
constexpr int64_t kQuakeEveryMs = 350;
constexpr int64_t kQuakeMinMs = 900, kQuakeFullMs = 2600;
constexpr float kQuakeNearCm = 1500.f;                          // full strength inside this of Goku or the impact
constexpr float kQuakeNearMin = 0.8f, kQuakeNearFull = 2.5f;    // the Scale there: short .. full
constexpr float kQuakeWorldScale = 0.9f;                        // a full one's floor at Goku's side of the map
constexpr float kQuakeWorldFar = 0.55f;                         // ... and at kMapFarCm
constexpr float kQuakeTail = 0.35f;                             // the last pulse's share of the first
Asset g_shakeCls;
void* g_camShakeFn = nullptr;
bool g_camShakeTried = false;

bool CamShake(float scale) {
    void* pcm = ue_wrap::world_singleton::Find(P::name::PlayerCameraManagerClass);
    if (!pcm || !R::IsLive(pcm)) return false;
    if (!g_camShakeTried) {
        g_camShakeTried = true;
        if (void* cls = R::ClassOf(pcm)) {
            g_camShakeFn = R::FindFunction(cls, L"StartCameraShake");
            if (!g_camShakeFn) g_camShakeFn = R::FindFunction(cls, L"PlayCameraShake");
        }
        UE_LOGI("goku_kit: the quake's camera shake call %p", g_camShakeFn);
    }
    if (!g_camShakeFn) return false;
    void* sc = LoadAsset(g_shakeCls, L"/Game/audio/misc/shake_explosion.shake_explosion_C");
    if (!sc) return false;
    ue_wrap::ParamFrame fr(g_camShakeFn);
    if (!fr.valid() || !fr.Set<void*>(L"ShakeClass", sc) || !fr.Set<float>(L"Scale", scale)) return false;
    ue_wrap::Call(pcm, fr);
    return true;
}

float QuakeScale(const Quake& q, const ue_wrap::FVector& cam, float t01) {
    const float da = Len(ue_wrap::FVector{cam.X - q.a.X, cam.Y - q.a.Y, cam.Z - q.a.Z});
    const float db = Len(ue_wrap::FVector{cam.X - q.b.X, cam.Y - q.b.Y, cam.Z - q.b.Z});
    const float d = (std::min)(da, db);
    const float nearS = kQuakeNearMin + (kQuakeNearFull - kQuakeNearMin) * q.f;
    const float reach = kShakeMinCm + (kShakeFullCm - kShakeMinCm) * q.f;   // past the near zone it eases out over this
    float s = nearS;
    if (d > kQuakeNearCm) s = nearS * (std::max)(0.f, 1.f - (d - kQuakeNearCm) / reach);
    if (q.full) {
        const float mapT = (std::min)(1.f, d / kMapFarCm);   // ("far" is a windows.h macro)
        s = (std::max)(s, kQuakeWorldScale + (kQuakeWorldFar - kQuakeWorldScale) * mapT);
    }
    return s * (1.f - (1.f - kQuakeTail) * t01);
}

void TickQuakes() {
    const int64_t now = NowMs();
    for (Quake& q : g_quakes) {
        if (q.at == 0) continue;
        if (now - q.at >= q.len) { q = Quake{}; continue; }
        if (now < q.nextAt) continue;
        q.nextAt = now + kQuakeEveryMs;
        const float t = static_cast<float>(now - q.at) / static_cast<float>(q.len);
        const float s = QuakeScale(q, E::GetCameraLocation(), t);
        if (s < 0.05f) continue;
        if (CamShake(s)) continue;
        void* ctx = coop::players::Registry::Get().Local();
        if (ctx && R::IsLive(ctx))
            coop::ki_fx::KiQuake(ctx, q.b.X, q.b.Y, q.b.Z,
                                 q.full ? KameWorldShakeCm() : kQuakeNearCm + kShakeMinCm + (kShakeFullCm - kShakeMinCm) * q.f, 0.f);
    }
}

// Where the beam from `eye` along `dir` blows up: its hit, pulled back off the surface. `hit`: it hit one (else the
// point is the trace's far end, and nothing blows up there).
ue_wrap::FVector ImpactOf(const ue_wrap::FVector& eye, const ue_wrap::FVector& dir, void* body, bool* hit) {
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector end = BeamEnd(eye, dir, body, &h);
    if (hit) *hit = h.blocked;
    return h.blocked ? Add(end, Mul(dir, -kImpactLiftCm)) : end;
}

// ---- the blast on the ears and eyes (Kam 12-12: "explosives on this game can leave shockwaves and be crazier
// looking, with ear ringing.. do that for the Kame") ----
// The game's own explosion_C.processDeaf, at the Kamehameha's reach: by this peer's camera distance to the impact
// inside kDeafMinCm..kDeafFullCm (the charge's; ~60 m for a full one, Goku's own camera too), the local mainPlayer_C's
// tinnitus(type 0 close / 1 mid / 2 far) (its own enableTinnitus and forceDisableExplosionTinnitus checks) and
// smix_expDeaf_close / _mid / _far pushed (only with the settings' enableDeaf on and the mode not forcing it off, as
// processDeaf; the game never pops them either, their own Duration ends them), and the game's ui_flashbang (a
// blue-white flash fading out). explosion_C's own processDeaf may ring the nearest again: the tinnitus restarts, the
// mix is the same one.
constexpr float kDeafMinCm = 1000.f, kDeafFullCm = 6000.f;
constexpr float kDeafCloseK = 0.35f, kDeafMidK = 0.7f;   // the close / mid tiers' share of the reach
constexpr float kFlashColorA[4] = {0.85f, 0.95f, 1.f, 1.f}, kFlashColorB[4] = {0.25f, 0.6f, 1.f, 1.f};
constexpr float kFlashMinS = 0.8f, kFlashFullS = 2.5f;     // its fade (ui_flashbang.time) near the impact
constexpr float kFlashFar = 0.35f;                        // its opacity at the reach's edge (1 at the impact)
constexpr float kImpactRingMinCm = 400.f, kImpactRingFullCm = 3500.f;
constexpr int64_t kImpactRingMs = 900;
Asset g_smix[3], g_flashCls;
const wchar_t* const kSmixPaths[3] = {L"/Game/audio/misc/smix_expDeaf_close.smix_expDeaf_close",
                                      L"/Game/audio/misc/smix_expDeaf_mid.smix_expDeaf_mid",
                                      L"/Game/audio/misc/smix_expDeaf_far.smix_expDeaf_far"};

void* ObjField(void* o, const wchar_t* name) {
    if (!o || !R::IsLive(o)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(o), name);
    void* v = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(o) + off) : nullptr;
    return v && R::IsLive(v) ? v : nullptr;
}
int BoolField(void* o, const wchar_t* name) {   // -1: not there
    if (!o) return -1;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(o), name);
    return off >= 0 ? (static_cast<uint8_t*>(o)[off] != 0 ? 1 : 0) : -1;
}
void SetFloatField(void* o, const wchar_t* name, float v) {
    const int32_t off = R::FindPropertyOffset(R::ClassOf(o), name);
    if (off >= 0) *reinterpret_cast<float*>(static_cast<uint8_t*>(o) + off) = v;
}
void SetColorField(void* o, const wchar_t* name, const float* rgba) {
    const int32_t off = R::FindPropertyOffset(R::ClassOf(o), name);
    if (off >= 0) std::memcpy(static_cast<uint8_t*>(o) + off, rgba, 16);
}

void Flash(void* ctx, float opacity, float seconds) {
    void* cls = LoadAsset(g_flashCls, L"/Game/umg/interfaces/ui_flashbang.ui_flashbang_C");
    static void* s_wbl = nullptr;
    static void* s_create = nullptr;
    if (!s_create) {
        s_wbl = R::FindClassDefaultObject(L"WidgetBlueprintLibrary");
        s_create = s_wbl ? R::FindFunction(R::ClassOf(s_wbl), L"Create") : nullptr;
    }
    if (!cls || !s_create) return;
    ue_wrap::ParamFrame f(s_create);
    void* noPlayer = nullptr;
    if (!f.valid() || !f.Set(L"WorldContextObject", ctx) || !f.Set(L"WidgetType", cls) ||
        !f.Set(L"OwningPlayer", noPlayer) || !ue_wrap::Call(s_wbl, f))
        return;
    void* w = f.Get<void*>(L"ReturnValue");
    if (!w || !R::IsLive(w)) return;
    // as the game's own flashes set it (its Construct only zeroes the render opacity; Tick runs alpha down by
    // delta / time and removes it under 0)
    SetColorField(w, L"color_a", kFlashColorA);
    SetColorField(w, L"color_b", kFlashColorB);
    SetFloatField(w, L"time", seconds);
    SetFloatField(w, L"opacity", opacity);
    SetFloatField(w, L"alpha", 1.f);
    E::AddWidgetToViewport(w, 50);
}

bool EarRing(const ue_wrap::FVector& impact, uint8_t level) {   // true: this camera was in its reach (it rang)
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me)) return false;
    const float f = LevelFrac(level);
    const float reach = kDeafMinCm + (kDeafFullCm - kDeafMinCm) * f * f;   // a short one rings only those close by
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const float d = Len(ue_wrap::FVector{cam.X - impact.X, cam.Y - impact.Y, cam.Z - impact.Z});
    if (d > reach) return false;
    const uint8_t type = d <= reach * kDeafCloseK ? 0 : d <= reach * kDeafMidK ? 1 : 2;
    bool rang = false;
    if (void* fn = R::FindFunction(R::ClassOf(me), L"tinnitus")) {
        ue_wrap::ParamFrame fr(fn);
        if (fr.valid() && fr.Set<uint8_t>(L"type", type)) rang = ue_wrap::Call(me, fr);
    }
    void* gm = ObjField(me, L"gamemode");
    const bool deaf = BoolField(ObjField(gm, L"activeSettingsFile"), L"enableDeaf") != 0 &&
                      BoolField(gm, L"forceDisableExplosionTinnitus") != 1;
    bool muffled = false;
    if (deaf) {
        if (!g_gsCdo) g_gsCdo = R::FindClassDefaultObject(P::name::GameplayStaticsClass);
        static void* s_push = nullptr;
        if (!s_push && g_gsCdo) s_push = R::FindFunction(R::ClassOf(g_gsCdo), L"PushSoundMixModifier");
        void* mix = LoadAsset(g_smix[type], kSmixPaths[type]);
        if (s_push && mix) {
            ue_wrap::ParamFrame fp(s_push);
            if (fp.valid() && fp.Set<void*>(L"WorldContextObject", me) && fp.Set<void*>(L"InSoundMixModifier", mix))
                muffled = ue_wrap::Call(g_gsCdo, fp);
        }
    }
    const float near01 = 1.f - d / reach;
    Flash(me, kFlashFar + (1.f - kFlashFar) * near01, (kFlashMinS + (kFlashFullS - kFlashMinS) * f) * (0.4f + 0.6f * near01));
    UE_LOGI("goku_kit: the Kamehameha's blast (level %u) %.0f cm from this camera (reach %.0f): tinnitus %u%s, "
            "muffle %s, flash", level, d, reach, type, rang ? "" : " (not called)",
            muffled ? "on" : deaf ? "failed" : "off in settings");
    return true;
}

// ---- the beam's blasts (Kam 12-12: "Kame explodes prematurely in long ranges, should wait til it hits something and as
// the laser beam is active, explodes every 0.5s") ----
// One shot per body: armed by the fire (KameBlast), then while its beam is on, every kBlastEveryMs, the beam is traced
// again (KameImpactTick): a hit blows up there (the impact's shake and dust, its shockwave ring, the host's explosion_C
// and push), a miss does nothing. Once a shot: the map-wide shake and boom (a full one) on its first hit, and the ear
// ringing on the first blast in this camera's reach. At most KameTicks(level) blasts: the beam's own length.
constexpr int64_t kBlastEveryMs = 500;
struct Shot {
    bool on = false;
    uint8_t level = 0;
    int64_t nextAt = 0;
    int done = 0, max = 0;          // the blasts tried so far, and the shot's most (KameTicks)
    bool hitOnce = false, rang = false;
};
Shot g_shots[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
int KameTicks(uint8_t level) {   // the beam's time on (kBeamAtMs into kame_fire_start, then kame_fire's hold) / 0.5 s
    const int64_t beamMs = (std::max)(int64_t{1}, ClipMs(kKFireStart) - kBeamAtMs + KameHoldMs(level));
    return (std::max)(1, static_cast<int>(beamMs / kBlastEveryMs));   // ticks at 0, 0.5 s, ... that fit inside the beam
}
Shot& ShotOf(int slot) { return g_shots[slot < 0 ? coop::players::kMaxPeers : slot]; }

// `slot` < 0: the local player. `air`: the body flies (no dust; the ring around him, not at his feet). The fire's own
// part, at Goku: his shake, his ring, the host's push at him, the quake at him; the shot armed for KameImpactTick.
void KameBlast(int slot, void* body, uint8_t level, bool air) {
    ue_wrap::FVector at{};
    if (!body || !E::TryGetActorLocation(body, at)) return;
    const float f = LevelFrac(level);
    const float reach = kShakeMinCm + (kShakeFullCm - kShakeMinCm) * f;
    float half = E::GetActorCharacterHalfHeight(body);
    if (!(half > 10.f)) half = 90.f;
    const ue_wrap::FVector feet{at.X, at.Y, at.Z - half};
    const bool ground = !air;
    coop::ki_fx::KiQuake(body, feet.X, feet.Y, feet.Z, reach, ground ? 0.5f + f : 0.f);
    Quake& q = g_quakes[slot < 0 ? coop::players::kMaxPeers : slot];
    q = Quake{};
    q.at = q.nextAt = NowMs();
    q.len = kQuakeMinMs + static_cast<int64_t>(static_cast<float>(kQuakeFullMs - kQuakeMinMs) * f);
    q.a = q.b = feet;   // the first hit moves b to the impact (and a full one's world reach on)
    q.f = f;
    Ring& r = g_rings[slot < 0 ? coop::players::kMaxPeers : slot];
    FxKill(r.fx);
    r.at = NowMs();
    r.radius = kRingMinCm + (kRingFullCm - kRingMinCm) * f;
    r.c = ground ? ue_wrap::FVector{feet.X, feet.Y, feet.Z + 20.f} : at;
    HostPush(at, r.radius, kPushMin + (kPushFull - kPushMin) * f, level);
    Shot& s = ShotOf(slot);
    s = Shot{};
    s.on = true;
    s.level = level;
    s.nextAt = NowMs();
    s.max = KameTicks(level);
}

// The shot's next blast, when it is due: the beam from `eye` along `dir` traced again; a hit blows up there.
void KameImpactTick(int slot, void* body, const ue_wrap::FVector& eye, const ue_wrap::FVector& dir) {
    Shot& s = ShotOf(slot);
    const int64_t now = NowMs();
    if (!s.on || s.done >= s.max || now < s.nextAt || !body || !R::IsLive(body)) return;
    s.nextAt += kBlastEveryMs;   // anchored at the arm time: no per-frame slip piling up past the beam's end
    const int tick = ++s.done;
    bool hit = false;
    const ue_wrap::FVector impact = ImpactOf(eye, dir, body, &hit);
    if (!hit) return;   // nothing on the beam's line within kBeamCm: no blast
    const uint8_t level = s.level;
    const float f = LevelFrac(level);
    const bool full = level >= kLevelMax;
    const float reach = kShakeMinCm + (kShakeFullCm - kShakeMinCm) * f;
    // the impact's own shake source and its dust
    coop::ki_fx::KiQuake(body, impact.X, impact.Y, impact.Z, reach, 0.5f + 1.5f * f);
    // the impact's own shockwave, bigger and slower (a short one a puff, a full one ~35 m out), again each blast
    Ring& ir = g_impactRings[slot < 0 ? coop::players::kMaxPeers : slot];
    FxKill(ir.fx);
    ir.at = now;
    ir.ms = kImpactRingMs;
    ir.radius = kImpactRingMinCm + (kImpactRingFullCm - kImpactRingMinCm) * f;
    ir.c = impact;
    if (!s.hitOnce) {   // once a shot: the quake reaches the impact; a full one shakes and booms over the whole map
        s.hitOnce = true;
        Quake& q = g_quakes[slot < 0 ? coop::players::kMaxPeers : slot];
        if (q.at == 0) {
            q.at = q.nextAt = now;
            q.len = kQuakeMinMs + static_cast<int64_t>(static_cast<float>(kQuakeFullMs - kQuakeMinMs) * f);
            q.a = impact;
            q.f = f;
        }
        q.b = impact;
        q.full = full;
        if (full) {
            ue_wrap::FVector at{};
            if (!E::TryGetActorLocation(body, at)) at = impact;
            coop::ki_fx::KiQuake(body, at.X, at.Y, at.Z, KameWorldShakeCm(), 0.f);
            WorldBoom(body, impact);
        }
    }
    if (!s.rang) s.rang = EarRing(impact, level);   // once a shot on this peer
    // Kam 12-12: "Every 0.5s for the big charge and one explode for the shitty one". A short "HA" blows up once, at
    // its first hit, with its whole damage; the long chant keeps blasting every kBlastEveryMs while the beam is on.
    const bool once = level <= kLevelShortMax;
    if (once) s.done = s.max;
    HostImpact(impact, level, body, once ? 1 : s.max, tick);   // the host's blast and push (its lane sends it to every peer)
}
// The rings grow from a tenth to their radius over kRingMs, flat (the mesh's X, its axis, turned up), then go.
void TickRingSet(Ring* rings, int n) {
    const int64_t now = NowMs();
    for (int i = 0; i < n; ++i) {
        Ring& r = rings[i];
        if (r.at == 0) continue;
        const int64_t t = now - r.at;
        const int64_t len = r.ms > 0 ? r.ms : kRingMs;
        if (t >= len) { FxKill(r.fx); r = Ring{}; continue; }
        if (!FxLive(r.fx)) {
            void* mesh = LoadAsset(g_shockMesh, KitPath(L"fx/", L"STM_useful_shock_01_00"));
            void* cls = R::FindClass(L"StaticMeshActor");
            if (!mesh || !cls) { r = Ring{}; continue; }
            void* a = E::SpawnActor(cls, r.c);
            void* comp = a ? E::GetStaticMeshComponent(a) : nullptr;
            if (!a || !comp) { if (a) E::DestroyActor(a); r = Ring{}; continue; }
            E::SetComponentMobility(comp, 2);
            E::SetStaticMesh(comp, mesh);
            if (void* mi = LoadAsset(g_shockMi, KitPath(L"fx/", L"MI_GokuKit_KameShock"))) E::SetComponentMaterial(comp, 0, mi);
            E::SetComponentCastShadow(comp, false);
            E::SetActorEnableCollision(a, false);
            r.fx.a = a;
            r.fx.idx = R::InternalIndexOf(a);
        }
        const float k = 0.1f + 0.9f * static_cast<float>(t) / static_cast<float>(len);
        const float s = r.radius * k / 13.f;   // the ring's own radius is ~13 cm (its Y/Z extent)
        FxPlace(r.fx, r.c, ue_wrap::FRotator{90.f, 0.f, 0.f}, ue_wrap::FVector{0.6f, s, s});
    }
}
void TickRings() {
    TickRingSet(g_rings, coop::players::kMaxPeers + 1);
    TickRingSet(g_impactRings, coop::players::kMaxPeers + 1);
}

void* PuppetOf(uint8_t slot);

// A Super Saiyan line on a body (`slot` < 0: the local player's own): the clip as an aside, the subtitle within 30 m.
// The clip's length in ms, or -1 when this peer's chatter.tsv has no such row with a clip.
int SsPlay(int scene, int order, int slot) {
    if (scene < 0 || scene >= kSsScenes) return -1;
    coop::hero_chatter::EventLine row;
    if (!coop::hero_chatter::FindEventLine(kSsIds[scene], order, row) || !row.hasClip) {
        UE_LOGI("goku_kit: %s line %d is not in this chatter.tsv (or has no clip) -- skipped here", kSsIds[scene], order);
        return -1;
    }
    const bool local = slot < 0;
    const int ms = HV::ChatLoad(row.file, row.path);
    const bool played = ms >= 0 && HV::ChatPlayAside(row.file, local ? 0 : slot, local, 1.f);
    bool nearMe = local;
    if (!nearMe) {
        ue_wrap::FVector a{}, b{};
        void* body = PuppetOf(static_cast<uint8_t>(slot));
        nearMe = g_l.me && R::IsLive(g_l.me) && body && E::TryGetActorLocation(g_l.me, a) && E::TryGetActorLocation(body, b) &&
                 Len(ue_wrap::FVector{a.X - b.X, a.Y - b.Y, a.Z - b.Z}) <= 3000.f;
    }
    if (nearMe && !row.text.empty()) coop::chat_feed::Push("Goku: " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("goku_kit: %s line %d (slot %d)%s", kSsIds[scene], order, slot,
            played ? "" : " -- not heard here (hero voices off, or the clip/output not ready)");
    return ms >= 0 ? ms : row.durMs;
}

// The local Goku's body is quiet: no line of his own (chatter, an event's, the fight's), no kit shout, no story event,
// no Jack call ringing or running (Kam 12-12: the moment's lines give up as usual, the idle one waits).
bool SsFree() {
    return NowMs() >= g_ss.busyUntil && !HV::StoryActive() && !coop::jack_calls::CallBusy() && !HV::LinePlaying(0, true) &&
           !HV::KitPlaying(kLaneVoice, 0, true);
}

// One random GOKU line of the scene, said by the local Goku and sent to the others. False: no line with a clip.
bool SsSay(int scene, const char* why) {
    int orders[kSsMaxOrder], n = 0;
    for (int o = 1; o <= kSsMaxOrder; ++o) {
        coop::hero_chatter::EventLine l;
        if (coop::hero_chatter::FindEventLine(kSsIds[scene], o, l) && l.hasClip && l.role == "GOKU") orders[n++] = o;
    }
    if (n == 0) {
        UE_LOGI("goku_kit: %s (%s) -- no GOKU line with a clip in chatter.tsv", kSsIds[scene], why);
        return false;
    }
    const int o = orders[g_ssRng() % static_cast<unsigned>(n)];
    const int ms = SsPlay(scene, o, -1);
    if (ms < 0) return false;
    SendCue(N::kGokuKitCueFx, static_cast<uint8_t>(kFxSsLine | (scene << 3) | o));
    g_ss.busyUntil = NowMs() + ms + 400;
    g_ss.quietSince = 0;
    UE_LOGI("goku_kit: Super Saiyan line %s %d (%s)", kSsIds[scene], o, why);
    return true;
}

void KameCancel(const char* why) {
    if (g_l.kame == Kame::Idle) return;
    g_l.kame = Kame::Idle;
    LookBallOff(g_l.look);
    LookBeamOff(g_l.look);
    KameHushSounds(-1);
    g_kx = KameRelease{};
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
        coop::scare_fights::OnHeroHit(h.actor);   // Kam 12-13: never through a wall or out of the world
        coop::hit_intent::KiScope ki;   // a client's addDamage goes to the host as the Kamehameha's
        const bool ok = ue_wrap::int_objects::InvokeAddDamage(h.actor, me, kBeamDamage * KamePower(g_kx.level), h.point,
                                                                Mul(dir, kBeamImpulse * KamePower(g_kx.level)));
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
            g_kx = KameRelease{};
            KameChargeSounds(-1);   // the long chant from the press, and the ki gathering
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
        if (!q && !g_kx.saying) {
            const int64_t held = now - g_l.chargeAt;
            if (held < kMinChargeMs) { KameCancel("let go under 1 s"); break; }
            // The level by the hold: short releases stay at or under kLevelShortMax, only the chant's end is full.
            int lv = static_cast<int>(std::lround(static_cast<double>(kLevelMax) * (held - kMinChargeMs) /
                                                  static_cast<double>(kChantBuildMs - kMinChargeMs)));
            lv = (std::max)(0, (std::min)(lv, static_cast<int>(kLevelMax)));
            if (held < kShortMaxMs) lv = (std::min)(lv, static_cast<int>(kLevelShortMax));
            else if (held < kChantBuildMs) lv = (std::max)(static_cast<int>(kLevelShortMax) + 1, (std::min)(lv, kLevelMax - 1));
            else lv = kLevelMax;
            g_kx.level = static_cast<uint8_t>(lv);
            g_kx.heldMs = held;
            if (held < kShortMaxMs) {
                // The short one: the chant is cut, "Kamehame..." is said, and the fire follows it.
                g_kx.saying = true;
                g_kx.fireAt = now + kShortSayMs;
                KitSay(kLaneVoice, -1, kVoShortCharge, 1.f, true, kVoiceRangeCm);
                SendCue(N::kGokuKitCueFx, kFxShortSay);
            }
            UE_LOGI("goku_kit: Kamehameha released after %lld ms -- level %d (%s)", static_cast<long long>(held), lv,
                    lv >= kLevelMax ? "full: the chant's HAAAAA" : held < kShortMaxMs ? "short: Kamehame-HA" : "cut chant: HA");
        }
        if (!q || g_kx.saying) {
            if (g_kx.saying && now < g_kx.fireAt) break;   // "Kamehame..." is still being said
            g_kx.saying = false;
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
            SendCue(N::kGokuKitCueFx, static_cast<uint8_t>(kFxFireLevel | g_kx.level));   // the beam on, at its level
            KameFireSounds(-1, g_kx.level);
            KameHunger(g_kx.level, g_l.ssj);   // Kam 12-12: the Kamehameha chugs his hunger
            KameBlast(-1, me, g_kx.level, g_l.kameAir);   // the shot armed: its blasts below, while the beam is on
            KameHit();
            // SS_KAME_FULL 1.5 s on (after the shout, if it still sounds), half the time (Kam 12-12: "rarer ... 50/50")
            if (g_kx.heldMs >= kSsKameFullHeldMs && (g_ssRng() & 1u) != 0) {
                g_ss.kameDue = now + kSsKameAfterMs;
                g_ss.kameGiveUp = now + kSsKameAfterMs + 12000;
            }
        }
        if (in >= ClipMs(kKFireStart)) {
            g_l.kame = Kame::Fire;
            g_l.kameAt = now;
            LocalClip(g_l.kameAir ? kKFireAir : kKFire);
        }
        break;
    case Kame::Fire:
        if (in >= KameHoldMs(g_kx.level)) {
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
    if (g_l.look.ballOn) DrawLocalBall(g_l.look, me, ChargeFrac(g_l.chargeAt));
    if (g_l.look.beamOn) {
        const ue_wrap::FVector end = BeamEnd(E::GetCameraLocation(), dir, me, nullptr);
        g_beamWidthNow = KamePower(g_kx.level);
        DrawBeam(g_l.look, BeamStart(me, dir), end);
        KameImpactTick(-1, me, E::GetCameraLocation(), dir);   // a blast at its hit every kBlastEveryMs
    } else {
        ShotOf(-1).on = false;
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
        TransformSounds(-1);   // its voice a second on: TickKitSounds
        SendCue(N::kGokuKitCueFx, kFxTransform);
    }
    (void)now;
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
    if (!me || !R::IsLive(me)) {
        g_qOwned.store(false, std::memory_order_release);
        if (g_hum[coop::players::kMaxPeers].at != 0) KameHushSounds(-1);   // no body: no charge to hum for
        return;
    }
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
    int64_t ballAt = 0;   // his charge's start (kFxBallOn), the ball's size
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
            if (r.body) { KameHushSounds(i); g_chantAt[i] = 0; }   // a puppet gone mid-charge: its hum with it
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
        if (r.look.ballOn) DrawBall(r.look, body, dir, ChargeFrac(r.ballAt));
        if (r.look.beamOn) {
            ue_wrap::FVector eye{};
            if (!rp || !rp->TryGetEyePosition(eye)) eye = BeamStart(body, dir);
            g_beamWidthNow = KamePower(g_rLevel[i]);
            DrawBeam(r.look, BeamStart(body, dir), BeamEnd(eye, dir, body, nullptr));
            KameImpactTick(i, body, eye, dir);   // his blasts at the beam's hit (the host's explosion_C: the damage)
            if (NowMs() >= r.beamUntil) LookBeamOff(r.look);   // a lost "off"
        }
        if (!r.look.beamOn) ShotOf(i).on = false;
    }
}

// The local Goku's Super Saiyan lines, each tick after TickLocal.
void TickSs() {
    const int64_t now = NowMs();
    if (g_ss.me != g_l.me) {
        g_ss = SsLocal{};
        g_ss.me = g_l.me;
    }
    if (!g_l.me || !g_l.goku) {
        if (g_ss.wasSsj) {
            void* me = g_ss.me;
            g_ss = SsLocal{};
            g_ss.me = me;
        }
        return;
    }
    const bool ssj = g_l.ssj;
    if (SsFree()) { if (g_ss.quietSince == 0) g_ss.quietSince = now; }
    else g_ss.quietSince = 0;
    const bool quiet = g_ss.quietSince != 0;
    const int64_t quietMs = quiet ? now - g_ss.quietSince : 0;
    // the others within 5 m, a few times a second
    bool friendCame = false;
    if (now >= g_ss.friendScanAt) {
        g_ss.friendScanAt = now + 250;
        ue_wrap::FVector a{};
        const bool haveMe = E::TryGetActorLocation(g_l.me, a);
        for (int i = 0; i < coop::players::kMaxPeers; ++i) {
            void* body = haveMe ? PuppetOf(static_cast<uint8_t>(i)) : nullptr;
            ue_wrap::FVector b{};
            const bool nearNow = body && body != g_l.me && E::TryGetActorLocation(body, b) &&
                                 Len(ue_wrap::FVector{a.X - b.X, a.Y - b.Y, a.Z - b.Z}) <= kSsFriendCm;
            if (nearNow && !g_ss.nearPeer[i] && g_ss.wasSsj && ssj) friendCame = true;   // came near while gold
            g_ss.nearPeer[i] = nearNow;
        }
    }
    if (ssj && !g_ss.wasSsj) {   // the change is done: the transform's line after its voice, the idle clock starts
        g_ss.transformDue = now;
        g_ss.transformGiveUp = now + 10000;
        g_ss.idleAt = now + kSsIdleMinMs + static_cast<int64_t>(g_ssRng() % static_cast<unsigned>(kSsIdleSpanMs + 1));
    }
    if (!ssj && g_ss.wasSsj) {   // the form is over: the gold-only lines go; SS_END when it ended naturally
        g_ss.transformDue = g_ss.kameDue = g_ss.fightDue = g_ss.winDue = g_ss.friendDue = g_ss.flyDue = 0;
        if (coop::goku_quirks::LastEndNatural()) {
            g_ss.endDue = now + 500;
            g_ss.endGiveUp = now + 8000;
        }
    }
    g_ss.wasSsj = ssj;
    if (friendCame && now >= g_ss.friendNext && g_ss.friendDue == 0) g_ss.friendDue = now + 5000;   // its give-up
    // SS_END: after Power Down
    if (g_ss.endDue != 0 && now >= g_ss.endDue) {
        if (now > g_ss.endGiveUp) g_ss.endDue = 0;
        else if (quietMs >= 300) {
            g_ss.endDue = 0;
            SsSay(kSsEnd, "Super Saiyan ended");
        }
    }
    if (!ssj) return;
    // SS_TRANSFORM: once the transform's own voice has been said
    if (g_ss.transformDue != 0 && now >= g_ss.transformDue) {
        if (now > g_ss.transformGiveUp) g_ss.transformDue = 0;
        else if (g_voTransformAt[coop::players::kMaxPeers] == 0 && quietMs >= 250) {
            g_ss.transformDue = 0;
            SsSay(kSsTransform, "became Super Saiyan");
        }
    }
    // SS_WIN: the host's word of his kill; after the fight's win line when one was queued
    if (g_ss.winDue != 0 && now >= g_ss.winDue) {
        if (g_ss.winAfter && !g_ss.winSeen) {
            if (HV::LinePlaying(0, true)) g_ss.winSeen = true;
            else if (now > g_ss.winDue + 6000) g_ss.winAfter = false;   // it never started here: go on
        }
        if (now > g_ss.winGiveUp) g_ss.winDue = 0;
        else if ((!g_ss.winAfter || g_ss.winSeen) && quietMs >= kSsWinQuietMs) {
            g_ss.winDue = 0;
            g_ss.fightDue = 0;
            SsSay(kSsWin, "a scare beaten");
        }
    }
    // SS_FIGHT: dropped when a GOKU_*_FIGHT line (or anything) is being said
    if (g_ss.fightDue != 0 && now >= g_ss.fightDue) {
        g_ss.fightDue = 0;
        if (g_ss.winDue == 0 && quiet && SsSay(kSsFight, "a hit on a scare")) g_ss.fightNext = now + kSsFightGapMs;
    }
    // SS_KAME_FULL
    if (g_ss.kameDue != 0 && now >= g_ss.kameDue) {
        if (now > g_ss.kameGiveUp) g_ss.kameDue = 0;
        else if (quiet) {
            g_ss.kameDue = 0;
            SsSay(kSsKameFull, "a full Kamehameha");
        }
    }
    // SS_FLY
    if (g_ss.flyDue != 0) {
        if (now > g_ss.flyDue + 2000) g_ss.flyDue = 0;
        else if (now >= g_ss.flyDue && quiet) {
            g_ss.flyDue = 0;
            if (SsSay(kSsFly, "flight start")) g_ss.flyNext = now + kSsFlyGapMs;
        }
    }
    // SS_FRIEND
    if (g_ss.friendDue != 0) {
        if (now > g_ss.friendDue) g_ss.friendDue = 0;
        else if (quiet) {
            g_ss.friendDue = 0;
            if (SsSay(kSsFriend, "a player came within 5 m")) g_ss.friendNext = now + kSsFriendGapMs;
        }
    }
    // SS_IDLE: grounded, not fighting, nothing said
    if (g_ss.idleAt != 0 && now >= g_ss.idleAt && !g_l.flying && g_l.kame == Kame::Idle &&
        ModeOf(g_l.me) == kModeWalking && now - g_ss.lastHitMs >= kSsNotFightingMs && quietMs >= 2000) {
        SsSay(kSsIdle, "idle");
        g_ss.idleAt = now + kSsIdleMinMs + static_cast<int64_t>(g_ssRng() % static_cast<unsigned>(kSsIdleSpanMs + 1));
    }
}

// The kit's sounds and rings each tick: the clips warmed one a tick while a Goku is around, the local and the others'
// flight wind (the others' from the take their body plays), the shockwave rings.
void TickKitSounds() {
    bool anyGoku = g_l.goku;
    const int64_t now = NowMs();
    FlySounds(-1, g_l.goku && g_l.flying, g_l.flying && g_l.flyClip == kDash);
    AuraSounds(-1, g_l.me, g_l.look.auraOn);
    for (int i = 0; i < coop::players::kMaxPeers; ++i) {
        const Remote& r = g_r[i];
        const bool on = r.body != nullptr;
        anyGoku |= on && r.look.auraOn;
        FlySounds(i, on && r.look.clip != kClipNone && FlyingClip(r.look.clip), on && r.look.clip == kDash);
        AuraSounds(i, r.body, on && r.look.auraOn);
    }
    for (int i = 0; i <= coop::players::kMaxPeers; ++i) {   // the transform's voice, a second on
        if (g_voTransformAt[i] == 0 || now < g_voTransformAt[i]) continue;
        g_voTransformAt[i] = 0;
        KitSay(kLaneVoice, i == coop::players::kMaxPeers ? -1 : i, kVoTransform, 1.f, true, kVoiceRangeCm);
    }
    if (anyGoku) KitWarm();
    TickChantReach(now);
    TickHum(now);
    TickRings();
    TickQuakes();
}

// ---- no walk head-bob in flight (Kam 12-12) ----
// mainPlayer_C.ReceiveTick bobs the first-person camera from the movement speed alone (headbobAnim advances with
// |Velocity|, camera RelativeRotation = sin/cos(headbobAnim) * headbobStrength plus a tilt from vertical and side speed
// * headbobTiltStrength) and the arms with viewmodelBob; the movement mode is never read, so a flight bobs like a walk.
// While the local Goku flies the three are held at 0 (the game's own "bob off" values); the player's values come back
// the tick the flight ends, whatever ended it (land, a double-tap, SSJ gone, a seat or swim, a new body, session end).
// The settings event writes them again on a settings change: a non-zero value seen in flight is taken as the new one.
struct FlightBob {
    void* body = nullptr;   // the body held at 0, or none
    void* cls = nullptr;
    int32_t off[3] = {-1, -1, -1};
    float base[3] = {0.f, 0.f, 0.f};
    bool seen[3] = {false, false, false};
};
FlightBob g_bob;
constexpr const wchar_t* kBobProps[3] = {L"headbobStrength", L"headbobTiltStrength", L"viewmodelBob"};

void SyncFlightBob(void* me, bool want) {
    if (g_bob.body && (!want || g_bob.body != me)) {
        if (R::IsLive(g_bob.body) && R::ClassOf(g_bob.body) == g_bob.cls)
            for (int i = 0; i < 3; ++i)
                if (float* f = FloatAt(g_bob.body, g_bob.off[i]); f && g_bob.seen[i]) *f = g_bob.base[i];
        g_bob = FlightBob{};
        UE_LOGI("goku_kit: flight head-bob back to the player's own");
    }
    if (!want || !me || !R::IsLive(me)) return;
    if (!g_bob.body) {
        g_bob.body = me;
        g_bob.cls = R::ClassOf(me);
        for (int i = 0; i < 3; ++i) g_bob.off[i] = R::FindPropertyOffset(g_bob.cls, kBobProps[i]);
        UE_LOGI("goku_kit: flight head-bob held at 0 (headbob=%d tilt=%d viewmodel=%d)", g_bob.off[0], g_bob.off[1],
                g_bob.off[2]);
    }
    for (int i = 0; i < 3; ++i) {
        float* f = FloatAt(me, g_bob.off[i]);
        if (!f || *f == 0.f) continue;
        g_bob.base[i] = *f;
        g_bob.seen[i] = true;
        *f = 0.f;
    }
}

}  // namespace

void SetSession(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    TickLocal();
    TickSs();
    SyncFlightBob(g_l.me, g_l.flying);
    TickRemotes();
    TickKitSounds();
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
        if (r.body) { KameHushSounds(slot); g_chantAt[slot] = 0; }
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
        r.ballAt = NowMs();
        KameChargeSounds(slot);
        g_chantAt[slot] = NowMs();
        break;
    case kFxBallOff:   // a cancel, or the fire's first cue: the charge's chant and ki end (the fire's replace them)
        LookBallOff(r.look);
        KameHushSounds(slot);
        g_chantAt[slot] = 0;
        break;
    case kFxShortSay:
        g_chantAt[slot] = 0;
        KitSay(kLaneVoice, slot, kVoShortCharge, 1.f, true, kVoiceRangeCm);
        break;
    case kFxBeamOn:    // an older build's fire: the full beam with the short "HA!"
        r.look.beamOn = true;
        r.beamUntil = NowMs() + kBeamHoldMs + 2000;
        g_rLevel[slot] = kLevelMax;
        KameFireSounds(slot, 0);
        ShotOf(slot) = Shot{};   // no blasts for an older build's beam
        break;
    case kFxBeamOff:
        LookBeamOff(r.look);
        ShotOf(slot).on = false;
        break;
    case kFxTransform:
        TransformSounds(slot);
        break;
    default:
        if ((pick & 0xC0) == kFxSsLine) {   // his Super Saiyan line, at his body
            const int order = pick & 0x07;
            if (order >= 1) SsPlay((pick >> 3) & 0x07, order, slot);
            break;
        }
        if ((pick & 0xC0) == kFxFireLevel) {   // the beam on at its level: sounds, beam width, shake, ring, host push
            const uint8_t level = static_cast<uint8_t>((std::min)(pick & 0x3F, static_cast<int>(kLevelMax)));
            r.look.beamOn = true;
            r.beamUntil = NowMs() + KameHoldMs(level) + 2000;
            g_rLevel[slot] = level;
            KameFireSounds(slot, level);
            KameBlast(slot, body, level, FlyingClip(r.look.clip));   // armed: TickRemotes blasts at the beam's hits
        }
        break;
    }
}

void OnSessionEnd() {
    // The kit ticks only inside a session: whatever it holds is let go now, or a host who stops hosting in flight
    // stays in the air at the kit's speeds with Q swallowed, and the others' ball / beam / aura meshes stay standing.
    void* me = g_l.me;
    if (me && R::IsLive(me)) LocalReset("the session ended");
    else LookAllOff(g_l.look, nullptr);
    SyncFlightBob(me, false);
    g_l = Local{};
    g_qOwned.store(false, std::memory_order_release);
    for (Remote& r : g_r) {
        LookAllOff(r.look, r.body && R::IsLive(r.body) ? r.body : nullptr);
        r = Remote{};
    }
    // the kit's sounds and rings (hero_voice drops its voices itself when its ticks stop)
    for (int i = -1; i < coop::players::kMaxPeers; ++i) {
        KameHushSounds(i);
        KitHush(kLaneFlyLoop, i);
        KitHush(kLaneAura, i);
    }
    for (Shot& sh : g_shots) sh = Shot{};
    for (FlySnd& f : g_flySnd) f = FlySnd{};
    for (AuraSnd& a : g_auraSnd) a = AuraSnd{};
    for (Hum& h : g_hum) h = Hum{};
    for (int64_t& c : g_chantAt) c = 0;
    for (int64_t& t : g_voTransformAt) t = 0;
    for (Ring& rg : g_rings) { FxKill(rg.fx); rg = Ring{}; }
    for (Ring& rg : g_impactRings) { FxKill(rg.fx); rg = Ring{}; }
    for (uint8_t& lv : g_rLevel) lv = 0;
    for (Quake& q : g_quakes) q = Quake{};
    g_kx = KameRelease{};
    g_kitWarm = 0;
    g_ss = SsLocal{};
}

void OnScareHit() {
    if (!g_l.goku) return;
    const int64_t now = NowMs();
    g_ss.lastHitMs = now;
    if (!g_l.ssj || now < g_ss.fightNext || g_ss.fightDue != 0 || g_ss.winDue != 0) return;
    if (g_ssRng() % 100 >= kSsFightPct) return;
    g_ss.fightDue = now + kSsFightDelayMs;
}

void OnScareWin(bool afterFightLine) {
    if (!g_l.goku || !g_l.ssj) return;
    const int64_t now = NowMs();
    g_ss.winDue = now + 500;
    g_ss.winGiveUp = now + (afterFightLine ? 25000 : 8000);
    g_ss.winAfter = afterFightLine;
    g_ss.winSeen = false;
    g_ss.fightDue = 0;
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t) {
    if ((msg != WM_KEYDOWN && msg != WM_KEYUP) || wParam != 'Q') return false;
    if (!g_qOwned.load(std::memory_order_acquire)) return false;
    return coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam));
}

}  // namespace coop::goku_kit
