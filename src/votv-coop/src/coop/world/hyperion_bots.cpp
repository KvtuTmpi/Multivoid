// coop/world/hyperion_bots.cpp -- see coop/world/hyperion_bots.h.
//
// Reused (template rule): majin_buu (the host's brain and ~10 Hz pose stream, every peer's eased copy, the NavMesh walk
// via engine_nav's FindNavPath with ProjectToNav retries, the footstep contacts of the walk clip on a hero_voice world
// channel, the BUU_* chatter rows played with ChatLoad / ChatPlayAt and subtitled near, BashDoors' door_C list and
// door::CallDoorOpen, the connect replay and the host keeping its event when the last client leaves),
// link_ocarina_host (a slot's body on the host), vegeta_drop's walk-around-the-base waypoints.

#include "coop/world/hyperion_bots.h"

#include "coop/comms/chat_feed.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/jack_actors.h"
#include "coop/world/moonshot.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_nav.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <random>
#include <string>
#include <vector>

namespace coop::hyperion_bots {
namespace {

namespace N = coop::net;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace HV = coop::hero_voice;
namespace JA = coop::jack_actors;
using ue_wrap::FVector;

// ---- the copies ----
constexpr const wchar_t* kDir = L"/Game/Mods/VOTVCoop/jack/";
constexpr float kYawOffset = 0.f;   // BL2's rips face +X
struct ClipDef { const wchar_t* name; bool loop; float seconds; };
// Loader: A_Loader_<name> (jack_shop's build_jack.py picks from BL2's Base_BattleDroid).
enum : uint8_t { kLIdle = 0, kLWalk, kLTurnL, kLTurnR, kLSignal, kLDeath, kLUnbox, kLClips };
constexpr ClipDef kLoaderClips[kLClips] = {
    {L"Idle", true, 2.0f}, {L"Walk", true, 1.9667f}, {L"TurnL", false, 2.0f}, {L"TurnR", false, 2.0f},
    {L"Signal", true, 1.5667f}, {L"Death", false, 0.6333f}, {L"Unbox", false, 3.3667f}};
// CL4P-TP: A_Claptrap_<name> (Anim_Claptrap_Pruned).
enum : uint8_t { kCIdle = 0, kCMove, kCRotate, kCDance, kCStumped, kCPanic, kCClips };
constexpr ClipDef kClapClips[kCClips] = {
    {L"Idle", true, 2.0f}, {L"Move", true, 2.0f}, {L"Rotate", false, 0.6667f}, {L"Dance", false, 4.5667f},
    {L"Stumped", false, 2.8f}, {L"Panic", false, 5.0f}};

// ---- the sounds (bl2_loader.<kind><N>.wav: jack_shop/scripts/make_jack_clips.py) ----
constexpr const char* kSfx = "bl2_loader";
constexpr int kClapChannel = 10, kStepChannel = 11, kVoiceChannel = 12;   // hero_voice world channels
enum : uint8_t { kCueNone = 0, kCueServoUp, kCueServoDown, kCueBark, kCueSignal, kCueDigi };
constexpr float kStepGain = 0.45f, kServoGain = 0.5f, kBarkGain = 0.9f, kClapServoGain = 0.3f;
constexpr float kSfxRangeCm = 2500.f;
constexpr float kStepContact[] = {0.12f, 0.62f};   // GUESS: Patrol_Walk_F's two foot falls, as a fraction of the clip
constexpr float kStepMinMoveCm = 10.f;

// ---- CL4P-TP's brain ----
constexpr float kClapFollowCm = 320.f;      // further than this from its buyer: it rolls after him
constexpr float kClapStopCm = 220.f;
constexpr float kClapBehindCm = 180.f;
constexpr float kClapSpeed = 300.f, kClapRunSpeed = 520.f, kClapRunCm = 900.f;   // cm/s
constexpr float kClapTeleportCm = 3500.f;   // left this far behind (or a floor apart): it digistructs beside him
constexpr float kClapTeleportDz = 800.f;
constexpr float kDoorReachCm = 220.f;
constexpr int64_t kDoorLookMs = 400;
constexpr int64_t kIdleLineMinMs = 60000, kIdleLineMaxMs = 150000;   // Kam's VotV chatter rule: not too chatty
constexpr int64_t kDoorLineGapMs = 20000, kFollowLineGapMs = 30000;
const char* const kScenes[] = {"CLAPTRAP_ARRIVE", "CLAPTRAP_IDLE", "CLAPTRAP_DOOR", "CLAPTRAP_FOLLOW", "CLAPTRAP_BYE"};
enum : uint8_t { kSceneArrive = 0, kSceneIdle, kSceneDoor, kSceneFollow, kSceneBye, kSceneCount };
constexpr float kHearCm = 3000.f;           // hero_chatter's: a subtitle within 30 m of the speaker

// ---- the Loader's brain ----
constexpr float kLoaderSpeed = 120.f;       // GUESS: cm/s for Patrol_Walk_F at rate 1
constexpr float kLoaderTurnDegS = 55.f;     // Patrol_Turn_*_90 turns 90 degrees in its 2 s
constexpr float kLoaderTurnStartDeg = 50.f; // a corner sharper than this: it stops and turns in place
constexpr int64_t kPauseMinMs = 2000, kPauseMaxMs = 4500;
constexpr int kSignalPct = 30;              // of the pauses, this many are BL2's system-link signal
constexpr int64_t kSignalMs = 3133;         // two Signal loops
constexpr int64_t kBarkMinMs = 50000, kBarkMaxMs = 100000;
constexpr int64_t kServoMinMs = 7000, kServoMaxMs = 15000;
// The base (majin_buu's boxes: the lobby + corridor, the signal room), its perimeter kRingOutCm out.
constexpr float kBaseX0 = -1380.f, kBaseX1 = 460.f, kBaseY0 = 420.f, kBaseY1 = 2300.f, kBaseZ = 6245.f;
constexpr float kRingOutCm = 700.f;
constexpr float kNearBaseCm = 6000.f;       // a pod further from the base than this: the Loader rings its pod
constexpr float kPodRingCm = 900.f;

// ---- the wire ----
constexpr int64_t kPoseEveryMs = 100;
constexpr float kSnapCm = 600.f;            // a client's copy this far off: placed, not eased

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::mt19937 g_rng{std::random_device{}()};
int64_t Roll(int64_t lo, int64_t hi) { return lo + static_cast<int64_t>(g_rng() % static_cast<uint32_t>(hi - lo + 1)); }

float Dist2D(const FVector& a, const FVector& b) { return std::hypot(a.X - b.X, a.Y - b.Y); }
float YawTo(const FVector& a, const FVector& b) { return std::atan2(b.Y - a.Y, b.X - a.X) * 180.f / 3.14159265f; }
float WrapDeg(float d) {
    while (d > 180.f) d -= 360.f;
    while (d < -180.f) d += 360.f;
    return d;
}
FVector Fwd(float yawDeg) {
    const float r = yawDeg * 3.14159265f / 180.f;
    return FVector{std::cos(r), std::sin(r), 0.f};
}

std::atomic<N::Session*> g_session{nullptr};
N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    N::Session* s = Sess();
    return !s || !s->running() || s->role() == N::Role::Host;
}

struct Nav {
    std::vector<FVector> pts;
    size_t idx = 1;
    FVector goal{};
    int64_t at = 0;
    bool ok = false;
};

struct Bot {
    uint32_t id = 0;
    uint8_t item = 0;
    uint8_t owner = 0;
    int64_t t0 = 0;            // the pod's fall began (local clock)
    FVector land{};            // the pod's place and facing
    float landYaw = 0.f;
    bool revealed = false;
    FVector pos{};             // HOST: its place; CLIENT: the shown place
    float yaw = 0.f;
    FVector target{};          // CLIENT: the host's newest pose
    float targetYaw = 0.f;
    uint8_t clip = 0;
    int64_t clipAt = 0;        // the clip began (local clock)
    uint8_t cue = 0, cueArg = 0;
    uint32_t cueSeq = 0, cueSeqPlayed = 0;
    int64_t dieAt = 0;         // HOST: 0 never
    JA::Actor copy;
    bool spawnTried = false;
    // HOST brain
    Nav nav;
    bool walking = false;
    int64_t nextPose = 0, nextDoorLook = 0, nextLine = 0, lastDoorLine = 0, lastFollowLine = 0;
    int64_t pauseUntil = 0, nextBark = 0, nextServo = 0, busyUntil = 0;
    std::vector<FVector> ring;
    size_t wp = 0;
    bool turning = false;
    // every peer: the steps
    float lastPhase = 0.f;
    FVector lastStepAt{};
};
std::vector<Bot> g_bots;
uint32_t g_nextId = 1;
std::vector<std::pair<void*, int32_t>> g_doors;
int64_t g_doorsAt = 0;
int g_sceneRows[kSceneCount] = {-1, -1, -1, -1, -1};
bool g_sceneSaid[kSceneCount] = {};
int64_t g_lastTick = 0;

const ClipDef& Clip(const Bot& b, uint8_t c) {
    if (b.item == N::kJackItemLoader) return kLoaderClips[c < kLClips ? c : 0];
    return kClapClips[c < kCClips ? c : 0];
}
const wchar_t* MeshOf(uint8_t item) {
    return item == N::kJackItemLoader ? L"/Game/Mods/VOTVCoop/jack/SK_Loader.SK_Loader"
                                      : L"/Game/Mods/VOTVCoop/jack/SK_Claptrap.SK_Claptrap";
}
std::wstring AnimPath(const Bot& b, uint8_t c) {
    const std::wstring n = std::wstring(b.item == N::kJackItemLoader ? L"A_Loader_" : L"A_Claptrap_") + Clip(b, c).name;
    return std::wstring(kDir) + n + L"." + n;
}
const char* ItemName(uint8_t item) { return item == N::kJackItemLoader ? "Hyperion Loader" : "CL4P-TP"; }

Bot* Find(uint32_t id) {
    for (Bot& b : g_bots)
        if (b.id == id) return &b;
    return nullptr;
}

void* BodyOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) ? me : nullptr;
    }
    if (slot < 0 || slot >= coop::players::kMaxPeers) return nullptr;
    if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}

