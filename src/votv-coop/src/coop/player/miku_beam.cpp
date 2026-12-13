// coop/player/miku_beam.cpp -- see coop/player/miku_beam.h.
//
// Reused (template rule): goku_kit's Kamehameha, copied here so goku_kit stays untouched -- its pak meshes and MIs
// (goku_ssj_kit.pak: STM_useful_beam_03_00 / kameha_03 / 01 / 10 / 12 with MI_GokuKit_Kame*, retinted through the MIDs'
// "color" and "strength"), its FX actors (StaticMeshActor, mobility 2, collision off), the ball's growth and its point
// light (scs_rig::AddGlowLightAt), the first-person ball in front of the view, the beam's trace and start point, the
// HeroCue wire and hero_voice's kit lane (KitPlay / KitGain / KitStop) for a sound heard at the body; goku_kit's
// InputOk gate and its host RadialForceActor push (pawns removed); hit_intent-free host damage through the game's own
// addDamage (int_objects::InvokeAddDamage). Kam 12-12: no explosion_C here (the Kame's blast rule does not apply).

#include "coop/player/miku_beam.h"

#include "coop/input/input_owner.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/miku_quirks.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/roach_entity.h"

#include "ue_wrap/actors/int_objects.h"
#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_bones.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/scs_rig.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

namespace coop::miku_beam {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};

// ---- the numbers (Kam 12-12) ----
constexpr const char* kSkinPrefix = "hatsune_miku_";
constexpr const char* kSnd = "miku_beam";          // miku_beam.wav beside the paks: mono 48 kHz 16-bit, 19.5 s
constexpr int kLane = 8;                           // hero_voice's kit lane of the beam (0-6 goku_kit, 7 jack_calls)
constexpr int64_t kFireMs = 10300;                 // into the sound: the beam fires
constexpr int64_t kEndMs = 19500;                  // the sound's end: the beam's
constexpr int64_t kBeamMs = kEndMs - kFireMs;
constexpr float kSndRangeCm = 8000.f;
constexpr int64_t kSndRetryMs = 1500;              // a KitPlay that failed (clip or device warming) is tried this long
constexpr float kBeamCm = 100000.f;                // the trace's reach (goku_kit's 1 km)
// damage + push (no blasts)
constexpr int64_t kDamageEveryMs = 500;
constexpr float kDamage = 100.f;                   // x power, every 0.5 s: moderate (the Kame's one hit is 1500)
constexpr float kDamageImpulse = 90000.f;          // x power, along the beam, with the damage
constexpr int64_t kPushEveryMs = 100;
constexpr float kPropVelMin = 250.f, kPropVel = 1400.f;     // AddImpulse(bVelChange) on a hit physics body, cm/s a push
constexpr int64_t kLaunchEveryMs = 200;
constexpr float kLaunchMin = 600.f, kLaunch = 3200.f;       // LaunchCharacter along the beam (cm/s), x power
constexpr float kLaunchUp = 350.f;
constexpr int64_t kRadialEveryMs = 250;
constexpr float kRadialBackCm = 300.f;             // the radial push's centre this far behind the hit: things go along it
constexpr float kRadialRadiusMin = 500.f, kRadialRadius = 1400.f;
constexpr float kRadialMin = 20000.f, kRadial = 160000.f;
// sleep
constexpr float kFullCost = 40.f;                  // sleep points (0..100) a whole beam takes, paid over its play
constexpr float kCancelCost = 0.f;   // Kam 12-13 "Just clicking the Miku Beam made my sleep go away": a let-go charge is free
constexpr float kPayStep = 1.f;                    // paid in steps of this
// look
constexpr float kBallMinCm = 8.f, kBallFullCm = 55.f;
constexpr float kBallCoreK = 0.3f, kBallShellK = 1.35f;
constexpr float kBallColor[4] = {0.03f, 0.85f, 0.72f, 1.f};
constexpr float kBeamColor[4] = {0.f, 0.75f, 0.62f, 1.f};
constexpr float kCoreColor[4] = {0.55f, 1.f, 0.92f, 1.f};
constexpr uint32_t kLightColor = 0xFF20FFD8u;      // FColor ARGB: teal
constexpr float kBallLightMin = 1500.f, kBallLightFull = 30000.f, kBallLightRadiusCm = 1400.f;
constexpr float kBeamLightFull = 60000.f, kBeamLightRadiusCm = 2800.f;
constexpr float kBeamWidth = 1.2f, kBeamCoreK = 1.4f;       // x 100 cm at full power (the Kame's full: 0.7 / 1)
constexpr float kBeamStrength = 5.f, kCoreStrength = 3.f, kHeadStrength = 4.f;   // the MIs' own
constexpr float kFpAheadCm = 55.f, kFpDownCm = 24.f, kFpGain = 0.75f, kFpLightK = 0.4f, kFpEyeCm = 100.f;

