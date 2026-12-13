// coop/world/flight23_entity.cpp -- see coop/world/flight23_entity.h.
//
// Reused (template rule): yamcha_visit's copy as it stands -- a SkeletalMeshActor wearing a pak mesh with its own
// skeleton and clip (PlayAnimation, SetPlayRate), the feet offset from the bounds, collision off, visitor_light's night
// light, the -90 yaw of a Blender/Kakarot pipeline mesh, the game's event state (votv_lib::SetEvent) on the copy, the
// gamemode's own wakeup() on every peer (WakeHere), the host's ~10 Hz pose stream on StoryEvent with a client's easing,
// the join replay, the world-unload end, the VOTVCOOP_*_TEST start and the night roll. teto_visit's FollowMiku /
// NavPathTo (engine_nav FindNavPath + ProjectToNav retry, the feet on a floor trace), her run-off shrink + eff_waWarp
// poof (TickRunFade, jack_actors::Emit) and her song on a hero_voice world channel (WorldWarm/WorldPlay/WorldMove).
// hyperion_bots' hunter EXP-Loader: the target pick (the nearest living player), the chase with a give-up, the hit on
// reach. majin_buu / perfect_cell's BashDoors and DoorDetour: door_C's own addDamage + doorOpen (what the game's
// murderKerfur_C runs on a door in its openDoors: its bytecode calls the door's doorOpen and addDamage by name).
// perfect_cell's HitPlayer: the punch (the game's ragdoll knock-down, over its 25 threshold) on the host's own player,
// player_hit::Deliver to a client's own machine.

#include "coop/world/flight23_entity.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/player_hit.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/save/save_transfer.h"
#include "coop/world/jack_actors.h"
#include "coop/world/majin_buu.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/roach_entity.h"
#include "coop/world/teto_visit.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_light.h"
#include "coop/world/yamcha_visit.h"

#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_nav.h"
#include "ue_wrap/engine/engine_player_verbs.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/votv_lib.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace coop::flight23_entity {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;

// ---- the assets (flight23.pak, mounted at /Game/Mods/VOTVCoop/flight23/; Votv_mp\flight23\build_all.ps1) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/flight23/SK_Flight23.SK_Flight23";
constexpr const wchar_t* kDancePath = L"/Game/Mods/VOTVCoop/flight23/A_Flight23_Dance.A_Flight23_Dance";
constexpr float kYawOffset = -90.f;          // the Blender pipeline's mesh faces +Y in UE (Yamcha's): the actor turns -90
constexpr float kChestAboveFeet = 125.f;     // he is 180 cm
constexpr const wchar_t* kPoofFx = L"/Game/particles/eff_waWarp.eff_waWarp";   // teto_visit's run-off poof
constexpr float kPoofScale = 0.7f;

// ---- his sounds: hero_voice world clips beside the paks (LogicMods\multivoid) ----
constexpr const char* kClipName = "flight23";   // flight23.sleeploop1.wav (his song, looped), flight23.punch1.wav (Kaboom)
constexpr int kSongChannel = 18, kBoomChannel = 19;   // hero_voice's world channels (kWorldChannels)
constexpr float kSongGain = 0.9f;
constexpr float kSongHearCm = 3000.f;        // the spec: heard from ~30 m...
constexpr float kSongFullCm = 1000.f;        // ...full at ~10 m (this peer's own player's distance sets the gain)
constexpr float kSongRangeCm = 6000.f;       // the channel's own linear fall-off, kept wide under that curve
constexpr float kBoomGain = 1.4f;
constexpr float kBoomRangeCm = 5000.f;

// ---- the hunt (defaults to confirm with Kam) ----
constexpr float kSpeedStart = 250.f;         // Kam 12-13: "starts out fast walking..."
constexpr float kSpeedEnd = 750.f;           // "...then slowly starts SPRINTING" (past a player's run)
constexpr int64_t kRampFromMs = 5000;        // he walks this long first...
constexpr int64_t kRampMs = 75000;           // ...then speeds up over this (60-90 s)
constexpr float kRateStart = 1.f, kRateEnd = 2.2f;   // the dance clip plays faster as he speeds up
constexpr float kReachCm = 120.f;            // the hit, in plan...
constexpr float kReachDzCm = 220.f;          // ...and this near in height (feet to feet)
constexpr int64_t kGiveUpMs = 4 * 60 * 1000; // never reached anyone: he poofs away
constexpr float kSpawnMinCm = 6000.f, kSpawnMaxCm = 8000.f;   // he appears this far from a player, out of sight
constexpr int kSpawnTries = 24;
constexpr int64_t kRepathMs = 600;
constexpr float kTurnDegS = 540.f;
// the hit: the punch's body and bone velocities (perfect_cell's shove numbers, a harder throw)
constexpr float kThrowSpeed = 1100.f;
constexpr float kAssumedMaxHp = 100.f;       // a client's max health is not on the wire: its own machine halves its own
constexpr int64_t kHitShrinkMs = 120, kHitGoneMs = 650, kHitEndMs = 1600;   // after the hit: he shrinks, poofs, ends
constexpr int64_t kGiveUpGoneMs = 900, kGiveUpEndMs = 1400;
// doors (majin_buu's BashDoors numbers): a closed door this near is broken open
constexpr float kDoorBashCm = 190.f;
constexpr float kDoorBashDzCm = 250.f;
constexpr float kDoorHitDamage = 100.f;      // door_pryable's crowbarOpen is a hit of 100 on itself: past the pry threshold
constexpr int64_t kDoorPauseMs = 450;        // he stops this long at a door he breaks
constexpr int64_t kDoorLookMs = 200;
constexpr float kDoorDetourCm = 1200.f;      // no path: a closed door this near (and nearer the goal) is walked to
constexpr int kDoorMaxTries = 3;