void Send(const N::JackShopPayload& p, int onlySlot = -1) {
    N::Session* s = Sess();
    if (!s || !s->connected() || s->role() != N::Role::Host) return;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::JackShop, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
}

N::JackShopPayload PoseOf(const Bot& b, uint8_t op) {
    N::JackShopPayload p{};
    p.op = op;
    p.item = b.item;
    p.slot = b.owner;
    p.id = b.id;
    p.clip = b.clip;
    p.cue = b.cue;
    p.cueArg = b.cueArg;
    p.cueSeq = b.cueSeq;
    p.x = b.pos.X; p.y = b.pos.Y; p.z = b.pos.Z;
    p.yaw = b.yaw;
    p.amount = b.dieAt ? static_cast<float>(std::max<int64_t>(0, b.dieAt - NowMs())) / 1000.f : 0.f;
    return p;
}

N::JackShopPayload DropOf(const Bot& b, const FVector& land, float yaw) {
    N::JackShopPayload p{};
    p.op = N::kJackOpDrop;
    p.item = b.item;
    p.slot = b.owner;
    p.id = b.id;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, NowMs() - b.t0));
    p.x = land.X; p.y = land.Y; p.z = land.Z;
    p.yaw = yaw;
    return p;
}

// ---- every peer: the copy, its clip, its sounds ----