// The beam's power at `msIntoSound` (1 at the fire, falling slowly to 0 at the sound's end).
float PowerAt(int64_t msIntoSound) {
    if (msIntoSound < kFireMs) return 0.f;
    const float u = static_cast<float>(msIntoSound - kFireMs) / static_cast<float>(kBeamMs);
    return u >= 1.f ? 0.f : 1.f - u;
}
float WidthK(float p) { return 0.2f + 0.8f * p; }

// ---- wire ----
enum Op : uint8_t { kOpCharge = 1, kOpCancel = 2, kOpFire = 3, kOpEnd = 4 };
void SendCue(uint8_t op) {
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected()) return;
    N::HeroCuePayload p{};
    p.kind = N::kMikuBeamCue;
    p.pick = op;
    s->SendReliable(N::ReliableKind::HeroCue, &p, sizeof(p));
}
bool IsHost() {
    N::Session* s = g_session.load(std::memory_order_acquire);
    return s && s->connected() && s->role() == N::Role::Host;
}

// ---- sleep: miku_quirks' power meter (the PoPiPo run's: 0..100 points, floored at 10, back over 30) ----
bool PowerReady() { return coop::miku_quirks::PowerReady(); }
// Mid-beam: once the meter hit the floor she is tired and every cost would refuse (and say so): the beam plays out
// without more.
void PowerCost(float pts) { if (pts > 0.f && coop::miku_quirks::PowerReady()) coop::miku_quirks::PowerCost(pts); }

// ---- assets (goku_ssj_kit.pak) ----
struct Asset { void* p = nullptr; int32_t idx = -1; ue_wrap::GcPin pin; bool tried = false; };
enum Mesh : uint8_t { kMBeam, kMBeamCore, kMBall, kMBallCore, kMHead, kMeshCount };
struct MeshDef { const wchar_t* mesh; const wchar_t* mi; };
const MeshDef kMeshDefs[kMeshCount] = {
    {L"STM_useful_beam_03_00", L"MI_GokuKit_KameBeam"},          // X 0..100, YZ +-50
    {L"STM_useful_kameha_03_00_disp", L"MI_GokuKit_KameBeam"},   // X 0..100, YZ +-25
    {L"STM_useful_kameha_01_00", L"MI_GokuKit_KameBall"},        // X 0..100, YZ +-50
    {L"STM_useful_kameha_10_00", L"MI_GokuKit_KameCore"},        // X 4..53
    {L"STM_useful_kameha_12_00", L"MI_GokuKit_KameBall"},        // X -7..114, YZ +-67
};
Asset g_meshes[kMeshCount], g_mis[kMeshCount];
int64_t g_assetsTriedAt = 0;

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
std::wstring KitPath(const wchar_t* name) {
    return std::wstring(L"/Game/Mods/VOTVCoop/goku_kit/fx/") + name + L"." + name;
}
void* MeshAsset(uint8_t m) { return m < kMeshCount ? LoadAsset(g_meshes[m], KitPath(kMeshDefs[m].mesh)) : nullptr; }
void* MiAsset(uint8_t m) { return m < kMeshCount ? LoadAsset(g_mis[m], KitPath(kMeshDefs[m].mi)) : nullptr; }
void RetryAssets() {
    const int64_t now = NowMs();
    if (now - g_assetsTriedAt < 30000) return;
    g_assetsTriedAt = now;
    for (Asset& a : g_meshes) if (!a.p) a.tried = false;
    for (Asset& a : g_mis) if (!a.p) a.tried = false;
}

