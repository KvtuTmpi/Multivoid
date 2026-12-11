// coop/world/ki_crater.cpp -- see coop/world/ki_crater.h.
//
// Reused, nothing new on disk: the shovel's dig hole (dirthole2_dirthole_L), the explosion scorch decal material
// (nst_decal_scorch, grime_explosionScorch's) and the hole decal (Inst_holeDecal), the forest rocks for rubble, and
// the campfire / car smoke particle systems -- all from VotV's own pak, loaded by path. ki_fx's patterns throughout
// (Asset load + pin, a Comp held by its slot, Deactivate so the particles fade instead of popping).

#include "coop/world/ki_crater.h"

#include "coop/player/players_registry.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>

namespace coop::ki_crater {
namespace {

namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
using ue_wrap::FRotator;
using ue_wrap::FVector;

constexpr int32_t kSmokeGm = 24 * 60;        // one in-game day of smoke
constexpr int32_t kFadeGm = 3 * 60;          // ...shrinking over its last 3 game hours
constexpr float kFadeFloor = 0.35f;          // to this share of its size, then put out
constexpr int32_t kEarlySkewGm = 30;         // a client's clock a little behind the host's still shows it
constexpr int64_t kTickMs = 500;
constexpr int64_t kRedrawGapMs = 5000;
constexpr int64_t kDestroyAfterOutMs = 30000;   // the particles already out have faded by then
constexpr int64_t kRetryMs = 10000;

// The sizes (cm, scale-free: each mesh is sized from its own bounds).
constexpr float kHoleRadiusCm = 160.f;       // ~3.2 m across
constexpr float kHoleSinkCm = 25.f;          // into the surface, so its rim sits in it
constexpr int kRubble = 6;
constexpr float kRubbleMinCm = 40.f, kRubbleMaxCm = 90.f;
// DecalActor's DecalSize is (128, 256, 256) half extents: X the depth it projects through, Y/Z its face.
constexpr float kScorchDepth = 2.0f, kScorchFace = 1.35f;   // ~7 m across, +-2.5 m deep (a rough rock face)
constexpr float kHoleDecalDepth = 1.5f, kHoleDecalFace = 0.6f;
constexpr float kSmokeOutCm = 60.f;
constexpr float kPlumeScale = 2.5f, kSmoulderScale = 2.0f;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Asset {
    const wchar_t* path;
    const wchar_t* classPart;   // the loaded object's class name must contain this
    void* obj = nullptr;
    int32_t idx = -1;
    bool tried = false;
    int64_t triedAt = 0;
    bool logged = false, missLogged = false;
    ue_wrap::GcPin pin;
};
Asset g_holeMesh{L"/Game/meshes/dirthole2/dirthole2_dirthole_L.dirthole2_dirthole_L", L"StaticMesh"};
Asset g_scorchMat{L"/Game/materials/unsorted/nst_decal_scorch.nst_decal_scorch", L"Material"};
Asset g_holeMat{L"/Game/materials/unsorted/Inst_holeDecal.Inst_holeDecal", L"Material"};
Asset g_rocks[kRubble] = {
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_000.forestRocks_rock_000", L"StaticMesh"},
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_001.forestRocks_rock_001", L"StaticMesh"},
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_002.forestRocks_rock_002", L"StaticMesh"},
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_003.forestRocks_rock_003", L"StaticMesh"},
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_004.forestRocks_rock_004", L"StaticMesh"},
    {L"/Game/meshes/forestLogsRocks/forestRocks_rock_005.forestRocks_rock_005", L"StaticMesh"},
};
Asset g_plume{L"/Game/particles/eff_campfireSmoke.eff_campfireSmoke", L"ParticleSystem"};
Asset g_smoulder{L"/Game/particles/eff_carSmoke.eff_carSmoke", L"ParticleSystem"};

void* Load(Asset& a) {
    if (a.obj && R::IsLiveByIndex(a.obj, a.idx)) return a.obj;
    a.obj = nullptr;
    const int64_t now = NowMs();
    if (a.tried && now - a.triedAt < kRetryMs) return nullptr;
    a.tried = true;
    a.triedAt = now;
    void* o = ue_wrap::asset_load::LoadObjectByPath(a.path);
    if (o && R::ClassNameOf(o).find(a.classPart) != std::wstring::npos) {
        a.pin.Pin(o);
        a.obj = o;
        a.idx = R::InternalIndexOf(o);
        if (!a.logged) { a.logged = true; UE_LOGI("ki_crater: %ls loaded (%p)", a.path, o); }
        return o;
    }
    if (!a.missLogged) {
        a.missLogged = true;
        UE_LOGW("ki_crater: %ls not loaded -- that part of the crater is off", a.path);
    }
    return nullptr;
}

// A spawned object, compared and called only while its slot still holds it.
struct Held {
    void* obj = nullptr;
    int32_t idx = -1;
    void Set(void* o) { obj = o; idx = o ? R::InternalIndexOf(o) : -1; }
    void* Live() const { return obj && R::IsLiveByIndex(obj, idx) ? obj : nullptr; }
    bool Lost() const { return obj && !Live(); }   // it was spawned and is gone (the world went)
};

struct Smoke {
    Asset* tmpl;
    float scale;
    float upCm;
    Held comp;
    float shownScale = 0.f;
    int64_t outAt = 0;        // put out (Deactivate) at; destroyed kDestroyAfterOutMs later
};

State g_s;
bool g_drawn = false;
int64_t g_nextTick = 0, g_drawnAt = 0;
Held g_hole, g_scorch, g_holeDecal;
Held g_rubble[kRubble];
Smoke g_smoke[2] = {{&g_plume, kPlumeScale, 40.f}, {&g_smoulder, kSmoulderScale, 0.f}};

// ---- engine calls ----
void* g_gsCdo = nullptr;
void* g_spawnAtFn = nullptr;     // GameplayStatics::SpawnEmitterAtLocation
void* g_activateFn = nullptr;    // ActorComponent::Activate(bReset)
void* g_deactivateFn = nullptr;  // ActorComponent::Deactivate
void* g_isActiveFn = nullptr;    // ActorComponent::IsActive
void* g_scaleFn = nullptr;       // SceneComponent::SetRelativeScale3D
void* g_decalMatFn = nullptr;    // DecalComponent::SetDecalMaterial

void ResolveFns() {
    if (!g_gsCdo) g_gsCdo = R::FindClassDefaultObject(L"GameplayStatics");
    if (g_gsCdo && !g_spawnAtFn)
        if (void* cls = R::ClassOf(g_gsCdo)) g_spawnAtFn = R::FindFunction(cls, L"SpawnEmitterAtLocation");
    if (void* c = (!g_activateFn || !g_deactivateFn || !g_isActiveFn) ? R::FindClass(L"ActorComponent") : nullptr) {
        if (!g_activateFn) g_activateFn = R::FindFunction(c, L"Activate");
        if (!g_deactivateFn) g_deactivateFn = R::FindFunction(c, L"Deactivate");
        if (!g_isActiveFn) g_isActiveFn = R::FindFunction(c, L"IsActive");
    }
    if (!g_scaleFn)
        if (void* c = R::FindClass(L"SceneComponent")) g_scaleFn = R::FindFunction(c, L"SetRelativeScale3D");
    if (!g_decalMatFn)
        if (void* c = R::FindClass(L"DecalComponent")) g_decalMatFn = R::FindFunction(c, L"SetDecalMaterial");
}

void* SpawnEmitter(void* ctx, void* tmpl, const FVector& loc, float scale) {
    if (!ctx || !tmpl || !g_gsCdo || !g_spawnAtFn) return nullptr;
    ue_wrap::ParamFrame f(g_spawnAtFn);
    if (!f.valid()) return nullptr;
    const FRotator rot{};
    const FVector s{scale, scale, scale};
    f.Set<void*>(L"WorldContextObject", ctx);
    f.Set<void*>(L"EmitterTemplate", tmpl);
    f.SetRaw(L"Location", &loc, sizeof(loc));
    f.SetRaw(L"Rotation", &rot, sizeof(rot));
    f.SetRaw(L"Scale", &s, sizeof(s));
    f.Set<bool>(L"bAutoDestroy", false);   // it lives the day: put out and removed here
    f.Set<uint8_t>(L"PoolingMethod", 0);
    f.Set<bool>(L"bAutoActivateSystem", true);
    if (!ue_wrap::Call(g_gsCdo, f)) return nullptr;
    void* comp = f.Get<void*>(L"ReturnValue");
    return comp && R::IsLive(comp) ? comp : nullptr;
}

void CallNoArgs(void* fn, void* obj) {
    if (!fn || !obj) return;
    ue_wrap::ParamFrame f(fn);
    if (f.valid()) ue_wrap::Call(obj, f);
}

bool IsActive(void* comp) {
    if (!g_isActiveFn || !comp) return true;   // unreadable: leave it be
    ue_wrap::ParamFrame f(g_isActiveFn);
    if (!f.valid() || !ue_wrap::Call(comp, f)) return true;
    return f.Get<bool>(L"ReturnValue");
}

void Activate(void* comp) {
    if (!g_activateFn || !comp) return;
    ue_wrap::ParamFrame f(g_activateFn);
    if (!f.valid()) return;
    f.Set<bool>(L"bReset", true);
    ue_wrap::Call(comp, f);
}

void SetCompScale(void* comp, float scale) {
    if (!g_scaleFn || !comp) return;
    ue_wrap::ParamFrame f(g_scaleFn);
    if (!f.valid()) return;
    const FVector s{scale, scale, scale};
    f.SetRaw(L"NewScale3D", &s, sizeof(s));
    ue_wrap::Call(comp, f);
}

// The rotator whose X axis is `d` (unit).
FRotator RotX(float dx, float dy, float dz) {
    constexpr float kDeg = 180.f / 3.14159265f;
    return FRotator{std::asin(std::clamp(dz, -1.f, 1.f)) * kDeg, std::atan2(dy, dx) * kDeg, 0.f};
}

// The rotator whose Z axis is `n` (unit): X-axis rotator of n, pitched down 90.
FRotator RotZ(float nx, float ny, float nz) {
    const float h = std::sqrt(nx * nx + ny * ny);
    if (h < 1e-3f) return FRotator{nz >= 0.f ? 0.f : 180.f, 0.f, 0.f};
    FRotator r = RotX(nx, ny, nz);
    r.Pitch -= 90.f;
    return r;
}

void* SpawnMesh(void* mesh, const FVector& at, const FRotator& rot, float radiusCm) {
    static void* s_cls = nullptr;
    if (!s_cls) s_cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || !s_cls) return nullptr;
    void* a = E::SpawnActor(s_cls, at);
    if (!a) return nullptr;
    void* comp = E::GetStaticMeshComponent(a);
    if (!comp) {
        E::DestroyActor(a);
        return nullptr;
    }
    E::SetComponentMobility(comp, 2);   // a runtime StaticMeshActor is Static: mesh, place and turn would no-op
    E::SetStaticMesh(comp, mesh);
    E::SetActorEnableCollision(a, false);
    E::SetActorRotation(a, rot);
    float s = 1.f;
    FVector o{}, ext{};
    if (E::GetActorBounds(a, false, o, ext)) {
        const float r = std::max({ext.X, ext.Y, ext.Z});
        if (r > 1.f) s = std::clamp(radiusCm / r, 0.05f, 20.f);
    }
    E::SetActorScale3D(a, FVector{s, s, s});
    E::SetActorLocation(a, at);
    return a;
}

void* SpawnDecal(void* mat, const FVector& at, const FRotator& rot, float depth, float face) {
    static void* s_cls = nullptr;
    if (!s_cls) s_cls = R::FindClass(L"DecalActor");
    if (!mat || !s_cls || !g_decalMatFn) return nullptr;
    void* a = E::SpawnActor(s_cls, at);
    if (!a) return nullptr;
    void* dc = nullptr;
    for (const auto& c : R::ChildObjectsOf(a))
        if (c.className == L"DecalComponent") { dc = c.object; break; }
    if (!dc) {
        E::DestroyActor(a);
        return nullptr;
    }
    E::SetComponentMobility(dc, 2);
    ue_wrap::ParamFrame f(g_decalMatFn);
    if (f.valid()) {
        f.Set<void*>(L"NewDecalMaterial", mat);
        ue_wrap::Call(dc, f);
    }
    E::SetActorRotation(a, rot);
    E::SetActorScale3D(a, FVector{depth, face, face});
    E::SetActorLocation(a, at);
    return a;
}

void Kill(Held& h) {
    if (void* a = h.Live()) E::DestroyActor(a);
    h = Held{};
}

void KillSmoke(Smoke& sm) {
    if (void* c = sm.comp.Live()) {
        CallNoArgs(g_deactivateFn, c);
        E::DestroyComponent(c, R::OuterOf(c));
    }
    sm.comp = Held{};
    sm.shownScale = 0.f;
    sm.outAt = 0;
}

void Undraw() {
    Kill(g_hole);
    Kill(g_scorch);
    Kill(g_holeDecal);
    for (Held& r : g_rubble) Kill(r);
    for (Smoke& sm : g_smoke) KillSmoke(sm);
    g_drawn = false;
}

// The ground under (x, y) near `z`: statics, a long trace down.
bool GroundAt(void* ctx, float x, float y, float z, FVector& out) {
    const uint8_t stat[] = {0};
    ue_wrap::trace::Hit h;
    if (!ue_wrap::trace::LineHitForObjects(ctx, FVector{x, y, z + 400.f}, FVector{x, y, z - 1500.f}, stat, 1, nullptr,
                                           0, &h) ||
        !h.blocked || !std::isfinite(h.point.Z))
        return false;
    out = h.point;
    return true;
}

void Draw(void* ctx) {
    ResolveFns();
    const State& s = g_s;
    const FVector hit{s.x, s.y, s.z};
    // The hole: the dig hole turned to the surface, sunk a little into it.
    const FVector holeAt{s.x - s.nx * kHoleSinkCm, s.y - s.ny * kHoleSinkCm, s.z - s.nz * kHoleSinkCm};
    if (void* m = Load(g_holeMesh)) g_hole.Set(SpawnMesh(m, holeAt, RotZ(s.nx, s.ny, s.nz), kHoleRadiusCm));
    // The decals project INTO the surface (their X axis along -normal), centred on the hit.
    const FRotator into = RotX(-s.nx, -s.ny, -s.nz);
    if (void* m = Load(g_scorchMat)) g_scorch.Set(SpawnDecal(m, hit, into, kScorchDepth, kScorchFace));
    if (void* m = Load(g_holeMat)) g_holeDecal.Set(SpawnDecal(m, hit, into, kHoleDecalDepth, kHoleDecalFace));
    // The rubble: thrown out in front of a face (its normal's level part), or round the hole on open ground. The
    // same seed on every peer, so every peer's rocks lie alike.
    std::mt19937 rng(static_cast<uint32_t>(static_cast<int32_t>(s.x) * 73856093) ^
                     static_cast<uint32_t>(static_cast<int32_t>(s.y) * 19349663));
    std::uniform_real_distribution<float> u01(0.f, 1.f);
    const float h = std::sqrt(s.nx * s.nx + s.ny * s.ny);
    const bool face = h > 0.35f;
    const float ox = face ? s.nx / h : 1.f, oy = face ? s.ny / h : 0.f;
    int placed = 0;
    for (int i = 0; i < kRubble; ++i) {
        void* m = Load(g_rocks[i]);
        if (!m) continue;
        float px, py;
        if (face) {
            const float out = 120.f + 330.f * u01(rng), side = (u01(rng) * 2.f - 1.f) * 260.f;
            px = s.x + ox * out - oy * side;
            py = s.y + oy * out + ox * side;
        } else {
            const float a = u01(rng) * 6.2831853f, r = 200.f + 220.f * u01(rng);
            px = s.x + std::cos(a) * r;
            py = s.y + std::sin(a) * r;
        }
        FVector g{};
        if (!GroundAt(ctx, px, py, s.z, g)) continue;
        const float size = kRubbleMinCm + (kRubbleMaxCm - kRubbleMinCm) * u01(rng);
        const FRotator rot{(u01(rng) - 0.5f) * 40.f, u01(rng) * 360.f, (u01(rng) - 0.5f) * 40.f};
        g.Z -= size * 0.3f;   // bedded in
        g_rubble[i].Set(SpawnMesh(m, g, rot, size));
        if (g_rubble[i].obj) ++placed;
    }
    g_drawn = true;
    g_drawnAt = NowMs();
    UE_LOGI("ki_crater: drawn at (%.0f, %.0f, %.0f) normal (%.2f, %.2f, %.2f) -- hole %s, scorch %s, hole decal %s, "
            "%d rubble rocks", s.x, s.y, s.z, s.nx, s.ny, s.nz, g_hole.obj ? "yes" : "NO", g_scorch.obj ? "yes" : "NO",
            g_holeDecal.obj ? "yes" : "NO", placed);
}

bool AnyLost() {
    if (g_hole.Lost() || g_scorch.Lost() || g_holeDecal.Lost()) return true;
    for (const Held& r : g_rubble)
        if (r.Lost()) return true;
    return false;
}

void TickSmoke(void* ctx, int64_t now) {
    int32_t gm = 0;
    const bool clock = GameMinutesNow(gm);
    const bool due = clock && g_s.startGm >= 0 && gm >= g_s.startGm - kEarlySkewGm && gm < g_s.startGm + kSmokeGm;
    const int32_t left = g_s.startGm + kSmokeGm - gm;
    const float share = !due ? 0.f : left >= kFadeGm ? 1.f
                                    : kFadeFloor + (1.f - kFadeFloor) * static_cast<float>(left) / kFadeGm;
    for (Smoke& sm : g_smoke) {
        void* c = sm.comp.Live();
        if (due) {
            if (!c) {
                sm.comp = Held{};
                const FVector at{g_s.x + g_s.nx * kSmokeOutCm, g_s.y + g_s.ny * kSmokeOutCm,
                                 g_s.z + g_s.nz * kSmokeOutCm + sm.upCm};
                c = SpawnEmitter(ctx, Load(*sm.tmpl), at, sm.scale * share);
                sm.comp.Set(c);
                sm.shownScale = sm.scale * share;
                sm.outAt = 0;
                if (c) UE_LOGI("ki_crater: %ls smoking (%.1f of its size, %d game minutes left)", sm.tmpl->path, share,
                               left);
                continue;
            }
            if (!IsActive(c)) Activate(c);   // a system that ran its course: again, the whole day
            const float want = sm.scale * share;
            if (std::fabs(want - sm.shownScale) > 0.02f) {
                SetCompScale(c, want);
                sm.shownScale = want;
            }
        } else if (c) {
            if (sm.outAt == 0) {
                CallNoArgs(g_deactivateFn, c);   // the emitters stop; the smoke already out drifts off
                sm.outAt = now;
                UE_LOGI("ki_crater: %ls put out (the day is over)", sm.tmpl->path);
            } else if (now - sm.outAt >= kDestroyAfterOutMs) {
                KillSmoke(sm);
            }
        }
    }
}

}  // namespace