void SetClip(Bot& b, uint8_t c) {
    if (b.clip == c) return;
    b.clip = c;
    b.clipAt = NowMs();
}

void ShowCopy(Bot& b) {
    if (!b.revealed) return;
    if (!b.copy.Live()) {
        if (b.spawnTried) return;
        b.spawnTried = true;
        if (!JA::SpawnSkel(b.copy, MeshOf(b.item), b.pos, b.yaw, kYawOffset)) return;
    }
    JA::Place(b.copy, b.pos, b.yaw, kYawOffset);
    if (b.copy.shownClip != b.clip) {
        const float rate = b.item == N::kJackItemClaptrap && b.clip == kCMove && b.walking ? 1.3f : 1.f;
        JA::PlayAnim(b.copy, AnimPath(b, b.clip).c_str(), Clip(b, b.clip).loop, rate, b.clip);
    }
}

void PlayCue(Bot& b) {
    if (b.cueSeq == b.cueSeqPlayed) return;
    b.cueSeqPlayed = b.cueSeq;
    if (!b.revealed) return;
    const bool loader = b.item == N::kJackItemLoader;
    const int ch = loader ? kVoiceChannel : kClapChannel;
    const float servo = loader ? kServoGain : kClapServoGain;
    const FVector at{b.pos.X, b.pos.Y, b.pos.Z + (loader ? 150.f : 80.f)};
    int played = -1;
    switch (b.cue) {
    case kCueServoUp:   played = HV::WorldPlay(ch, kSfx, HV::Event::Rage, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueServoDown: played = HV::WorldPlay(ch, kSfx, HV::Event::Burst, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueBark:      played = HV::WorldPlay(ch, kSfx, HV::Event::Punch, b.cueArg, false, at.X, at.Y, at.Z, kBarkGain, 0); break;
    case kCueSignal:    played = HV::WorldPlay(ch, kSfx, HV::Event::Rumble, -1, false, at.X, at.Y, at.Z, servo, 0); break;
    case kCueDigi:      coop::moonshot::Digistruct(b.pos); break;
    default: break;
    }
    if (played >= 0) HV::WorldRange(ch, kSfxRangeCm);
}

void TickSteps(Bot& b, int64_t now) {
    if (b.item != N::kJackItemLoader || !b.copy.Live() || b.clip != kLWalk) { b.lastPhase = 0.f; return; }
    const float len = kLoaderClips[kLWalk].seconds * 1000.f;
    const float phase = std::fmod(static_cast<float>(now - b.clipAt), len) / len;
    for (float c : kStepContact) {
        const bool crossed = b.lastPhase <= phase ? (b.lastPhase < c && phase >= c) : (b.lastPhase < c || phase >= c);
        if (!crossed || Dist2D(b.pos, b.lastStepAt) < kStepMinMoveCm) continue;
        b.lastStepAt = b.pos;
        if (HV::WorldPlay(kStepChannel, kSfx, HV::Event::Step, -1, false, b.pos.X, b.pos.Y, b.pos.Z, kStepGain, 0) >= 0)
            HV::WorldRange(kStepChannel, kSfxRangeCm);
    }
    b.lastPhase = phase;
}

int SceneRows(uint8_t scene) {
    if (scene >= kSceneCount) return 0;
    if (g_sceneRows[scene] < 0) {
        int n = 0;
        coop::hero_chatter::EventLine row;
        while (n < 64 && coop::hero_chatter::FindEventLine(kScenes[scene], n + 1, row)) ++n;
        g_sceneRows[scene] = n;
    }
    if (g_sceneRows[scene] == 0 && !g_sceneSaid[scene]) {
        g_sceneSaid[scene] = true;
        UE_LOGI("hyperion_bots: chatter.tsv has no %s rows -- CL4P-TP stays quiet there", kScenes[scene]);
    }
    return g_sceneRows[scene];
}

void PlayLine(const Bot& b, uint8_t scene, int order) {
    if (scene >= kSceneCount) return;
    coop::hero_chatter::EventLine row;
    if (!coop::hero_chatter::FindEventLine(kScenes[scene], order, row)) {
        if (!g_sceneSaid[scene]) {
            g_sceneSaid[scene] = true;
            UE_LOGI("hyperion_bots: chatter.tsv has no %s row %d here -- CL4P-TP's line is silent", kScenes[scene], order);
        }
        return;
    }
    const FVector at{b.pos.X, b.pos.Y, b.pos.Z + 100.f};
    bool voiced = false;
    if (row.hasClip && HV::ChatLoad(row.file, row.path) > 0) voiced = HV::ChatPlayAt(row.file, at.X, at.Y, at.Z);
    void* me = JA::WorldCtx();
    FVector mine{};
    const bool near = me && E::TryGetActorLocation(me, mine) &&
                      std::hypot(Dist2D(mine, at), mine.Z - at.Z) <= kHearCm;
    if (near && !row.text.empty()) coop::chat_feed::Push("CL4P-TP: " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("hyperion_bots: CL4P-TP %s line %d%s", kScenes[scene], order, voiced ? " (voiced)" : " (subtitle only)");
}

// HOST: a line for every peer (the host plays its own).
void HostLine(Bot& b, uint8_t scene) {
    const int n = SceneRows(scene);
    if (n <= 0) return;
    const int order = static_cast<int>(Roll(1, n));
    PlayLine(b, scene, order);
    N::JackShopPayload p = PoseOf(b, N::kJackOpLine);
    p.cue = scene;
    p.cueArg = static_cast<uint8_t>(order);
    Send(p);
}

void HostCue(Bot& b, uint8_t cue, uint8_t arg = 0) {
    b.cue = cue;
    b.cueArg = arg;
    ++b.cueSeq;
    PlayCue(b);   // the host's own copy
}

// ---- HOST: the walk ----

void Repath(Bot& b, const FVector& goal, int64_t now) {
    b.nav.at = now;
    b.nav.goal = goal;
    b.nav.idx = 1;
    b.nav.pts.clear();
    void* ctx = JA::WorldCtx();
    std::vector<FVector> pts;
    bool ok = ctx && E::FindNavPath(ctx, b.pos, goal, pts);
    if (ctx && !ok) {
        const FVector ext{150.f, 150.f, 300.f};
        FVector f2 = b.pos, t2 = goal;
        const bool pf = E::ProjectToNav(ctx, b.pos, ext, &f2), pt = E::ProjectToNav(ctx, goal, ext, &t2);
        if (pf || pt) ok = E::FindNavPath(ctx, f2, t2, pts);
    }
    b.nav.ok = ok && pts.size() >= 2;
    if (b.nav.ok) b.nav.pts = std::move(pts);
}

// Moves `b` toward `goal` along the NavMesh (straight at it when there is no path), feet kept on the ground. True once
// there.
bool Walk(Bot& b, const FVector& goal, float speed, float dt, int64_t now, bool turnInPlace) {
    if (Dist2D(b.pos, goal) < 60.f) return true;
    if (b.nav.at == 0 || now - b.nav.at > 1500 || Dist2D(goal, b.nav.goal) > 150.f) Repath(b, goal, now);
    FVector next = goal;
    if (b.nav.ok) {
        while (b.nav.idx < b.nav.pts.size() && Dist2D(b.pos, b.nav.pts[b.nav.idx]) < 40.f) ++b.nav.idx;
        if (b.nav.idx < b.nav.pts.size()) next = b.nav.pts[b.nav.idx];
    }
    const float want = YawTo(b.pos, next);
    const float diff = WrapDeg(want - b.yaw);
    if (turnInPlace && std::fabs(diff) > kLoaderTurnStartDeg) {   // the Loader stops and turns in place
        if (!b.turning) {
            b.turning = true;
            HostCue(b, kCueServoUp);
        }
        SetClip(b, diff > 0.f ? kLTurnL : kLTurnR);
        const float step = kLoaderTurnDegS * dt;
        b.yaw = WrapDeg(b.yaw + std::clamp(diff, -step, step));
        return false;
    }
    if (b.turning) {
        b.turning = false;
        HostCue(b, kCueServoDown);
    }
    const float turnRate = turnInPlace ? 90.f : 360.f;
    b.yaw = WrapDeg(b.yaw + std::clamp(diff, -turnRate * dt, turnRate * dt));
    const float d = Dist2D(b.pos, next);
    const float move = std::min(d, speed * dt);
    if (d > 0.1f) {
        b.pos.X += (next.X - b.pos.X) / d * move;
        b.pos.Y += (next.Y - b.pos.Y) / d * move;
    }
    float gz = 0.f;
    if (JA::Ground(b.pos, 120.f, 250.f, &gz, nullptr)) b.pos.Z = gz;
    else b.pos.Z += (next.Z - b.pos.Z) * std::min(1.f, dt * 4.f);
    return false;
}

void OpenDoors(Bot& b, int64_t now) {
    if (now < b.nextDoorLook) return;
    b.nextDoorLook = now + kDoorLookMs;
    if (g_doorsAt == 0 || now - g_doorsAt > 30000) {
        g_doorsAt = now;
        g_doors.clear();
        for (void* d : R::FindObjectsByClass(L"door_C"))
            if (d && R::IsLive(d) && !R::NameStartsWith(R::NameOf(d), L"Default__"))
                g_doors.emplace_back(d, R::InternalIndexOf(d));
    }
    for (auto& [door, idx] : g_doors) {
        if (!R::IsLiveByIndex(door, idx)) continue;
        FVector at{};
        if (!E::TryGetActorLocation(door, at) || Dist2D(at, b.pos) > kDoorReachCm || std::fabs(at.Z - b.pos.Z) > 250.f)
            continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(door, open) || open) continue;
        const bool ok = ue_wrap::door::CallDoorOpen(door, /*bypass*/ false);   // a locked door stays shut
        UE_LOGI("hyperion_bots: CL4P-TP opens a door (%s)", ok ? "ok" : "refused");
        if (ok && now - b.lastDoorLine > kDoorLineGapMs) {
            b.lastDoorLine = now;
            HostLine(b, kSceneDoor);
        }
        return;
    }
}

void BrainClaptrap(Bot& b, float dt, int64_t now) {
    if (now < b.busyUntil) return;   // the arrival dance
    void* body = BodyOf(b.owner);
    FVector him{};
    ue_wrap::FRotator face{};
    if (!body || !E::TryGetActorLocation(body, him)) {   // its buyer is gone or down: it waits
        b.walking = false;
        SetClip(b, kCIdle);
        return;
    }
    E::TryGetActorRotation(body, face);
    float gz = 0.f;
    FVector himFeet = him;
    if (JA::Ground(him, 50.f, 250.f, &gz, nullptr)) himFeet.Z = gz;
    const float d = Dist2D(b.pos, himFeet);
    if (d > kClapTeleportCm || std::fabs(himFeet.Z - b.pos.Z) > kClapTeleportDz) {
        const FVector back = Fwd(face.Yaw);
        FVector to{himFeet.X - back.X * kClapBehindCm, himFeet.Y - back.Y * kClapBehindCm, himFeet.Z};
        FVector nav = to;
        if (void* ctx = JA::WorldCtx(); ctx && E::ProjectToNav(ctx, to, FVector{200.f, 200.f, 300.f}, &nav)) to = nav;
        HostCue(b, kCueDigi);   // gone from here...
        b.pos = to;
        b.yaw = YawTo(b.pos, himFeet);
        b.nav = Nav{};
        HostCue(b, kCueDigi);   // ...and digistructed beside him
        UE_LOGI("hyperion_bots: CL4P-TP digistructs after its buyer (%.0f m behind)", d / 100.f);
        if (now - b.lastFollowLine > kFollowLineGapMs) {
            b.lastFollowLine = now;
            HostLine(b, kSceneFollow);
        }
        return;
    }
    if (!b.walking && d > kClapFollowCm) b.walking = true;
    if (b.walking && d < kClapStopCm) b.walking = false;
    if (b.walking) {
        const FVector back = Fwd(face.Yaw);
        const FVector goal{himFeet.X - back.X * kClapBehindCm, himFeet.Y - back.Y * kClapBehindCm, himFeet.Z};
        Walk(b, goal, d > kClapRunCm ? kClapRunSpeed : kClapSpeed, dt, now, false);
        SetClip(b, kCMove);
        OpenDoors(b, now);
        return;
    }
    SetClip(b, kCIdle);
    const float diff = WrapDeg(YawTo(b.pos, himFeet) - b.yaw);
    b.yaw = WrapDeg(b.yaw + std::clamp(diff, -180.f * dt, 180.f * dt));
    if (b.nextLine == 0) b.nextLine = now + Roll(kIdleLineMinMs, kIdleLineMaxMs);
    if (now >= b.nextLine) {
        b.nextLine = now + Roll(kIdleLineMinMs, kIdleLineMaxMs);
        HostLine(b, kSceneIdle);
    }
}

void BuildRing(Bot& b) {
    b.ring.clear();
    void* ctx = JA::WorldCtx();
    const float cx = (kBaseX0 + kBaseX1) * 0.5f, cy = (kBaseY0 + kBaseY1) * 0.5f;
    std::vector<FVector> want;
    if (std::hypot(b.pos.X - cx, b.pos.Y - cy) < kNearBaseCm) {
        const float x0 = kBaseX0 - kRingOutCm, x1 = kBaseX1 + kRingOutCm, y0 = kBaseY0 - kRingOutCm,
                    y1 = kBaseY1 + kRingOutCm;
        want = {{x0, y0, kBaseZ}, {cx, y0, kBaseZ}, {x1, y0, kBaseZ}, {x1, cy, kBaseZ},
                {x1, y1, kBaseZ}, {cx, y1, kBaseZ}, {x0, y1, kBaseZ}, {x0, cy, kBaseZ}};
    } else {
        for (int i = 0; i < 8; ++i) {
            const FVector f = Fwd(i * 45.f);
            want.push_back(FVector{b.pos.X + f.X * kPodRingCm, b.pos.Y + f.Y * kPodRingCm, b.pos.Z});
        }
    }
    for (const FVector& w : want) {
        FVector on = w;
        if (ctx && E::ProjectToNav(ctx, w, FVector{400.f, 400.f, 900.f}, &on)) b.ring.push_back(on);
    }
    // start at the waypoint nearest the pod
    size_t best = 0;
    float bestD = 1e30f;
    for (size_t i = 0; i < b.ring.size(); ++i)
        if (const float d = Dist2D(b.ring[i], b.pos); d < bestD) { bestD = d; best = i; }
    b.wp = best;
    UE_LOGI("hyperion_bots: the Loader's patrol has %zu of %zu waypoints on the NavMesh (%s)", b.ring.size(),
            want.size(), want.size() == 8 && std::hypot(b.pos.X - cx, b.pos.Y - cy) < kNearBaseCm ? "the base's perimeter"
                                                                                                   : "a ring round its pod");
}

void BrainLoader(Bot& b, float dt, int64_t now) {
    if (now < b.busyUntil) return;   // unboxing
    if (b.nextBark == 0) b.nextBark = now + Roll(kBarkMinMs, kBarkMaxMs);
    if (b.nextServo == 0) b.nextServo = now + Roll(kServoMinMs, kServoMaxMs);
    if (now >= b.nextBark) {
        b.nextBark = now + Roll(kBarkMinMs, kBarkMaxMs);
        HostCue(b, kCueBark, static_cast<uint8_t>(Roll(0, 3)));
    }
    if (b.ring.size() < 2) {   // nowhere to walk: it stands guard and signals now and then
        if (now >= b.pauseUntil) {
            const bool sig = Roll(1, 100) <= kSignalPct;
            SetClip(b, sig ? kLSignal : kLIdle);
            if (sig) HostCue(b, kCueSignal);
            b.pauseUntil = now + (sig ? kSignalMs : Roll(kPauseMinMs * 3, kPauseMaxMs * 3));
        }
        return;
    }
    if (now < b.pauseUntil) return;
    if (b.clip == kLIdle || b.clip == kLSignal || b.clip == kLUnbox) SetClip(b, kLWalk);
    const bool there = Walk(b, b.ring[b.wp], kLoaderSpeed, dt, now, true);
    if (!b.turning) SetClip(b, kLWalk);
    if (b.clip == kLWalk && now >= b.nextServo) {
        b.nextServo = now + Roll(kServoMinMs, kServoMaxMs);
        HostCue(b, (g_rng() & 1) ? kCueServoUp : kCueServoDown);
    }
    if (there) {
        b.wp = (b.wp + 1) % b.ring.size();
        b.nav = Nav{};
        const bool sig = Roll(1, 100) <= kSignalPct;
        SetClip(b, sig ? kLSignal : kLIdle);
        if (sig) HostCue(b, kCueSignal);
        b.pauseUntil = now + (sig ? kSignalMs : Roll(kPauseMinMs, kPauseMaxMs));
    }
}

void Reveal(Bot& b, int64_t now, bool host) {
    if (b.revealed) return;
    b.revealed = true;
    if (host) {
        FVector at{};
        float yaw = 0.f;
        if (coop::moonshot::ExitPlace(b.id, &at, &yaw)) { b.pos = at; b.yaw = yaw; }
        if (b.item == N::kJackItemLoader) {
            SetClip(b, kLUnbox);
            b.busyUntil = now + static_cast<int64_t>(kLoaderClips[kLUnbox].seconds * 1000.f);
            b.dieAt = now + static_cast<int64_t>(kLoaderLifeMin) * 60000;
            BuildRing(b);
        } else {
            SetClip(b, kCDance);
            b.busyUntil = now + static_cast<int64_t>(kClapClips[kCDance].seconds * 1000.f);
            HostLine(b, kSceneArrive);
        }
    }
    b.target = b.pos;
    b.targetYaw = b.yaw;
    UE_LOGI("hyperion_bots: %s %u steps out at (%.0f, %.0f, %.0f)", ItemName(b.item), b.id, b.pos.X, b.pos.Y, b.pos.Z);
}

void Remove(uint32_t id, bool destroyed) {
    for (auto it = g_bots.begin(); it != g_bots.end(); ++it) {
        if (it->id != id) continue;
        if (it->revealed) coop::moonshot::Digistruct(it->pos);
        JA::Kill(it->copy);
        UE_LOGI("hyperion_bots: %s %u %s", ItemName(it->item), id, destroyed ? "destroyed" : "gone");
        g_bots.erase(it);
        return;
    }
}

void ClearAll(const char* why) {
    if (!g_bots.empty()) UE_LOGI("hyperion_bots: %zu bots gone (%s)", g_bots.size(), why);
    for (Bot& b : g_bots) JA::Kill(b.copy);
    g_bots.clear();
    coop::moonshot::Clear();
}

}  // namespace

void SetSession(N::Session* s) { g_session.store(s, std::memory_order_release); }

uint32_t HostDrop(uint8_t item, uint8_t owner, const FVector& land, float yaw) {
    Bot b;
    b.id = g_nextId++;
    b.item = item;
    b.owner = owner;
    b.t0 = NowMs();
    b.pos = b.land = land;
    b.yaw = b.landYaw = yaw;
    HV::WorldWarm(kSfx);
    coop::moonshot::Begin(b.id, land, yaw, 0);
    Send(DropOf(b, land, yaw));
    g_bots.push_back(b);
    UE_LOGI("hyperion_bots: %s %u for slot %u by Moonshot to (%.0f, %.0f, %.0f)", ItemName(item), b.id,
            static_cast<unsigned>(owner), land.X, land.Y, land.Z);
    return b.id;
}

int CountOwned(uint8_t item, uint8_t owner) {
    int n = 0;
    for (const Bot& b : g_bots)
        if (b.item == item && b.owner == owner) ++n;
    return n;
}

void OnWire(const N::JackShopPayload& p) {
    if (IsHost()) return;   // the host's own bots are its brain's
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(p.yaw)) return;
    if (p.item != N::kJackItemClaptrap && p.item != N::kJackItemLoader) return;
    const FVector at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kJackOpDrop: {
        coop::moonshot::Begin(p.id, at, p.yaw, p.eventMs);
        if (Find(p.id)) return;
        Bot b;
        b.id = p.id;
        b.item = p.item;
        b.owner = p.slot;
        b.t0 = NowMs() - static_cast<int64_t>(p.eventMs);
        b.pos = b.target = b.land = at;
        b.yaw = b.targetYaw = b.landYaw = p.yaw;
        HV::WorldWarm(kSfx);
        g_bots.push_back(b);
        return;
    }
    case N::kJackOpPose: {
        Bot* b = Find(p.id);
        if (!b) {
            Bot nb;
            nb.id = p.id;
            nb.item = p.item;
            nb.owner = p.slot;
            nb.t0 = NowMs() - coop::moonshot::kRevealMs;
            nb.pos = at;
            nb.yaw = p.yaw;
            nb.cueSeqPlayed = p.cueSeq;   // a joiner does not replay the last sound
            g_bots.push_back(nb);
            b = &g_bots.back();
        }
        if (!b->revealed) {
            b->pos = at;
            b->yaw = p.yaw;
            Reveal(*b, NowMs(), false);
        }
        b->target = at;
        b->targetYaw = p.yaw;
        SetClip(*b, p.clip);
        b->cue = p.cue;
        b->cueArg = p.cueArg;
        b->cueSeq = p.cueSeq;
        return;
    }
    case N::kJackOpLine:
        if (const Bot* b = Find(p.id)) PlayLine(*b, p.cue, p.cueArg);
        return;
    case N::kJackOpEnd:
        Remove(p.id, p.result == 1);
        return;
    default:
        return;
    }
}