// ---- FX actors ----
struct FxActor { void* a = nullptr; int32_t idx = -1; void* mid = nullptr; };
bool FxLive(const FxActor& f) { return f.a && R::IsLiveByIndex(f.a, f.idx); }
void FxKill(FxActor& f) {
    if (FxLive(f)) E::DestroyActor(f.a);
    f = FxActor{};
}
bool FxMake(FxActor& f, uint8_t m, const ue_wrap::FVector& at) {
    if (FxLive(f)) return true;
    f.mid = nullptr;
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
void* g_setVecFn = nullptr;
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
void FxStrength(FxActor& f, float strength, const float* rgba) {
    if (void* mid = FxMid(f, rgba)) E::SetScalarParameterValue(mid, L"strength", strength);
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

// One body's look: the ball (charging) and the beam, each with a light.
struct Look {
    FxActor ball, ballCore, ballShell, beam, beamCore, head;
    void* ballLight = nullptr; int32_t ballLightIdx = -1; void* ballLightOn = nullptr;
    void* beamLight = nullptr; int32_t beamLightIdx = -1; void* beamLightOn = nullptr;
};
void LookBallOff(Look& l) {
    FxKill(l.ball); FxKill(l.ballCore); FxKill(l.ballShell);   // the light goes with its actor
    l.ballLight = nullptr; l.ballLightIdx = -1; l.ballLightOn = nullptr;
}
void LookBeamOff(Look& l) {
    FxKill(l.beam); FxKill(l.beamCore); FxKill(l.head);
    l.beamLight = nullptr; l.beamLightIdx = -1; l.beamLightOn = nullptr;
}
void LookAllOff(Look& l) { LookBallOff(l); LookBeamOff(l); }

// A light on `on`'s mesh, once per actor (scs_rig adds a component each call), its intensity each tick.
void LightOn(FxActor& on, void*& light, int32_t& idx, void*& lightOn, float intensity, float radius, float relX) {
    if (!FxLive(on)) return;
    if (lightOn != on.a) {
        lightOn = on.a;
        void* comp = E::GetStaticMeshComponent(on.a);
        light = comp ? ue_wrap::scs_rig::AddGlowLightAt(on.a, comp, kLightColor, intensity, radius, relX, 0.f, 0.f) : nullptr;
        idx = light ? R::InternalIndexOf(light) : -1;
        if (!light) UE_LOGW("miku_beam: a light could not be added");
    }
    if (light && R::IsLiveByIndex(light, idx)) E::SetLightIntensity(light, intensity);
}

float BallCm(float cf) { return kBallMinCm + (kBallFullCm - kBallMinCm) * cf; }
void DrawBallAt(Look& l, const ue_wrap::FVector& c, const ue_wrap::FVector& dir, float cf, float gain, float lightK) {
    const float t = static_cast<float>(NowMs() % 3600000) * 0.001f;
    const float pulse = 1.f + 0.05f * std::sin(t * 9.f) + 0.03f * std::sin(t * 23.f) + 0.04f * cf * std::sin(t * 31.f);
    const float core = 0.75f + 0.25f * std::sin(t * 14.f);
    const float d = BallCm(cf) * pulse;
    const ue_wrap::FRotator r = RotOf(dir);
    const float sb = d / 100.f, sk = kBallCoreK * d / 49.f, ss = kBallShellK * d / 134.f;
    if (FxMake(l.ball, kMBall, c)) {
        FxPlace(l.ball, Add(c, Mul(dir, -50.f * sb)), r, ue_wrap::FVector{sb, sb, sb});
        FxStrength(l.ball, (0.7f + 0.8f * cf) * gain, kBallColor);
    }
    if (FxMake(l.ballCore, kMBallCore, c)) {
        FxPlace(l.ballCore, Add(c, Mul(dir, -28.5f * sk)), r, ue_wrap::FVector{sk, sk, sk});
        FxStrength(l.ballCore, (1.2f + 1.2f * cf) * core * gain, kCoreColor);
    }
    if (FxMake(l.ballShell, kMHead, c)) {
        const ue_wrap::FRotator spin{r.Pitch, r.Yaw, std::fmod(t * 120.f, 360.f)};
        FxPlace(l.ballShell, Add(c, Mul(dir, -53.5f * ss)), spin, ue_wrap::FVector{ss, ss, ss});
        FxStrength(l.ballShell, (0.22f + 0.4f * cf) * (0.85f + 0.15f * std::sin(t * 6.f)) * gain, kBallColor);
    }
    LightOn(l.ballCore, l.ballLight, l.ballLightIdx, l.ballLightOn,
            (kBallLightMin + (kBallLightFull - kBallLightMin) * cf) * (0.8f + 0.2f * core) * lightK, kBallLightRadiusCm, 28.5f);
}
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
float HalfOf(void* body) {
    const float half = E::GetActorCharacterHalfHeight(body);
    return half > 10.f ? half : 90.f;
}
// Where her beam leaves her: in front of her chest.
ue_wrap::FVector BeamStart(void* body, const ue_wrap::FVector& dir) {
    ue_wrap::FVector c{};
    E::TryGetActorLocation(body, c);
    const ue_wrap::FVector flat = Unit(ue_wrap::FVector{dir.X, dir.Y, 0.f});
    return Add(Add(c, Mul(flat, 55.f)), ue_wrap::FVector{0.f, 0.f, HalfOf(body) * 0.35f});
}
// The ball at her hands (hand_R / hand_r, else in front of her chest).
void DrawBall(Look& l, void* body, const ue_wrap::FVector& dir, float cf) {
    void* bodies[2];
    ue_wrap::FVector hand{};
    const int n = Bodies(body, bodies);
    const bool have = n > 0 && (E::GetBoneWorldLocationByName(bodies[0], L"hand_R", hand) ||
                                E::GetBoneWorldLocationByName(bodies[0], L"hand_r", hand));
    const ue_wrap::FVector c = have ? Add(hand, Mul(dir, 10.f + 0.5f * BallCm(cf)))
                                    : Add(BeamStart(body, dir), Mul(dir, 0.5f * BallCm(cf)));
    DrawBallAt(l, c, dir, cf, 1.f, 1.f);
}
bool FirstPerson(void* me) {
    ue_wrap::FVector c{};
    if (!E::TryGetActorLocation(me, c)) return false;
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const ue_wrap::FVector head{c.X, c.Y, c.Z + HalfOf(me) * 0.8f};
    return Len(ue_wrap::FVector{cam.X - head.X, cam.Y - head.Y, cam.Z - head.Z}) <= kFpEyeCm;
}
ue_wrap::FVector CamUp() {
    const ue_wrap::FRotator cr = E::GetCameraRotation();
    const float p = cr.Pitch * 0.0174532925f, y = cr.Yaw * 0.0174532925f;
    return {-std::sin(p) * std::cos(y), -std::sin(p) * std::sin(y), std::cos(p)};
}
void DrawLocalBall(Look& l, void* me, float cf) {
    const ue_wrap::FVector fwd = DirOf(E::GetCameraRotation());
    if (!FirstPerson(me)) { DrawBall(l, me, fwd, cf); return; }
    const ue_wrap::FVector at = Add(Add(E::GetCameraLocation(), Mul(fwd, kFpAheadCm + 0.6f * BallCm(cf))), Mul(CamUp(), -kFpDownCm));
    DrawBallAt(l, at, fwd, cf, kFpGain, kFpLightK);
}
void DrawBeam(Look& l, const ue_wrap::FVector& from, const ue_wrap::FVector& to, float power) {
    const ue_wrap::FVector d = {to.X - from.X, to.Y - from.Y, to.Z - from.Z};
    const float len = (std::max)(50.f, Len(d));
    const ue_wrap::FVector u = Unit(d);
    const ue_wrap::FRotator r = RotOf(u);
    const float t = static_cast<float>(NowMs() % 3600000) * 0.001f;
    const float flick = 0.92f + 0.08f * std::sin(t * 41.f) * std::sin(t * 17.f);
    const float wk = WidthK(power) * flick;
    const float w = kBeamWidth * wk, c = kBeamCoreK * wk;
    const float s = 0.25f + 0.85f * power;
    if (FxMake(l.beam, kMBeam, from)) {
        FxPlace(l.beam, from, r, ue_wrap::FVector{len / 100.f, w, w});
        FxStrength(l.beam, kBeamStrength * s, kBeamColor);
    }
    if (FxMake(l.beamCore, kMBeamCore, from)) {
        FxPlace(l.beamCore, from, r, ue_wrap::FVector{len / 100.f, c, c});
        FxStrength(l.beamCore, kCoreStrength * s, kCoreColor);
    }
    if (FxMake(l.head, kMHead, to)) {
        FxPlace(l.head, Add(to, Mul(u, -53.f * c)), ue_wrap::FRotator{r.Pitch, r.Yaw, std::fmod(t * 200.f, 360.f)},
                ue_wrap::FVector{c, c, c});
        FxStrength(l.head, kHeadStrength * s, kBallColor);
    }
    LightOn(l.head, l.beamLight, l.beamLightIdx, l.beamLightOn, kBeamLightFull * (0.1f + 0.9f * power) * flick,
            kBeamLightRadiusCm, 0.f);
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

void* PuppetOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot < 0 || slot >= coop::players::kMaxPeers || reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive)
        return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}
bool IsPlayerBody(void* a) {
    if (!a) return false;
    if (a == coop::players::Registry::Get().Local()) return true;
    for (int i = 0; i < coop::players::kMaxPeers; ++i)
        if (PuppetOf(i) == a) return true;
    return false;
}

// ---- the push ----
void* g_addImpulseFn = nullptr;
void* g_simFn = nullptr;
bool g_primTried = false;
void PushComponent(void* comp, const ue_wrap::FVector& vel) {
    if (!comp || !R::IsLive(comp)) return;
    if (!g_primTried) {
        g_primTried = true;
        if (void* c = R::FindClass(L"PrimitiveComponent")) {
            g_addImpulseFn = R::FindFunction(c, L"AddImpulse");
            g_simFn = R::FindFunction(c, L"IsSimulatingPhysics");
        }
        UE_LOGI("miku_beam: PrimitiveComponent AddImpulse %p IsSimulatingPhysics %p", g_addImpulseFn, g_simFn);
    }
    if (!g_addImpulseFn) return;
    if (g_simFn) {
        ue_wrap::ParamFrame fs(g_simFn);
        const R::FName none{};
        if (!fs.valid()) return;
        fs.SetRaw(L"BoneName", &none, sizeof(none));
        if (!ue_wrap::Call(comp, fs) || !fs.Get<bool>(L"ReturnValue")) return;
    }
    ue_wrap::ParamFrame f(g_addImpulseFn);
    if (!f.valid()) return;
    const R::FName none{};
    f.SetRaw(L"Impulse", &vel, sizeof(vel));
    f.SetRaw(L"BoneName", &none, sizeof(none));
    f.Set<bool>(L"bVelChange", true);
    ue_wrap::Call(comp, f);
}
// LaunchCharacter on a Character (a creature on the host, or this peer's own player). False: not a Character.
bool Launch(void* actor, const ue_wrap::FVector& vel) {
    if (!actor || !R::IsLive(actor)) return false;
    void* fn = R::FindFunction(R::ClassOf(actor), L"LaunchCharacter");
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.SetRaw(L"LaunchVelocity", &vel, sizeof(vel));
    f.Set<bool>(L"bXYOverride", true);
    f.Set<bool>(L"bZOverride", true);
    return ue_wrap::Call(actor, f);
}
void* g_rfClass = nullptr;
void* g_fireImpulseFn = nullptr;
void* g_removeTypeFn = nullptr;
int32_t g_rfCompOff = -2, g_rfRadiusOff = -1, g_rfStrengthOff = -1, g_rfFalloffOff = -1;
// HOST: goku_kit's RadialForceActor push (pawns left alone), fired once at `at`.
void RadialPush(const ue_wrap::FVector& at, float radius, float strength) {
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
    }
    if (!g_rfClass || g_rfCompOff < 0 || g_rfRadiusOff < 0 || g_rfStrengthOff < 0 || !g_fireImpulseFn) return;
    void* a = E::SpawnActor(g_rfClass, at);
    if (!a) return;
    void* comp = *reinterpret_cast<void**>(static_cast<uint8_t*>(a) + g_rfCompOff);
    if (comp && R::IsLive(comp)) {
        *reinterpret_cast<float*>(static_cast<uint8_t*>(comp) + g_rfRadiusOff) = radius;
        *reinterpret_cast<float*>(static_cast<uint8_t*>(comp) + g_rfStrengthOff) = strength;
        if (g_rfFalloffOff >= 0) static_cast<uint8_t*>(comp)[g_rfFalloffOff] = 1;   // RIF_Linear
        if (g_removeTypeFn) {
            ue_wrap::ParamFrame f2(g_removeTypeFn);
            if (f2.valid()) {
                f2.Set<uint8_t>(L"ObjectType", 2);   // Pawn
                ue_wrap::Call(comp, f2);
            }
        }
        ue_wrap::ParamFrame fi(g_fireImpulseFn);
        if (fi.valid()) ue_wrap::Call(comp, fi);
    }
    E::DestroyActor(a);
}