// ---- the rule ----
constexpr int kFirstDay = 3;                 // from game day 3
constexpr int kChanceOneIn = 6;              // about 1 in 6 a night
constexpr int kHourFrom = 21, kHourTo = 24;  // at night
constexpr int64_t kPollMs = 2000;
constexpr int64_t kTestAfterMs = 20000;
constexpr int64_t kPoseEveryMs = 100;
constexpr int64_t kWakeGapMs = 3000;

struct Pt { float x, y, z; };

enum Phase : uint8_t { kPhNone = 0, kPhChase, kPhHit, kPhGone, kPhEnded };

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    float feetOffset = 0.f;
    uint8_t phase = kPhNone;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    uint8_t clipSeq = 0, shownSeq = 0xFF;
    float shownRate = -1.f;
    int64_t lastRateAt = 0;
    int64_t lastPoseAt = 0;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool eventSet = false;
    int64_t lastWakeAt = 0;
    uint8_t prey = 0xFF;          // the slot he hunts; after the hit, the victim
    // the song (every peer)
    bool songOn = false;
    // the end (every peer): when the hit / give-up began on the host's event clock (-1: not yet), the shrink shown
    int64_t endAt = -1;
    float shownShare = 1.f;
    bool poofed = false;
    bool boomed = false;
    // a client's lead (his sprint outruns plain easing toward a 10 Hz pose)
    Pt vel{};
    int64_t cueAt = 0;
};
Copy g_c;
ue_wrap::GcPin g_meshPin, g_animPin;
void* g_anim = nullptr;
int32_t g_animIdx = -1;
bool g_animLoaded = false;

// ---- the host's run of him ----
struct DoorAt { void* door; int32_t idx; Pt at; int tries = 0; bool done = false; };
struct Run {
    int64_t pathAt = 0;
    Pt pathGoal{};
    std::vector<ue_wrap::FVector> path;
    size_t pathIdx = 1;
    bool havePath = false;
    int64_t pauseUntil = 0;
    std::vector<DoorAt> doors;
    bool doorsListed = false;
    int64_t nextDoorLook = 0;
    int64_t noTargetSince = 0;
};
Run g_r;

// HOST trigger state
int g_rollDay = -1, g_rollHour = -1;
int64_t g_nextPoll = 0;
int g_testEnv = -1;
bool g_testDone = true;
int64_t g_worldInAt = 0;
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;

N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}
int64_t EventMs() { return g_c.active ? NowMs() - g_c.startAt : 0; }

float Dist2D(const Pt& a, const Pt& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
float YawTo(const Pt& from, const Pt& to) { return std::atan2(to.y - from.y, to.x - from.x) * 180.f / 3.14159265f; }
Pt PlaceOf(void* actor) {
    ue_wrap::FVector v{};
    if (actor) E::TryGetActorLocation(actor, v);
    return {v.X, v.Y, v.Z};
}
float Smooth01(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
// His speed share (0 a fast walk .. 1 a sprint) at `ms` of the hunt: every peer reads the same clock.
float RampAt(int64_t ms) { return Smooth01(static_cast<float>(ms - kRampFromMs) / static_cast<float>(kRampMs)); }

// ---- the players (perfect_cell's view: the host's own health read off its pawn, a puppet's share off the wire) ----
struct Target { int slot = -1; bool local = false; void* body = nullptr; Pt at{}; float maxHp = kAssumedMaxHp; };
bool LocalHealth(void* me, float& hp, float& maxHp) {
    static void* s_cls = nullptr;
    static int32_t s_h = -1, s_m = -1;
    void* cls = me ? R::ClassOf(me) : nullptr;
    if (!cls) return false;
    if (cls != s_cls) {
        s_cls = cls;
        s_h = R::FindPropertyOffset(cls, L"save_health");
        s_m = R::FindPropertyOffset(cls, L"save_maxHealth");
    }
    if (s_h < 0 || s_m < 0) return false;
    std::memcpy(&hp, static_cast<const uint8_t*>(me) + s_h, sizeof(hp));
    std::memcpy(&maxHp, static_cast<const uint8_t*>(me) + s_m, sizeof(maxHp));
    return std::isfinite(hp) && std::isfinite(maxHp) && maxHp > 0.f;
}
std::vector<Target> LivePlayers() {
    std::vector<Target> out;
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me)) {
        Target t{reg.LocalPeerId(), true, me, PlaceOf(me)};
        float hp = 1.f, mx = 0.f;
        if (LocalHealth(me, hp, mx)) t.maxHp = mx;
        if (hp > 0.f) out.push_back(t);
    }
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a) || !(rp->GetHealth() > 0.f)) continue;
        out.push_back(Target{slot, false, a, PlaceOf(a)});
    }
    return out;
}
bool BodyAt(int slot, Pt& out) {
    for (const Target& t : LivePlayers())
        if (t.slot == slot) { out = t.at; return true; }
    return false;
}