void Tick() {
    const int64_t now = NowMs();
    const float dt = g_lastTick ? std::clamp(static_cast<float>(now - g_lastTick) / 1000.f, 0.f, 0.1f) : 0.f;
    g_lastTick = now;
    coop::moonshot::Tick();
    if (g_bots.empty()) return;
    if (!JA::WorldCtx()) {
        ClearAll("the world went");
        return;
    }
    const bool host = IsHost();
    std::vector<uint32_t> ended;
    for (Bot& b : g_bots) {
        if (!b.revealed) {
            if (host && now - b.t0 >= coop::moonshot::kRevealMs) Reveal(b, now, true);
            if (!b.revealed) continue;
        }
        if (host) {
            if (b.item == N::kJackItemLoader) BrainLoader(b, dt, now);
            else BrainClaptrap(b, dt, now);
            if (now >= b.nextPose) {
                b.nextPose = now + kPoseEveryMs;
                Send(PoseOf(b, N::kJackOpPose));
            }
            if (b.dieAt != 0 && now >= b.dieAt) ended.push_back(b.id);
        } else {
            const float d = Dist2D(b.pos, b.target);
            if (d > kSnapCm || std::fabs(b.pos.Z - b.target.Z) > kSnapCm) {
                b.pos = b.target;
            } else {
                const float k = std::min(1.f, dt * 8.f);
                b.pos.X += (b.target.X - b.pos.X) * k;
                b.pos.Y += (b.target.Y - b.pos.Y) * k;
                b.pos.Z += (b.target.Z - b.pos.Z) * k;
            }
            b.yaw = WrapDeg(b.yaw + WrapDeg(b.targetYaw - b.yaw) * std::min(1.f, dt * 8.f));
            b.walking = b.clip == kCMove;
            PlayCue(b);
        }
        ShowCopy(b);
        TickSteps(b, now);
    }
    for (uint32_t id : ended) {
        Bot* b = Find(id);
        if (!b) continue;
        if (b->item == N::kJackItemClaptrap) HostLine(*b, kSceneBye);
        N::JackShopPayload p = PoseOf(*b, N::kJackOpEnd);
        p.result = 0;
        Send(p);
        Remove(id, false);
    }
}

void OnDisconnect() {
    // A host whose last client left: the session lives on, and so do its bots.
    if (N::Session* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    ClearAll("the session ended");
    g_doors.clear();
    g_doorsAt = 0;
    for (int& n : g_sceneRows) n = -1;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || g_bots.empty()) return;
    for (const Bot& b : g_bots) {
        const int64_t age = coop::moonshot::AgeMs(b.id);
        if (age >= 0) Send(DropOf(b, b.land, b.landYaw), slot);   // the pod still stands (or falls)
        if (b.revealed) Send(PoseOf(b, N::kJackOpPose), slot);
    }
    UE_LOGI("hyperion_bots: joiner slot %d told of %zu Hyperion bots", slot, g_bots.size());
}

}  // namespace coop::hyperion_bots