// One beam's effects on the world this tick (`slot` < 0: the local Miku's). Every peer: its own player in the beam is
// launched along it. HOST: the damage every 0.5 s, the props and creatures pushed.
struct Hits { int64_t dmgAt = 0, pushAt = 0, launchAt = 0, radialAt = 0, selfAt = 0; };
void BeamWorld(Hits& hs, void* shooter, const ue_wrap::FVector& eye, const ue_wrap::FVector& dir, float power) {
    const int64_t now = NowMs();
    const bool host = IsHost();
    void* me = coop::players::Registry::Get().Local();
    const bool selfDue = shooter != me && now >= hs.selfAt;
    const bool hostDue = host && (now >= hs.dmgAt || now >= hs.pushAt || now >= hs.launchAt || now >= hs.radialAt);
    if (!selfDue && !hostDue) return;
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector beamEnd = BeamEnd(eye, dir, shooter, &h);
    if (host) coop::roach_entity::HostBeam(eye, beamEnd, power);   // the Big Roach (no collision: judged by the line)
    if (!h.blocked) return;
    void* actor = h.actor && R::IsLive(h.actor) ? h.actor : nullptr;
    if (selfDue && actor && actor == me) {   // another Miku's beam on this player: launched along it
        hs.selfAt = now + kLaunchEveryMs;
        const float v = kLaunchMin + (kLaunch - kLaunchMin) * power;
        Launch(me, Add(Mul(dir, v), ue_wrap::FVector{0.f, 0.f, kLaunchUp * (0.4f + 0.6f * power)}));
    }
    if (!host) return;
    const bool player = IsPlayerBody(actor);
    if (now >= hs.dmgAt) {
        hs.dmgAt = now + kDamageEveryMs;
        if (actor && !player && actor != shooter) {
            const bool ok = ue_wrap::int_objects::InvokeAddDamage(actor, shooter, kDamage * power, h.point,
                                                                  Mul(dir, kDamageImpulse * power));
            static int s_said = 0;
            if (s_said < 8) {
                ++s_said;
                UE_LOGI("miku_beam: hit %ls for %.0f (power %.2f)%s", R::ClassNameOf(actor).c_str(), kDamage * power,
                        power, ok ? "" : " (it takes no addDamage)");
            }
        }
    }
    if (now >= hs.pushAt) {
        hs.pushAt = now + kPushEveryMs;
        if (!player) PushComponent(h.component, Mul(dir, kPropVelMin + (kPropVel - kPropVelMin) * power));
    }
    if (now >= hs.launchAt) {
        hs.launchAt = now + kLaunchEveryMs;
        if (actor && !player && actor != shooter) {
            const float v = kLaunchMin + (kLaunch - kLaunchMin) * power;
            Launch(actor, Add(Mul(dir, v), ue_wrap::FVector{0.f, 0.f, kLaunchUp * (0.4f + 0.6f * power)}));
        }
    }
    if (now >= hs.radialAt) {
        hs.radialAt = now + kRadialEveryMs;
        RadialPush(Add(h.point, Mul(dir, -kRadialBackCm)), kRadialRadiusMin + (kRadialRadius - kRadialRadiusMin) * power,
                   kRadialMin + (kRadial - kRadialMin) * power);
    }
}