// The ground under `p` (static + dynamic, the players ignored, a walkable face), from `up` over it to `down` under it.
bool GroundZ(const Pt& p, float& z, float up = 150.f, float down = 400.f) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statDyn[] = {0, 1};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector a{p.x, p.y, p.z + up}, b{p.x, p.y, p.z - down};
    if (ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h) && h.blocked &&
        h.normal.Z >= 0.7f && std::isfinite(h.point.Z)) {
        z = h.point.Z;
        return true;
    }
    return false;
}

// Something solid between `eye` and `at` (static + dynamic, the players ignored)?
bool Blocked(const Pt& eye, const Pt& at) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statDyn[] = {0, 1};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    ue_wrap::trace::Hit h;
    return ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{eye.x, eye.y, eye.z},
                                             ue_wrap::FVector{at.x, at.y, at.z}, statDyn, 2, bodies, nBodies, &h) &&
           h.blocked;
}

// ---- the wake-up (every peer; yamcha_visit's) ----
void WakeHere(const char* why) {
    const int64_t now = NowMs();
    if (now - g_c.lastWakeAt < kWakeGapMs) return;
    if (!ue_wrap::sleep::EnsureResolved() || !ue_wrap::sleep::IsSleeping()) return;
    g_c.lastWakeAt = now;
    const bool ok = ue_wrap::sleep::CallWakeup();
    UE_LOGI("flight23_entity: woke this player (%s)%s", why, ok ? "" : " -- the gamemode's wakeup() did not run");
}

// ---- the copy ----
bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

void LoadAnim() {
    if (g_animLoaded) return;
    g_animLoaded = true;
    void* a = ue_wrap::asset_load::LoadObjectByPath(kDancePath);
    if (!a || !R::IsLive(a)) {
        UE_LOGW("flight23_entity: his dance %ls did not load -- he stands in his rest pose", kDancePath);
        return;
    }
    g_animPin.Pin(a);
    g_anim = a;
    g_animIdx = R::InternalIndexOf(a);
}

bool PlayDance() {
    if (!g_c.comp || !ActorLive() || !g_anim || !R::IsLiveByIndex(g_anim, g_animIdx)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) s_fn = R::FindFunction(cls, L"PlayAnimation");
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", g_anim)) return false;
    f.Set<bool>(L"bLooping", true);
    g_c.shownRate = -1.f;
    return ue_wrap::Call(g_c.comp, f);
}

void SetRate(float rate) {
    if (!g_c.comp || !ActorLive()) return;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) s_fn = R::FindFunction(cls, L"SetPlayRate");
    }
    if (!s_fn) return;
    ue_wrap::ParamFrame r(s_fn);
    if (r.valid() && r.Set<float>(L"Rate", rate) && ue_wrap::Call(g_c.comp, r)) g_c.shownRate = rate;
}

void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset * g_c.shownShare});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        g_c.spawnTried = true;   // a missing pak does not come back by trying again
        UE_LOGW("flight23_entity: his mesh %ls did not load -- flight23.pak is missing; the hunt runs unseen", kMeshPath);
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("flight23_entity: his copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);   // nothing can touch or harm him
    ue_wrap::FVector o{}, ext{};
    g_c.feetOffset = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) g_c.feetOffset = at.z - (o.Z - ext.Z);
    LoadAnim();
    g_c.shownSeq = 0xFF;
    g_c.shownShare = 1.f;
    PlaceActor(feet, g_c.yaw);
    coop::visitor_light::Attach(actor, comp, kChestAboveFeet, g_c.feetOffset, 1.f, kYawOffset);
    // The game's event state (Kam 12-13 "normal event stuff"), on his actor as Perfect Cell's is; his own song plays,
    // so the game's event track is kept quiet (true), as Cell's, Buu's and Teto's are.
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, true, actor);
    UE_LOGI("flight23_entity: his copy stands (%p), %.0f cm tall, feet %.0f cm under its origin, event state set %d",
            actor, 2.f * ext.Z, g_c.feetOffset, g_c.eventSet ? 1 : 0);
}

void StopSong() {
    if (g_c.songOn) HV::WorldStop(kSongChannel);
    g_c.songOn = false;
}