bool GameMinutesNow(int32_t& out) {
    int32_t h = 0, m = 0, d = 0;
    if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, d) || d < 0 || h < 0 || m < 0) return false;
    out = d * 1440 + h * 60 + m;
    return true;
}

void Set(const State& s) {
    const bool ok = s.valid && std::isfinite(s.x) && std::isfinite(s.y) && std::isfinite(s.z) && std::isfinite(s.nx) &&
                    std::isfinite(s.ny) && std::isfinite(s.nz) && std::fabs(s.x) <= 1e7f && std::fabs(s.y) <= 1e7f &&
                    std::fabs(s.z) <= 1e7f;
    Undraw();
    g_s = State{};
    if (!ok) return;
    g_s = s;
    const float l = std::sqrt(s.nx * s.nx + s.ny * s.ny + s.nz * s.nz);
    if (l > 1e-3f) { g_s.nx /= l; g_s.ny /= l; g_s.nz /= l; } else { g_s.nx = 0.f; g_s.ny = 0.f; g_s.nz = 1.f; }
    g_nextTick = 0;
    UE_LOGI("ki_crater: set at (%.0f, %.0f, %.0f), smoke from game minute %d", s.x, s.y, s.z, s.startGm);
}

const State& Get() { return g_s; }

void Clear() {
    Undraw();
    g_s = State{};
}

void Tick() {
    if (!g_s.valid) return;
    const int64_t now = NowMs();
    if (now < g_nextTick) return;
    g_nextTick = now + kTickMs;
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return;   // no world here now: the pieces are checked again once there is
    if (g_drawn && AnyLost() && now - g_drawnAt >= kRedrawGapMs) Undraw();   // the world went and came again
    if (!g_drawn) Draw(ctx);
    TickSmoke(ctx, now);
}

}  // namespace coop::ki_crater