// ---- the sound on a body (`slot` < 0: the local player's, unplaced) ----
struct Snd { int64_t at = 0; bool playing = false; };
Snd g_snd[coop::players::kMaxPeers + 1];   // index kMaxPeers: the local player
Snd& SndOf(int slot) { return g_snd[slot < 0 ? coop::players::kMaxPeers : slot]; }
void SoundStart(int slot) {
    Snd& s = SndOf(slot);
    s = Snd{};
    s.at = NowMs();
    s.playing = HV::KitPlay(kLane, slot < 0 ? 0 : slot, slot < 0, kSnd, 1.f, false, false, kSndRangeCm);
}
void SoundStop(int slot) {
    Snd& s = SndOf(slot);
    if (s.at != 0) HV::KitStop(kLane, slot < 0 ? 0 : slot, slot < 0);   // its fade-out
    s = Snd{};
}
// Started late if it could not start at once (the clip or the device warming); its volume falls with the beam.
void SoundTick(int slot, float gain) {
    Snd& s = SndOf(slot);
    if (s.at == 0) return;
    const bool local = slot < 0;
    if (!s.playing && NowMs() - s.at <= kSndRetryMs)
        s.playing = HV::KitPlay(kLane, local ? 0 : slot, local, kSnd, 1.f, false, false, kSndRangeCm);
    if (s.playing) HV::KitGain(kLane, local ? 0 : slot, local, (std::max)(0.001f, gain));
}