void BeginLocal(const Pt& feet, uint32_t eventMs) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    SpawnCopy(feet);
    HV::WorldWarm(kClipName);
    WakeHere("Flight23 is coming");
    UE_LOGI("flight23_entity: the hunt began here at %u ms of its clock", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    StopSong();
    const bool eventCleared = ActorLive() && g_c.eventSet && ue_wrap::votv_lib::SetEvent(false, true, g_c.actor);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    UE_LOGI("flight23_entity: the hunt ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    g_c = Copy{};
}

// Every peer: his song looped at him while he hunts; this peer's player's distance sets its level (silent past
// kSongHearCm, full inside kSongFullCm).
void TickSong() {
    if (!g_c.active || g_c.phase != kPhChase) {
        if (g_c.songOn) StopSong();
        return;
    }
    const Pt at{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    float gain = 0.f;
    if (void* me = coop::players::Registry::Get().Local(); me && R::IsLive(me)) {
        const Pt p = PlaceOf(me);
        const float d = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
        gain = kSongGain * Smooth01((kSongHearCm - d) / (kSongHearCm - kSongFullCm));
    }
    if (!g_c.songOn) {
        HV::WorldWarm(kClipName);
        const uint32_t from = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));   // the loop wraps it
        const int take = HV::WorldPlay(kSongChannel, kClipName, HV::Event::SleepLoop, 0, false, at.x, at.y, at.z,
                                       std::max(gain, 0.001f), from);
        if (take < 0) return;   // warming (or no flight23.sleeploop1.wav): tried again next tick
        HV::WorldRange(kSongChannel, kSongRangeCm);
        g_c.songOn = true;
        UE_LOGI("flight23_entity: his song plays (from %u ms)", from);
        return;
    }
    HV::WorldMove(kSongChannel, at.x, at.y, at.z);
    HV::WorldGain(kSongChannel, std::max(gain, 0.001f));
}

// Every peer: the Kaboom at the victim, once, as the hit's phase is first seen here.
void PlayBoom() {
    if (g_c.boomed) return;
    g_c.boomed = true;
    Pt at{g_c.pos.x, g_c.pos.y, g_c.pos.z + 100.f};
    if (g_c.prey < coop::players::kMaxPeers) BodyAt(g_c.prey, at);
    HV::WorldWarm(kClipName);
    const int take = HV::WorldPlay(kBoomChannel, kClipName, HV::Event::Punch, 0, false, at.x, at.y, at.z, kBoomGain, 0);
    if (take >= 0) HV::WorldRange(kBoomChannel, kBoomRangeCm);
    UE_LOGI("flight23_entity: the Kaboom at slot %u %s", static_cast<unsigned>(g_c.prey),
            take >= 0 ? "plays" : "did NOT play (no flight23.punch1.wav, or not warm)");
}

// Every peer, the end (the hit or the give-up): the copy shrinks to nothing on the host's event clock (his material
// has no opacity to fade; teto_visit's TickRunFade), his light dims with him, and at nothing he is hidden in a poof.
void TickVanish() {
    if ((g_c.phase != kPhHit && g_c.phase != kPhGone) || g_c.endAt < 0) return;
    const int64_t in = EventMs() - g_c.endAt;
    const int64_t from = g_c.phase == kPhHit ? kHitShrinkMs : 0;
    const int64_t gone = g_c.phase == kPhHit ? kHitGoneMs : kGiveUpGoneMs;
    float share = 1.f;
    if (in >= gone) share = 0.f;
    else if (in > from) share = 1.f - Smooth01(static_cast<float>(in - from) / static_cast<float>(gone - from));
    if (!ActorLive()) return;
    if (std::fabs(share - g_c.shownShare) > 0.01f || (share <= 0.f && g_c.shownShare > 0.f)) {
        const float s = std::max(share, 0.02f);
        E::SetActorScale3D(g_c.actor, ue_wrap::FVector{s, s, s});
        coop::visitor_light::SetShare(g_c.actor, share);
        g_c.shownShare = share;
    }
    if (share <= 0.f && !g_c.poofed) {
        g_c.poofed = true;
        E::SetActorHiddenInGame(g_c.actor, true);
        const bool fx = coop::jack_actors::Emit(kPoofFx, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 90.f},
                                                kPoofScale);
        UE_LOGI("flight23_entity: he vanishes (%s), poof %d", g_c.phase == kPhHit ? "the hit" : "gave up", fx ? 1 : 0);
    }
}

void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();
    if (!ActorLive() && g_c.actor) {
        UE_LOGW("flight23_entity: his copy is gone from the world -- made again once a player stands in one");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;   // the event state went with the world; the new copy sets it again
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!host) {
        // his sprint: the pose target led by his speed (up to 200 ms past the last cue) and eased harder
        const float lead = g_c.cueAt != 0 ? static_cast<float>(std::min<int64_t>(NowMs() - g_c.cueAt, 200)) / 1000.f : 0.f;
        const Pt aim{g_c.target.x + g_c.vel.x * lead, g_c.target.y + g_c.vel.y * lead, g_c.target.z + g_c.vel.z * lead};
        const float d = std::sqrt((aim.x - g_c.pos.x) * (aim.x - g_c.pos.x) + (aim.y - g_c.pos.y) * (aim.y - g_c.pos.y) +
                                  (aim.z - g_c.pos.z) * (aim.z - g_c.pos.z));
        const float k = d > 1500.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 14.f);
        g_c.pos.x += (aim.x - g_c.pos.x) * k;
        g_c.pos.y += (aim.y - g_c.pos.y) * k;
        g_c.pos.z += (aim.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
    }
    if (g_c.phase == kPhHit) {
        PlayBoom();
        WakeHere("Flight23's hit");
    }
    TickVanish();
    PlaceActor(g_c.pos, g_c.yaw);
    if (g_c.clipSeq != g_c.shownSeq) {
        if (PlayDance() || !ActorLive()) g_c.shownSeq = g_c.clipSeq;
    }
    const int64_t now = NowMs();
    if (ActorLive() && g_c.phase == kPhChase && now - g_c.lastRateAt >= 250) {
        g_c.lastRateAt = now;
        const float rate = kRateStart + (kRateEnd - kRateStart) * RampAt(EventMs());
        if (std::fabs(rate - g_c.shownRate) > 0.04f) SetRate(rate);
    }
    TickSong();
}