// ---- the local Miku ----
enum class St : uint8_t { Idle, Charge, Beam };
struct Local {
    void* me = nullptr;
    St st = St::Idle;
    int64_t at = 0;         // the press (the sound's start)
    bool lmbWas = false;
    float paid = 0.f;       // the beam's sleep paid so far
    Hits hits;
    Look look;
};
Local g_l;

bool KeyDown(int vk) { return (::GetAsyncKeyState(vk) & 0x8000) != 0; }
bool InputOk() {   // goku_kit's gate
    return coop::input::input_owner::IsForeground() && !coop::input::input_owner::GameOwnsText() &&
           !coop::input::input_owner::OverlayOwnsText() && !E::IsGamePaused() &&
           !(ue_wrap::sleep::EnsureResolved() && ue_wrap::sleep::IsSleeping());
}
bool HandsEmpty(void* me) {
    E::MainPlayerGrabState g{};
    if (!E::ReadMainPlayerGrabState(me, g)) return false;
    return !g.mainHand && !g.grabbingActor;
}
bool Downed(void* me) {
    bool rag = false, dead = false;
    return E::ReadMainPlayerRagdollState(me, rag, dead) && (rag || dead);
}

void LocalCancel(const char* why, bool cost) {
    if (g_l.st == St::Idle) return;
    const bool wasCharge = g_l.st == St::Charge;
    g_l.st = St::Idle;
    LookAllOff(g_l.look);
    SoundStop(-1);
    SendCue(wasCharge ? kOpCancel : kOpEnd);
    if (wasCharge && cost) PowerCost(kCancelCost);
    UE_LOGI("miku_beam: %s (%s)", wasCharge ? "charge cancelled" : "beam ended", why);
}

void TickLocal() {
    void* me = coop::players::Registry::Get().Local();
    if (me != g_l.me) {
        LocalCancel("a new body", false);
        LookAllOff(g_l.look);
        g_l = Local{};
        g_l.me = me;
    }
    if (!me || !R::IsLive(me)) return;
    const bool miku = coop::local_body::LocalSkinName().rfind(kSkinPrefix, 0) == 0;
    if (!miku) { LocalCancel("not Miku", false); g_l.lmbWas = false; return; }
    RetryAssets();
    const int64_t now = NowMs();
    const bool input = InputOk();
    const bool lmb = input && KeyDown(VK_LBUTTON);
    const bool press = lmb && !g_l.lmbWas;
    g_l.lmbWas = lmb;
    if (g_l.st != St::Idle && Downed(me)) { LocalCancel("down", false); return; }
    switch (g_l.st) {
    case St::Idle:
        if (!press || !HandsEmpty(me)) break;
        if (!PowerReady()) {
            coop::miku_quirks::PowerCost(kPayStep);   // refused (nothing taken): miku_quirks' own "Too sleepy" line
            break;
        }
        g_l.st = St::Charge;
        g_l.at = now;
        g_l.paid = 0.f;
        g_l.hits = Hits{};
        SoundStart(-1);
        SendCue(kOpCharge);
        UE_LOGI("miku_beam: charging (left click held)");
        break;
    case St::Charge:
        if (!lmb) { LocalCancel("let go before the beam", true); return; }
        if (!HandsEmpty(me)) { LocalCancel("the hands took something", false); return; }
        if (now - g_l.at >= kFireMs) {
            g_l.st = St::Beam;
            LookBallOff(g_l.look);
            SendCue(kOpFire);
            UE_LOGI("miku_beam: the beam fires");
        }
        break;
    case St::Beam: {
        const int64_t in = now - g_l.at;
        // the sleep, paid over the beam: kFullCost by its end
        const float owe = kFullCost * (std::min)(1.f, static_cast<float>(in - kFireMs) / static_cast<float>(kBeamMs));
        if (owe - g_l.paid >= kPayStep) { PowerCost(owe - g_l.paid); g_l.paid = owe; }
        if (in >= kEndMs) {
            if (kFullCost - g_l.paid > 0.f) PowerCost(kFullCost - g_l.paid);
            g_l.paid = kFullCost;
            LocalCancel("played out", false);
            return;
        }
        break;
    }
    }
    const int64_t in = now - g_l.at;
    if (g_l.st == St::Charge) {
        DrawLocalBall(g_l.look, me, (std::min)(1.f, static_cast<float>(in) / static_cast<float>(kFireMs)));
        SoundTick(-1, 1.f);
    } else if (g_l.st == St::Beam) {
        const float p = PowerAt(in);
        const ue_wrap::FVector eye = E::GetCameraLocation();
        const ue_wrap::FVector dir = DirOf(E::GetCameraRotation());
        DrawBeam(g_l.look, BeamStart(me, dir), BeamEnd(eye, dir, me, nullptr), p);
        BeamWorld(g_l.hits, me, eye, dir, p);
        SoundTick(-1, p);
    }
}