// ---- the wire ----
N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventFlight23;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = 0;
    p.clipSeq = g_c.clipSeq;
    p.speaker = g_c.prey;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));
    p.x = g_c.pos.x;
    p.y = g_c.pos.y;
    p.z = g_c.pos.z;
    p.yaw = g_c.yaw;
    return p;
}

void Send(const N::StoryEventPayload& p, int onlySlot = -1) {
    auto* s = Sess();
    if (!s || !s->connected()) return;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::StoryEvent, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::StoryEvent, &p, sizeof(p));
}

// ---- the host's run ----

float TurnToward(float yaw, float want, int64_t dtMs) {
    const float d = std::fmod(want - yaw + 540.f, 360.f) - 180.f;
    const float step = kTurnDegS * static_cast<float>(dtMs) / 1000.f;
    return std::fabs(d) <= step ? want : yaw + (d > 0 ? step : -step);
}

// The NavMesh path from him to `goal` (teto_visit's NavPathTo). False: none.
bool NavPathTo(const Pt& goal, std::vector<ue_wrap::FVector>& out) {
    out.clear();
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    std::vector<ue_wrap::FVector> pts;
    const ue_wrap::FVector a{g_c.pos.x, g_c.pos.y, g_c.pos.z}, b{goal.x, goal.y, goal.z};
    bool ok = E::FindNavPath(ctx, a, b, pts);
    if (!ok) {
        const ue_wrap::FVector ext{150.f, 150.f, 300.f};
        ue_wrap::FVector a2 = a, b2 = b;
        const bool pa = E::ProjectToNav(ctx, a, ext, &a2), pb = E::ProjectToNav(ctx, b, ext, &b2);
        if (pa || pb) ok = E::FindNavPath(ctx, a2, b2, pts);
    }
    if (!ok || pts.size() < 2) return false;
    out = std::move(pts);
    return true;
}

void ListDoors() {
    if (g_r.doorsListed) return;
    g_r.doorsListed = true;
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        g_r.doors.push_back({d, R::InternalIndexOf(d), PlaceOf(d)});
    }
    UE_LOGI("flight23_entity: %zu doors in the world", g_r.doors.size());
}

bool DoorClosed(const DoorAt& d) {
    if (d.done || !R::IsLiveByIndex(d.door, d.idx)) return false;
    bool open = true;
    return ue_wrap::door::TryReadOpenIntent(d.door, open) && !open;
}

// HOST: a closed door within reach is broken down -- the door's own addDamage (its panels pushed past the pry
// threshold) and doorOpen, as murderKerfur_C's openDoors does; the mod's door lane carries the door to every peer.
// True while he stands at the door he breaks.
bool BashDoors(int64_t ms) {
    if (ms < g_r.pauseUntil) return true;
    if (ms < g_r.nextDoorLook) return false;
    g_r.nextDoorLook = ms + kDoorLookMs;
    ListDoors();
    for (DoorAt& d : g_r.doors) {
        if (Dist2D(g_c.pos, d.at) > kDoorBashCm || std::fabs(g_c.pos.z - d.at.z) > kDoorBashDzCm || !DoorClosed(d))
            continue;
        if (++d.tries >= kDoorMaxTries) d.done = true;   // a door that will not open is not hit forever
        ue_wrap::door::CallHit(d.door, ActorLive() ? g_c.actor : nullptr, kDoorHitDamage);
        const bool opened = ue_wrap::door::CallDoorOpen(d.door, true);
        g_c.yaw = YawTo(g_c.pos, d.at);
        g_r.pauseUntil = ms + kDoorPauseMs;
        g_r.pathAt = 0;   // the way through is open now: a new path
        UE_LOGI("flight23_entity: he breaks a door down (try %d, doorOpen %d)", d.tries, opened ? 1 : 0);
        return true;
    }
    return false;
}

// No path: the nearest closed door within kDoorDetourCm that is nearer the goal than he is (majin_buu's DoorDetour:
// the NavMesh may hold a closed door shut).
bool DoorDetour(const Pt& goal, Pt& out) {
    ListDoors();
    float best = kDoorDetourCm;
    const float mine = Dist2D(g_c.pos, goal);
    bool found = false;
    for (const DoorAt& d : g_r.doors) {
        if (!DoorClosed(d)) continue;
        const float dd = Dist2D(g_c.pos, d.at);
        if (dd < best && Dist2D(d.at, goal) < mine) { best = dd; out = d.at; found = true; }
    }
    return found;
}

// HOST: the nearest living player to him.
bool NearestPrey(Target& out) {
    float best = 1e30f;
    bool any = false;
    for (const Target& t : LivePlayers()) {
        const float d = Dist2D(t.at, g_c.pos) + std::fabs(t.at.z - g_c.pos.z);
        if (d < best) { best = d; out = t; any = true; }
    }
    return any;
}

// HOST: his one hit on `t`: the game's punch (the ragdoll knock-down) for half its max health, on its own machine.
void HitPlayer(const Target& t) {
    float dx = t.at.x - g_c.pos.x, dy = t.at.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const ue_wrap::FVector body{dx * kThrowSpeed, dy * kThrowSpeed, 450.f};
    const ue_wrap::FVector bone{dx * kThrowSpeed * 1.5f, dy * kThrowSpeed * 1.5f, 600.f};
    const ue_wrap::FVector at{t.at.x, t.at.y, t.at.z};
    bool ok = false;
    float dmg = 0.5f * kAssumedMaxHp;
    if (t.local) {
        float hp = 0.f, mx = 0.f;
        if (LocalHealth(t.body, hp, mx)) dmg = std::max(0.f, std::min(0.5f * mx, hp - 1.f));   // never kills (Kam 12-13)
        ok = E::InvokePunch(t.body, body, bone, L"chest", dmg, at);
    } else {
        N::PlayerHitPayload p{};
        p.verb = N::kPlayerHitVerbPunch;
        p.bone = coop::player_hit::BoneIndex(L"chest");
        p.cue = N::kPlayerHitCueHalfMax;   // the victim's machine halves its own max health
        p.damage = dmg;
        p.v0[0] = body.X; p.v0[1] = body.Y; p.v0[2] = body.Z;
        p.v1[0] = bone.X; p.v1[1] = bone.Y; p.v1[2] = bone.Z;
        p.v2[0] = at.X;   p.v2[1] = at.Y;   p.v2[2] = at.Z;
        ok = coop::player_hit::Deliver(static_cast<uint8_t>(t.slot), p);
    }
    UE_LOGI("flight23_entity: he hits slot %d (%s): punch for %s -- %s", t.slot, t.local ? "the host" : "a client",
            t.local ? "half its max health" : "half its own max (its machine)", ok ? "landed" : "NOT delivered");
}

void StartEnd(uint8_t phase, const char* why) {
    g_c.phase = phase;
    g_c.endAt = EventMs();
    g_c.lastPoseAt = 0;
    Send(PoseNow(N::kStoryOpPose));   // every peer sees the end at once
    UE_LOGI("flight23_entity: %s (%lld ms in)", why, static_cast<long long>(g_c.endAt));
}

void HostEnd(const char* why) {
    g_c.phase = kPhEnded;
    Send(PoseNow(N::kStoryOpEnd));
    EndLocal(why);
    g_r = Run{};
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    if (g_c.phase == kPhHit || g_c.phase == kPhGone) {
        if (ms - g_c.endAt >= (g_c.phase == kPhHit ? kHitEndMs : kGiveUpEndMs)) HostEnd("he is gone");
        return;
    }
    // Perfect Cell and Majin Buu beat everything: he is gone when they come
    if (coop::perfect_cell::Active() || coop::majin_buu::Active()) { StartEnd(kPhGone, "a bigger story came"); return; }
    if (ms >= kGiveUpMs) { StartEnd(kPhGone, "he gave up: nobody reached"); return; }
    Target prey;
    if (!NearestPrey(prey)) {
        if (g_r.noTargetSince == 0) g_r.noTargetSince = ms;
        if (ms - g_r.noTargetSince > 20000) StartEnd(kPhGone, "nobody left alive to hunt");
        return;
    }
    g_r.noTargetSince = 0;
    if (g_c.prey != static_cast<uint8_t>(prey.slot)) {
        g_c.prey = static_cast<uint8_t>(prey.slot);
        g_r.pathAt = 0;
        UE_LOGI("flight23_entity: he hunts slot %d", prey.slot);
    }
    Pt feet = prey.at;   // a player's place is the capsule's middle: the floor under it
    float fz = 0.f;
    if (GroundZ(prey.at, fz)) feet.z = fz;
    else feet.z -= 90.f;
    // the reach: the hit, then he vanishes
    if (Dist2D(g_c.pos, feet) <= kReachCm && std::fabs(g_c.pos.z - feet.z) <= kReachDzCm) {
        g_c.yaw = YawTo(g_c.pos, feet);
        HitPlayer(prey);
        StartEnd(kPhHit, "he reached his prey");
        return;
    }
    if (BashDoors(ms)) return;
    // the path, re-asked as the prey moves
    if (g_r.pathAt == 0 || ms - g_r.pathAt > kRepathMs || Dist2D(feet, g_r.pathGoal) > 200.f) {
        g_r.pathAt = ms;
        g_r.pathGoal = feet;
        g_r.pathIdx = 1;
        g_r.havePath = NavPathTo(feet, g_r.path);
        if (!g_r.havePath) {
            Pt door{};
            if (DoorDetour(feet, door)) {   // toward a shut door; BashDoors breaks it at kDoorBashCm
                g_r.path = {ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z}, ue_wrap::FVector{door.x, door.y, door.z}};
                g_r.havePath = true;
            }
        }
    }
    Pt next = feet;
    while (g_r.havePath && g_r.pathIdx < g_r.path.size() &&
           Dist2D(g_c.pos, Pt{g_r.path[g_r.pathIdx].X, g_r.path[g_r.pathIdx].Y, 0.f}) < 40.f)
        ++g_r.pathIdx;
    if (g_r.havePath && g_r.pathIdx < g_r.path.size())
        next = {g_r.path[g_r.pathIdx].X, g_r.path[g_r.pathIdx].Y, g_r.path[g_r.pathIdx].Z};
    const float speed = kSpeedStart + (kSpeedEnd - kSpeedStart) * RampAt(ms);
    const float step = speed * static_cast<float>(dtMs) / 1000.f;
    const float dn = Dist2D(g_c.pos, next);
    if (dn > 0.1f) {
        const float m = std::min(dn, step);
        g_c.pos.x += (next.x - g_c.pos.x) * m / dn;
        g_c.pos.y += (next.y - g_c.pos.y) * m / dn;
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, next), dtMs);
    }
    // the floor under him, traced from the higher of his feet and the next point (stairs up)
    Pt probe = g_c.pos;
    probe.z = std::max(g_c.pos.z, next.z);
    float z = 0.f;
    if (GroundZ(probe, z)) g_c.pos.z = z;
    else g_c.pos.z += (next.z - g_c.pos.z) * 0.2f;
}