// ---- the others ----
struct Remote {
    void* body = nullptr;
    St st = St::Idle;
    int64_t at = 0;        // the sound's start on our side (the charge cue; a fire cue with none: kFireMs back)
    Hits hits;
    Look look;
};
Remote g_r[coop::players::kMaxPeers];

void RemoteOff(int i) {
    LookAllOff(g_r[i].look);
    SoundStop(i);
    g_r[i].st = St::Idle;
}

void TickRemotes() {
    const int64_t now = NowMs();
    for (int i = 0; i < coop::players::kMaxPeers; ++i) {
        Remote& r = g_r[i];
        void* body = PuppetOf(i);
        if (body != r.body) {
            RemoteOff(i);
            r = Remote{};
            r.body = body;
        }
        if (!body || r.st == St::Idle) continue;
        if (coop::player_handshake::SkinForSlot(i).rfind(kSkinPrefix, 0) != 0) { RemoteOff(i); continue; }
        const int64_t in = now - r.at;
        if (in >= kEndMs + 1500 || (r.st == St::Charge && in >= kFireMs + 3000)) { RemoteOff(i); continue; }   // a lost cue
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(i));
        ue_wrap::FVector dir = rp ? rp->GetLatestAimDirection() : ue_wrap::FVector{};
        if (Len(dir) < 0.5f) dir = E::GetActorForwardVector(body);
        dir = Unit(dir);
        if (r.st == St::Charge) {
            DrawBall(r.look, body, dir, (std::min)(1.f, static_cast<float>(in) / static_cast<float>(kFireMs)));
            SoundTick(i, 1.f);
        } else {
            const float p = PowerAt((std::max)(in, kFireMs));
            if (in >= kEndMs) { RemoteOff(i); continue; }
            ue_wrap::FVector eye{};
            if (!rp || !rp->TryGetEyePosition(eye)) eye = BeamStart(body, dir);
            DrawBeam(r.look, BeamStart(body, dir), BeamEnd(eye, dir, body, nullptr), p);
            BeamWorld(r.hits, body, eye, dir, p);
            SoundTick(i, p);
        }
    }
}

// Warm the clip while a Miku is around (a 1.9 MB read, once a session).
bool g_warm = false;
void Warm() {
    if (g_warm) return;
    bool any = g_l.me && coop::local_body::LocalSkinName().rfind(kSkinPrefix, 0) == 0;
    for (int i = 0; !any && i < coop::players::kMaxPeers; ++i)
        any = g_r[i].body && coop::player_handshake::SkinForSlot(i).rfind(kSkinPrefix, 0) == 0;
    if (!any) return;
    g_warm = true;
    const int ms = HV::KitLoad(kSnd);
    UE_LOGI("miku_beam: %s.wav %s (%d ms)", kSnd, ms >= 0 ? "loaded" : "missing", ms);
}

}  // namespace

void SetSession(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    TickLocal();
    TickRemotes();
    Warm();
}

bool IsBeamCue(uint8_t kind) { return kind == N::kMikuBeamCue; }

void OnCue(uint8_t slot, uint8_t kind, uint8_t pick) {
    if (kind != N::kMikuBeamCue || slot >= coop::players::kMaxPeers ||
        slot == coop::players::Registry::Get().LocalPeerId())
        return;
    void* body = PuppetOf(slot);
    if (!body) return;
    Remote& r = g_r[slot];
    if (r.body != body) {
        RemoteOff(slot);
        r = Remote{};
        r.body = body;
    }
    const int64_t now = NowMs();
    switch (pick) {
    case kOpCharge:
        LookAllOff(r.look);
        r.st = St::Charge;
        r.at = now;
        r.hits = Hits{};
        SoundStart(slot);
        break;
    case kOpFire:
        // its charge cue lost: the beam without the sound (the clip cannot start 10.3 s in); else the sound keeps its
        // own clock and the fire marks the beam's
        r.at = now - kFireMs;
        r.st = St::Beam;
        r.hits = Hits{};
        LookBallOff(r.look);
        break;
    case kOpCancel:
    case kOpEnd:
        RemoteOff(slot);
        break;
    default:
        break;
    }
}

void OnSessionEnd() {
    LocalCancel("the session ended", false);
    LookAllOff(g_l.look);
    void* me = g_l.me;
    g_l = Local{};
    g_l.me = me;
    for (int i = 0; i < coop::players::kMaxPeers; ++i) {
        RemoteOff(i);
        g_r[i] = Remote{};
    }
    for (Snd& s : g_snd) s = Snd{};
    g_warm = false;
}

}  // namespace coop::miku_beam