// HOST: where he appears -- on the NavMesh kSpawnMinCm..kSpawnMaxCm from `near`, out of every player's sight (a
// solid thing between each player's eyes and his chest). None hidden: the furthest found from every player.
bool SpawnPoint(const Pt& near, Pt& out) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const std::vector<Target> players = LivePlayers();
    bool haveAny = false;
    float bestAny = -1.f;
    for (int i = 0; i < kSpawnTries; ++i) {
        const float a = static_cast<float>(g_rng() % 3600u) / 10.f * 3.14159265f / 180.f;
        const float r = kSpawnMinCm + static_cast<float>(g_rng() % 1000u) / 1000.f * (kSpawnMaxCm - kSpawnMinCm);
        Pt p{near.x + std::cos(a) * r, near.y + std::sin(a) * r, near.z};
        ue_wrap::FVector q{};
        if (!E::ProjectToNav(ctx, ue_wrap::FVector{p.x, p.y, p.z}, ue_wrap::FVector{600.f, 600.f, 3000.f}, &q)) continue;
        p = {q.X, q.Y, q.Z};
        float z = 0.f;
        if (GroundZ(p, z, 300.f, 600.f)) p.z = z;
        bool seen = false;
        float nearest = 1e30f;
        for (const Target& t : players) {
            const float d = Dist2D(t.at, p);
            nearest = std::min(nearest, d);
            if (d < kSpawnMinCm * 0.8f) { seen = true; break; }   // too near someone else
            if (!Blocked(Pt{t.at.x, t.at.y, t.at.z + 60.f}, Pt{p.x, p.y, p.z + kChestAboveFeet})) { seen = true; break; }
        }
        if (!seen) {
            out = p;
            UE_LOGI("flight23_entity: he appears out of sight %.0f m from a player (try %d)",
                    static_cast<double>(nearest / 100.f), i + 1);
            return true;
        }
        if (nearest > bestAny) { bestAny = nearest; out = p; haveAny = true; }
    }
    if (haveAny)
        UE_LOGW("flight23_entity: no hidden spot on the NavMesh -- he appears %.0f m from the nearest player, in sight",
                static_cast<double>(bestAny / 100.f));
    return haveAny;
}

void HostStart(const char* why) {
    if (g_c.active) return;
    const std::vector<Target> players = LivePlayers();
    if (players.empty()) return;
    const Target& anchor = players[g_rng() % players.size()];
    Pt spot{};
    if (!SpawnPoint(anchor.at, spot)) {
        UE_LOGW("flight23_entity: no NavMesh spot 60-80 m from slot %d -- not this time (%s)", anchor.slot, why);
        return;
    }
    BeginLocal(spot, 0);
    g_r = Run{};
    g_c.phase = kPhChase;
    g_c.clipSeq = 1;
    Target prey;
    if (NearestPrey(prey)) {
        g_c.prey = static_cast<uint8_t>(prey.slot);
        g_c.yaw = YawTo(spot, prey.at);
    }
    Send(PoseNow(N::kStoryOpStart));
    UE_LOGI("flight23_entity: Flight23 comes (%s) at (%.0f, %.0f, %.0f), hunting slot %u", why, spot.x, spot.y, spot.z,
            static_cast<unsigned>(g_c.prey));
}

// ---- the trigger (host) ----

int ReadDay(int* hourOut) {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d) || ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) {
        if (hourOut) *hourOut = h;
        return d;
    }
    return -1;
}

void TrackWorld(int64_t now) {
    if (!coop::players::Registry::Get().Local()) {
        if (g_noLocalSince == 0) g_noLocalSince = now;
        if (now - g_noLocalSince > 5000) g_worldIn = false;
        return;
    }
    g_noLocalSince = 0;
    const uint32_t serial = coop::save_transfer::HostSlotSerial();
    if (g_worldIn && serial == g_worldSerial) return;
    g_worldIn = true;
    g_worldSerial = serial;
    g_worldInAt = now;
    g_rollDay = -1;
    g_rollHour = -1;
    g_testDone = false;
}

bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
           coop::teto_visit::Active() || coop::yamcha_visit::Active() || coop::roach_entity::Active() || HV::StoryActive() ||
           coop::jack_calls::HostCallBusy();
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_FLIGHT23_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_testEnv) UE_LOGI("flight23_entity: VOTVCOOP_FLIGHT23_TEST=1 -- he comes %lld s after a world loads",
                               static_cast<long long>(kTestAfterMs / 1000));
    }
    if (!g_testEnv || !g_worldIn || g_testDone || now - g_worldInAt < kTestAfterMs) return;
    if (coop::perfect_cell::Active() || coop::majin_buu::Active() || coop::jack_calls::HostCallBusy()) return;
    g_testDone = true;
    HostStart("VOTVCOOP_FLIGHT23_TEST");
}

// The night roll: from day kFirstDay, one roll a day (1 in kChanceOneIn) for an hour in [kHourFrom, kHourTo); at that
// hour he comes when no other story event runs (else asked again each poll until the night's hours end).
void PollNight() {
    if (!g_worldIn) return;
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < kFirstDay || hour < 0) return;
    if (day != g_rollDay) {
        g_rollDay = day;
        g_rollHour = -1;
        if (static_cast<int>(g_rng() % static_cast<unsigned>(kChanceOneIn)) == 0)
            g_rollHour = kHourFrom + static_cast<int>(g_rng() % static_cast<unsigned>(kHourTo - kHourFrom));
        UE_LOGI("flight23_entity: day %d -- %s", day, g_rollHour >= 0 ? "he comes tonight" : "not tonight");
        if (g_rollHour >= 0) UE_LOGI("flight23_entity: ...at %02d:00", g_rollHour);
    }
    if (g_rollHour < 0 || hour < g_rollHour || hour >= kHourTo) return;
    if (OtherStoryOn()) return;
    g_rollHour = -1;
    char why[64];
    std::snprintf(why, sizeof(why), "the night roll, day %d %02d:00", day, hour);
    HostStart(why);
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("flight23", g_c.active);   // hero_voice's story priority while he hunts
    auto* s = Sess();
    if (!s) return;
    const int64_t now = NowMs();
    const bool host = s->role() == N::Role::Host;
    static int64_t s_last = 0;
    const int64_t dt = s_last == 0 ? 0 : std::min<int64_t>(now - s_last, 200);
    s_last = now;
    TrackWorld(now);
    if (host) {
        if (!g_c.active) {
            if (now >= g_nextPoll) {
                g_nextPoll = now + kPollMs;
                PollTest(now);
                if (!g_c.active) PollNight();
            }
        } else {
            HostRun(dt);
            if (g_c.active && now - g_c.lastPoseAt >= kPoseEveryMs) {
                g_c.lastPoseAt = now;
                Send(PoseNow(N::kStoryOpPose));
            }
        }
    }
    if (!g_c.active) return;
    static int64_t s_noLocalSince = 0;
    if (!coop::players::Registry::Get().Local()) {
        if (s_noLocalSince == 0) s_noLocalSince = now;
        if (now - s_noLocalSince > 5000) {
            s_noLocalSince = 0;
            if (host) Send(PoseNow(N::kStoryOpEnd));
            EndLocal("the world unloaded");
            g_r = Run{};
        }
        return;
    }
    s_noLocalSince = 0;
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(g_c.pos);
    TickCopy(dt, host);
}

void OnCue(const coop::net::StoryEventPayload& p) {
    auto* s = Sess();
    if (!s || s->role() == N::Role::Host) return;   // host-authored only
    const bool placeOk = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw) &&
                         std::fabs(p.x) <= 1e7f && std::fabs(p.y) <= 1e7f && std::fabs(p.z) <= 1e7f;
    if (!placeOk || p.phase > kPhEnded) return;
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kStoryOpEnd:
        EndLocal("the host's hunt ended");
        return;
    case N::kStoryOpStart:
    case N::kStoryOpPose:
        break;
    default:
        return;
    }
    if (!g_c.active) {
        if (p.phase == kPhEnded) return;
        BeginLocal(at, p.eventMs);
        g_c.pos = at;
        g_c.yaw = p.yaw;
    } else {
        const int64_t start = NowMs() - static_cast<int64_t>(p.eventMs);
        if (std::llabs(start - g_c.startAt) > 500) g_c.startAt = start;
    }
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(at);
    const int64_t now = NowMs();
    const float sec = static_cast<float>(now - g_c.cueAt) / 1000.f;
    if (g_c.cueAt != 0 && sec > 0.02f && sec < 0.5f)
        g_c.vel = {(at.x - g_c.target.x) / sec, (at.y - g_c.target.y) / sec, (at.z - g_c.target.z) / sec};
    else
        g_c.vel = {};
    g_c.cueAt = now;
    if ((p.phase == kPhHit || p.phase == kPhGone) && g_c.endAt < 0) {
        g_c.endAt = static_cast<int64_t>(p.eventMs);
        g_c.vel = {};
        g_c.pos = at;   // the end is where the host had him
    }
    g_c.target = at;
    g_c.targetYaw = p.yaw;
    g_c.phase = p.phase;
    g_c.clipSeq = p.clipSeq;
    g_c.prey = p.speaker < coop::players::kMaxPeers ? p.speaker : 0xFF;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("flight23_entity: joiner slot %d told of the hunt in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }

}  // namespace coop::flight23_entity
