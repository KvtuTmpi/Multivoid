// coop/world/roach_entity.cpp -- see coop/world/roach_entity.h.
//
// Reused (template rule): flight23_entity end to end -- the copy (a SkeletalMeshActor wearing a pak mesh with its own
// skeleton and clip, PlayAnimation / SetPlayRate, collision off, visitor_light, the -90 yaw of the Blender pipeline),
// the game's event state on the copy (votv_lib::SetEvent), the host's ~10 Hz pose stream on StoryEvent with a client's
// led easing, the shrink + eff_waWarp poof end on the host's event clock, the NavMesh walk (engine_nav FindNavPath +
// ProjectToNav, the feet on a floor trace), the out-of-sight spawn search, the bite on the victim's own machine
// (player_hit), the join replay, the world-unload end and the VOTVCOOP_*_TEST start. majin_buu: the base's boxes and
// lobby, prop_food_sync's walk of every food class and his eating (every hand lets go, the host's destroy), the per-save
// day file (atomic_file). scare_fights: the swing judged by reach and facing on the swinger's own peer, a client's blow
// as a VegetaEvent request the host checks, the ki hooks. spill_sync: the host's decal made on every peer. roach_sync:
// the game's own roach count and addRoach.

#include "coop/world/roach_entity.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/creatures/roach_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hand_item.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/local_body.h"
#include "coop/player/player_hit.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/remote_prop.h"
#include "coop/save/save_transfer.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/flight23_entity.h"
#include "coop/world/jack_actors.h"
#include "coop/world/majin_buu.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/spill_sync.h"
#include "coop/world/teto_visit.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_light.h"
#include "coop/world/yamcha_visit.h"

#include "ue_wrap/actors/food.h"
#include "ue_wrap/actors/grime_spill.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_nav.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_physics.h"
#include "ue_wrap/engine/engine_player_verbs.h"
#include "ue_wrap/engine/world_identity.h"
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
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace coop::roach_entity {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace F  = ue_wrap::food;
namespace GS = ue_wrap::grime_spill;
namespace OI = ue_wrap::object_index;

// ---- the assets (roach.pak, mounted at /Game/Mods/VOTVCoop/roach/; Votv_mp\cockroach\build_all.ps1) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/roach/SK_Roach.SK_Roach";
constexpr const wchar_t* kWalkPath = L"/Game/Mods/VOTVCoop/roach/A_Roach_Walk.A_Roach_Walk";
constexpr float kYawOffset = -90.f;          // the Blender pipeline's mesh faces +Y in UE: the actor turns -90
// His mesh at scale 1 in its walk (Votv_mp\cockroach\out\roach_clips.json): 170 cm long, 98 wide, ~85 tall with the
// shell's top; the actor's origin is at his feet, in the middle of his length.
constexpr float kMeshLengthCm = 170.f, kMeshWidthCm = 98.f, kMeshHeightCm = 85.f;
constexpr float kChestAboveFeet = 45.f;      // his middle over his feet (x scale)
constexpr const wchar_t* kPoofFx = L"/Game/particles/eff_waWarp.eff_waWarp";
constexpr float kStrideCmS = 200.f;          // his walk clip at rate 1 carries him this fast (x scale)
constexpr float kRateIdle = 0.12f, kRateEat = 0.7f, kRateBite = 2.6f, kRateMax = 3.5f;

// ---- the door fit (Kam 12-13: "Biggest he can get to be able to fit into the base doors") ----
constexpr float kDoorMarginCm = 20.f;        // his width / height this much under the narrowest door
constexpr float kDoorFallbackW = 100.f, kDoorFallbackH = 210.f;   // no door measured
constexpr float kScaleMin = 0.6f, kScaleMax = 3.0f;
// Kam 12-13 "And him being bigger?": size by his BODY, not his leg span (the body is ~60% of the span wide), so
// the body nearly fills the narrowest door and the legs brush the frame.
constexpr float kBodyOfSpan = 0.6f;

// ---- his sounds: hero_voice world clips beside the paks (LogicMods\multivoid) ----
constexpr const char* kClipName = "roach";
constexpr int kLoopChannel = 20, kShotChannel = 21, kAppearChannel = 22;   // hero_voice's world channels
constexpr float kLoopGain = 0.8f, kLoopRangeCm = 2500.f;
constexpr float kShotGain = 1.2f, kShotRangeCm = 4000.f;
constexpr float kAppearGain = 1.0f;
constexpr int64_t kWalkRepickMs = 6000;      // the walk loop re-picks walk0 (mostly) / walk1 / walk2
enum Loop : uint8_t { kLoopNone = 0, kLoopWalk = 1, kLoopIdle = 2, kLoopEat = 3 };
enum Shot : uint8_t { kShotNone = 0, kShotAppear = 1, kShotBark = 2, kShotAttack = 3, kShotHurt = 4, kShotDeath = 5 };

// ---- the base (majin_buu's boxes and lobby; perfect_cell's map snapshot) ----
struct Pt { float x, y, z; };
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 7200.f},   // the lobby, the corridor (and the floor above)
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 7200.f},    // the signal room
};
constexpr Pt kBaseCentre = {-460.f, 1360.f, 6250.f};
constexpr Pt kLobby = {-500.f, 700.f, 6245.f};
constexpr float kFoodZMin = 6100.f, kFoodZMax = 7100.f;

// ---- the visit (defaults to confirm with Kam) ----
constexpr float kSpeedSeek = 220.f, kSpeedChase = 400.f, kSpeedInside = 200.f, kSpeedLeave = 260.f;
// Kam 12-13 "should be walking around more outside to probe ways in and when a door opens he runs to get in"
constexpr float kSpeedSprint = 650.f;          // an open door: he sprints for it (his walk clip runs faster with it)
constexpr int64_t kProbeMinMs = 3000, kProbeMaxMs = 4800;   // at each entrance: a sniff, a bump, then on (never 5 s+)
constexpr int64_t kStuckMs = 5000;             // walking but not 80 cm further in this long: that way is given up
constexpr int64_t kDoorWatchMs = 150;
constexpr int64_t kRushMaxMs = 9000;
constexpr float kRushInsideCm = 1500.f;        // inside: a door opening this near is rushed through
constexpr float kDoorSideCm = 170.f;           // his stand-off points either side of a door
constexpr float kSpawnMinCm = 2500.f, kSpawnMaxCm = 4000.f;   // from the base's middle, outside it
constexpr int kSpawnTries = 24;
constexpr int64_t kSeekMs = 150000;          // no way in this long: he goes
constexpr int64_t kInsideIdleMs = 60000;     // inside with no food and nobody seen this long: he goes
constexpr int64_t kVisitCapMs = 8 * 60 * 1000;
constexpr float kSeeCm = 2000.f, kSeeDzCm = 400.f;
constexpr int64_t kSeeEveryMs = 300;
constexpr int64_t kLoseMs = 8000;            // a chased player out of sight this long: back to his business
constexpr int64_t kBiteEveryMs = 3200;   // Kam 12-13 "He tried to merk me again": at least ~3 s, and a re-close between
constexpr float kBiteReachCm = 70.f;         // past his half-length (x scale)
constexpr float kBiteDzCm = 200.f;
constexpr float kAssumedMaxHp = 100.f;
constexpr float kEatReachCm = 60.f;          // past his half-length (x scale)
constexpr int64_t kEatMs = 4000;
// Inside the base (Kam 12-13 "he will bite people 2x and then run away to eat food and hide, then come back after
// 40 sec to attack and scavenge again").
constexpr int kBitesBeforeFlee = 2;
constexpr int64_t kHideMs = 40000;          // from the second bite to his return
constexpr int64_t kHideMinMs = 6000;        // at least this long out of sight at his hiding place
constexpr int64_t kHuntGraceMs = 15000;     // back from hiding: he hunts his prey this long before he needs to see them
constexpr int kHideTries = 16;
constexpr int64_t kRepathMs = 700;
constexpr float kTurnDegS = 360.f;
constexpr int64_t kBlockLookMs = 200;
constexpr int64_t kDoorShutMs = 15000;       // the way in was shut: wander this long before trying it again
constexpr float kWanderRingCm = 1700.f;
constexpr int kWanderPoints = 8;
constexpr int64_t kLeaveFadeAtMs = 14000;    // he crawls off this long, then fades
constexpr int64_t kLeaveGoneMs = 1200, kLeaveEndMs = 1600;
constexpr int64_t kDeathGoneMs = 350, kDeathEndMs = 1500;
constexpr float kVoidZ = -50000.f;

// ---- his HP (Kam: "10 crowbar swings' worth") ----
constexpr float kHp = 10.f;
constexpr float kMaxBlow = 10.f;             // a claimed blow is clamped to this
constexpr float kSwingReachCm = 150.f;       // past his half-length (x scale): a crowbar's reach
constexpr float kSwingDzCm = 250.f;
constexpr float kFacingCos = 0.3f;
constexpr int64_t kBlowGapMs = 250;          // one slot's blows at most this often
constexpr float kBodyNearCm = 800.f, kKiBodyNearCm = 6600.f;
constexpr float kBeamHitCm = 80.f;           // a Miku Beam this near his middle (x scale)
constexpr int64_t kBeamEveryMs = 500;

// ---- the mess ----
constexpr float kGrimeEveryCm = 220.f;
constexpr int kGrimeMax = 30;
constexpr const wchar_t* kGrimePaths[] = {L"/Game/objects/grime_poo.grime_poo_C",
                                          L"/Game/objects/grime_dusty.grime_dusty_C"};   // no oil: it is slippery (Kam 12-13 "slipping on air")
constexpr const wchar_t* kBloodPath = L"/Game/objects/grime_blood2.grime_blood2_C";
constexpr const wchar_t* kGorePath = L"/Game/objects/prop_garbageClump_flesh.prop_garbageClump_flesh_C";
constexpr int kGoreChunks = 18;   // Kam 12-13 "more meat piles when he dies" (was 6)
// Kam 12-13 "Green Nasty blood": the game has no green grime class, so his grime_blood2 splats get their decal
// material's own `color` vector (mat_bloodDecal2; the game's red is 0.5, 0, 0) set to a sick insect green.
constexpr ue_wrap::FLinearColor kInsectBlood{0.16f, 0.36f, 0.02f, 1.f};
constexpr float kTintRadiusCm = 700.f;
constexpr int64_t kTintForMs = 8000;
constexpr int kBurstRoaches = 40;

// ---- the rule ----
constexpr int64_t kPollMs = 30000;
constexpr float kDirtRadiusCm = 6000.f;      // spoiled food this near the base's middle counts
constexpr float kWeightSpoiled = 1.f, kWeightRotting = 0.5f, kWeightRoach = 0.2f;
constexpr float kDirtMin = 6.f;              // a cleaner base never gets him
constexpr float kDirtSpan = 30.f;            // the chance a check rises over this much score past kDirtMin...
constexpr float kChanceMin = 0.02f, kChanceMax = 0.25f;   // ...from this to this (each kPollMs check)
constexpr int kDeathLockDays = 10;           // Kam 12-13: killed, he cannot come for 10 game days
constexpr int64_t kTestAfterMs = 20000;
constexpr int64_t kPoseEveryMs = 100;

enum Phase : uint8_t { kPhNone = 0, kPhSeek, kPhChase, kPhInside, kPhLeave, kPhDead, kPhEnded };

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};
float Rand(float a, float b) { return a + (b - a) * static_cast<float>(g_rng() % 10000u) / 10000.f; }

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    uint8_t phase = kPhNone;
    float scale = 1.f;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    float rate = kRateIdle, shownRate = -1.f;
    // his look on every peer (Kam 12-13 "a not-moving animation" / "a hurt animation"): the clip rate eased toward
    // `rate`, a flinch on each hurt shot, and idle life (a breath bob, a sway, a slow look round)
    float easedRate = kRateIdle;
    int64_t flinchAt = 0;
    float idleYaw = 0.f, idleYawWant = 0.f;
    int64_t idleYawNext = 0;
    uint8_t loop = kLoopNone, shownLoop = 0xFF;
    int64_t loopAt = 0;
    uint8_t wantLoop = 0xFF;
    int64_t wantSince = 0;
    // his solid body (Kam 12-13 "Should be a solid object"): a hidden engine cube the size of his body, moved with him
    void* block = nullptr;
    int32_t blockIdx = -1;
    bool blockTried = false;
    uint8_t shot = kShotNone, shotSeq = 0, shownShotSeq = 0;
    bool shotSeqSeen = false;
    bool played = false;
    int64_t lastRateAt = 0, lastPoseAt = 0;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool eventSet = false;
    int64_t endAt = -1;
    float shownShare = 1.f;
    bool poofed = false;
    Pt vel{};
    int64_t cueAt = 0;
};
Copy g_c;
ue_wrap::GcPin g_meshPin, g_animPin;
void* g_anim = nullptr;
int32_t g_animIdx = -1;
bool g_animLoaded = false;

// ---- the host's run of him ----
struct Run {
    float hp = kHp;
    int64_t pathAt = 0;
    Pt pathGoal{};
    std::vector<ue_wrap::FVector> path;
    size_t pathIdx = 1;
    bool havePath = false;
    float speed = 0.f;               // this tick's speed (the clip's rate)
    int64_t nextBlockLook = 0;
    int64_t sideUntil = 0, blockedSince = 0;
    float sideX = 0.f, sideY = 0.f;
    int blockedTries = 0;
    // inside (Kam 12-13): two bites, then off to eat and hide for kHideMs, then back to bite and scavenge
    int bites = 0;
    bool retreat = false;
    bool ateThisRetreat = false;
    int64_t hideUntil = 0, hidePickAt = 0, hideSince = 0;
    Pt hideAt{};
    bool haveHide = false;
    int64_t shutUntil = 0;           // the way in was shut until then
    int wander = -1;
    // the base's doors (listed once a visit): the entrances he patrols, and the doors he watches open
    struct DoorAt {
        void* door = nullptr;
        int32_t idx = -1;
        Pt mid{}, sideA{}, sideB{};   // its middle on the floor, and a stand-off point either side
        bool exterior = false;        // one side in the base, one out: an entrance
        bool open = false;
        float angle = 0.f;            // round the base's middle, for the patrol order
        float halfW = 0.f;            // half its opening's width
        bool thinX = false;           // the way through runs along X (the opening lies along Y)
    };
    std::vector<DoorAt> doors;
    std::vector<int> entrances;       // indices into doors: the real outside doors (an outside point he can reach)
    struct PatrolPt { Pt at; int door = -1; float angle = 0.f; };   // an entrance's outside point, or a ring point
    std::vector<PatrolPt> patrolPts;  // round the base in order
    bool doorsListed = false;
    int patrol = -1;                  // index into patrolPts
    int64_t probeAt = 0, probeEnd = 0;
    int64_t seekCapMs = 0;
    int64_t nextDoorWatch = 0;
    int rush = -1;                    // the door he rushes through, or -1
    Pt rushTo{};
    int64_t rushUntil = 0;
    // the stuck watchdog (any walk): progress since progAt
    Pt progPos{};
    int64_t progAt = 0, lastWalkAt = 0;
    // a player he could not reach is let be for a while
    int ignoreSlot = -1;
    int64_t ignoreUntil = 0;
    float recoilX = 0.f, recoilY = 0.f, recoilLeft = 0.f;
    // two bites anywhere and he breaks off: no chase or bite until noChaseUntil; outside he flees to fleeTo first
    int64_t noChaseUntil = 0, fleeUntil = 0;
    Pt fleeTo{};
    bool fleeing = false;
    bool biteArmed = true;            // a bite needs him to have backed off and closed in again   // a hit's recoil still to cover (cm)
    // in the base only once he has passed an OPEN door's opening (Kam 12-13 "he somehow weaseled himself inside")
    bool inside = false;
    int64_t nearOpenEntranceAt = -100000;
    int64_t wanderPauseUntil = 0;
    int64_t nextSee = 0;
    int preySlot = -1;
    int64_t preySeenAt = 0;
    uint8_t backPhase = kPhSeek;
    int64_t biteAt = 0, biteShowUntil = 0;
    void* food = nullptr;
    int32_t foodIdx = -1;
    int64_t eatUntil = 0;
    std::vector<std::pair<void*, int32_t>> skipped;
    int eaten = 0;
    int64_t insideSince = 0, insideBusyAt = 0;
    Pt lastGrime{};
    bool haveLastGrime = false;
    int grimes = 0;
    Pt leaveGoal{};
    int64_t leaveAt = 0;
    int64_t lastBlow[coop::players::kMaxPeers] = {};
    int64_t beamAt = 0;
};
Run g_r;

// HOST trigger state
int64_t g_nextPoll = 0;
int g_testEnv = -1;
bool g_testDone = true;
int64_t g_worldInAt = 0;
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;
int g_deathDay = -1000, g_lastHalf = -1000;
bool g_daysRead = false;

N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}
int64_t EventMs() { return g_c.active ? NowMs() - g_c.startAt : 0; }

float Dist2D(const Pt& a, const Pt& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
float Dist3D(const Pt& a, const Pt& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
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
bool InBox(const Box& b, const Pt& p) {
    return p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1 && p.z >= b.z0 && p.z <= b.z1;
}
bool InBase(const Pt& p) {
    for (const Box& b : kBaseBoxes)
        if (InBox(b, p)) return true;
    return false;
}
float HalfLength() { return 0.5f * kMeshLengthCm * g_c.scale; }
Pt Middle() { return {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet * g_c.scale}; }
// The distance from `p` to the segment a..b.
float SegDist(const Pt& p, const Pt& a, const Pt& b) {
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const float len2 = dx * dx + dy * dy + dz * dz;
    float t = len2 > 1.f ? ((p.x - a.x) * dx + (p.y - a.y) * dy + (p.z - a.z) * dz) / len2 : 0.f;
    t = std::clamp(t, 0.f, 1.f);
    return Dist3D(p, Pt{a.x + dx * t, a.y + dy * t, a.z + dz * t});
}

// ---- the players (flight23_entity's) ----
struct Target { int slot = -1; bool local = false; void* body = nullptr; Pt at{}; };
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
        float hp = 1.f, mx = 0.f;
        LocalHealth(me, hp, mx);
        if (hp > 0.f) out.push_back(Target{reg.LocalPeerId(), true, me, PlaceOf(me)});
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
void* BodyOf(int slot) {
    for (const Target& t : LivePlayers())
        if (t.slot == slot) return t.body;
    return nullptr;
}

bool BlockLive() { return g_c.block && R::IsLiveByIndex(g_c.block, g_c.blockIdx); }

// What his traces look through: every player's body and his own solid block.
int Ignored(void** out, int cap) {
    int n = coop::players::Registry::Get().LiveBodies(out, cap - 1);
    if (BlockLive()) out[n++] = g_c.block;
    return n;
}

// The ground under `p`: the walkable world floor only (WorldStatic; props, players and his own block ignored),
// traced from `up` over it (his knees by default) -- never from above, so a table, a crate or a prop in his way is
// never a floor he pops up onto (Kam 12-13 "when he hits a surface he teleports on top of the surface").
float KneeCm() { return std::clamp(40.f * g_c.scale, 25.f, 60.f); }
bool GroundZ(const Pt& p, float& z, float up = -1.f, float down = 300.f) {
    if (up < 0.f) up = KneeCm();
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statOnly[] = {0};
    void* ignore[coop::players::kMaxPeers + 1];
    const int nIgnore = Ignored(ignore, coop::players::kMaxPeers + 1);
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector a{p.x, p.y, p.z + up}, b{p.x, p.y, p.z - down};
    if (ue_wrap::trace::LineHitForObjects(ctx, a, b, statOnly, 1, ignore, nIgnore, &h) && h.blocked &&
        h.normal.Z >= 0.7f && std::isfinite(h.point.Z)) {
        z = h.point.Z;
        return true;
    }
    return false;
}

// Something solid between `eye` and `at` (static + dynamic, the players ignored)? `what` gets the class it hit.
bool Blocked(const Pt& eye, const Pt& at, std::wstring* what = nullptr) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statDyn[] = {0, 1};
    void* ignore[coop::players::kMaxPeers + 1];
    const int nIgnore = Ignored(ignore, coop::players::kMaxPeers + 1);
    ue_wrap::trace::Hit h;
    const bool hit = ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{eye.x, eye.y, eye.z},
                                                       ue_wrap::FVector{at.x, at.y, at.z}, statDyn, 2, ignore, nIgnore,
                                                       &h) &&
                     h.blocked;
    // His own floor mess (grime_*) never shuts his way.
    if (hit && h.actor && R::IsLive(h.actor) && R::ClassNameOf(h.actor).rfind(L"grime_", 0) == 0) return false;
    if (hit && what) *what = h.actor && R::IsLive(h.actor) ? R::ClassNameOf(h.actor) : std::wstring(L"?");
    return hit;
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
    void* a = ue_wrap::asset_load::LoadObjectByPath(kWalkPath);
    if (!a || !R::IsLive(a)) {
        UE_LOGW("roach_entity: his walk %ls did not load -- he slides in his rest pose", kWalkPath);
        return;
    }
    g_animPin.Pin(a);
    g_anim = a;
    g_animIdx = R::InternalIndexOf(a);
}

bool PlayWalk() {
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

// His body's box (cm): the shell, not the legs, and a little off the floor so it never scrapes it.
float BodyLenCm() { return 0.7f * kMeshLengthCm * g_c.scale; }
float BodyWideCm() { return 0.8f * kBodyOfSpan * kMeshWidthCm * g_c.scale; }
float BodyTallCm() { return 0.6f * kMeshHeightCm * g_c.scale; }

void DestroyBlock() {
    if (BlockLive()) E::DestroyActor(g_c.block);
    g_c.block = nullptr;
    g_c.blockIdx = -1;
}

// Every peer: his solid body -- a hidden StaticMeshActor wearing the engine's own 1 m cube (simple box collision,
// BlockAll), Movable, kept off the NavMesh, sized to his shell and moved with him. Players are pushed out of it by
// their own movement; props bump off it. His copy keeps no collision of its own.
void SpawnBlock() {
    if (BlockLive() || g_c.blockTried || !ActorLive()) return;
    g_c.blockTried = true;
    static ue_wrap::GcPin s_pin;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(L"/Engine/BasicShapes/Cube.Cube");
    void* cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || R::ClassNameOf(mesh) != L"StaticMesh" || !cls) {
        UE_LOGW("roach_entity: the engine cube did not load -- he stays walk-through");
        return;
    }
    s_pin.Pin(mesh);
    void* b = E::SpawnActor(cls, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 60.f});
    void* comp = b ? E::GetStaticMeshComponent(b) : nullptr;
    if (!b || !comp) {
        if (b) E::DestroyActor(b);
        UE_LOGW("roach_entity: his body block was not made -- he stays walk-through");
        return;
    }
    E::SetComponentMobility(comp, 2);
    E::SetStaticMesh(comp, mesh);
    {   // off the NavMesh: his own body must not cut a hole his path then cannot start from
        static void* s_fn = nullptr;
        if (!s_fn) {
            if (void* c = R::FindClass(L"ActorComponent")) s_fn = R::FindFunction(c, L"SetCanEverAffectNavigation");
        }
        if (s_fn) {
            ue_wrap::ParamFrame f(s_fn);
            if (f.valid() && f.Set<bool>(L"bRelevant", false)) ue_wrap::Call(comp, f);
        }
    }
    E::SetActorHiddenInGame(b, true);
    E::SetActorEnableCollision(b, true);
    g_c.block = b;
    g_c.blockIdx = R::InternalIndexOf(b);
    UE_LOGI("roach_entity: his body is solid: a %.0f x %.0f x %.0f cm block (%p)", BodyLenCm(), BodyWideCm(),
            BodyTallCm(), b);
}

void PlaceBlock(const Pt& feet, float yaw) {
    if (!BlockLive()) return;
    const float share = std::max(g_c.shownShare, 0.02f);
    if (g_c.poofed || share < 0.3f) { DestroyBlock(); return; }   // the body is going: nothing left to bump
    E::SetActorScale3D(g_c.block, ue_wrap::FVector{BodyLenCm() * share / 100.f, BodyWideCm() * share / 100.f,
                                                   BodyTallCm() * share / 100.f});
    E::SetActorLocation(g_c.block, ue_wrap::FVector{feet.x, feet.y, feet.z + 8.f + 0.5f * BodyTallCm() * share});
    E::SetActorRotation(g_c.block, ue_wrap::FRotator{0.f, yaw, 0.f});
}

constexpr int64_t kFlinchMs = 550, kScrabbleMs = 300;
constexpr float kScrabbleRate = 3.f;
bool Idle() { return g_c.rate <= kRateIdle + 0.05f && g_c.phase != kPhDead && g_c.phase != kPhEnded; }

void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    const int64_t now = NowMs();
    const float t = static_cast<float>(now % 600000) / 1000.f;
    float pitch = 0.f, roll = 0.f, dz = 0.f, dyaw = 0.f;
    // a flinch: a jolt (pitch up, a roll) that springs back over ~0.4 s
    if (g_c.flinchAt != 0 && now - g_c.flinchAt < kFlinchMs) {
        const float ft = static_cast<float>(now - g_c.flinchAt) / 1000.f;
        const float env = std::exp(-ft / 0.13f) * std::cos(ft * 24.f);
        pitch += 7.f * env;
        roll += 4.f * env;
        dz += 6.f * g_c.scale * std::max(env, 0.f);
    }
    // idle life: a slow breath bob, a little sway, and every 1-2 s a new few-degree look
    if (Idle()) {
        dz += 1.2f * g_c.scale * (0.5f + 0.5f * std::sin(t * 2.1f));
        roll += 0.8f * std::sin(t * 1.3f);
        pitch += 0.5f * std::sin(t * 0.9f + 1.f);
        if (now >= g_c.idleYawNext) {
            g_c.idleYawNext = now + static_cast<int64_t>(Rand(1000.f, 2000.f));
            g_c.idleYawWant = Rand(-5.f, 5.f);
        }
    } else {
        g_c.idleYawWant = 0.f;
    }
    g_c.idleYaw += (g_c.idleYawWant - g_c.idleYaw) * 0.08f;
    dyaw += g_c.idleYaw;
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + dz});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{pitch, yaw + dyaw + kYawOffset, roll});
    PlaceBlock(feet, yaw);
}

void ApplyScale() {
    if (!ActorLive()) return;
    const float s = std::max(g_c.scale * g_c.shownShare, 0.02f);
    E::SetActorScale3D(g_c.actor, ue_wrap::FVector{s, s, s});
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        g_c.spawnTried = true;
        UE_LOGW("roach_entity: his mesh %ls did not load -- roach.pak is missing; the visit runs unseen", kMeshPath);
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("roach_entity: his copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);   // a crawler you walk through; blows are judged by reach
    LoadAnim();
    g_c.shownLoop = 0xFF;
    g_c.played = false;
    ApplyScale();
    PlaceActor(feet, g_c.yaw);
    // No visitor_light (Kam 12-13 "dont make him glow"): he stays as dark as the room he is in.
    // The game's event state (Kam 12-13 "the game's event music"): the game's own track plays (trackOff false).
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, false, actor);
    SpawnBlock();
    UE_LOGI("roach_entity: his copy stands (%p) at scale %.2f (%.0f cm long, %.0f wide), event state set %d", actor,
            g_c.scale, kMeshLengthCm * g_c.scale, kMeshWidthCm * g_c.scale, g_c.eventSet ? 1 : 0);
}

void StopSounds() {
    HV::WorldStop(kLoopChannel);
    g_c.shownLoop = 0xFF;
}

void BeginLocal(const Pt& feet, uint32_t eventMs, float scale) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    g_c.scale = scale;
    SpawnCopy(feet);
    HV::WorldWarm(kClipName);
    UE_LOGI("roach_entity: the visit began here at %u ms of its clock", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    StopSounds();
    const bool eventCleared = ActorLive() && g_c.eventSet && ue_wrap::votv_lib::SetEvent(false, false, g_c.actor);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    DestroyBlock();
    UE_LOGI("roach_entity: the visit ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    g_c = Copy{};
}

// ---- his sounds (every peer) ----
void TickLoop() {
    const int64_t now = NowMs();
    const uint8_t want = (g_c.phase == kPhDead || g_c.phase == kPhEnded || g_c.poofed) ? kLoopNone : g_c.loop;
    const Pt at = Middle();
    // a loop changes only once the new one has held 400 ms (walk and idle flip at a stop-start; an end is at once)
    if (want != g_c.wantLoop) { g_c.wantLoop = want; g_c.wantSince = now; }
    const bool settled = want == kLoopNone || g_c.shownLoop == 0xFF || now - g_c.wantSince >= 400;
    if (!settled) {
        if (g_c.shownLoop != kLoopNone && g_c.shownLoop != 0xFF) HV::WorldMove(kLoopChannel, at.x, at.y, at.z);
        return;
    }
    if (want != g_c.shownLoop || (want == kLoopWalk && now - g_c.loopAt > kWalkRepickMs)) {
        if (want == kLoopNone) {
            HV::WorldStop(kLoopChannel);
            g_c.shownLoop = want;
            return;
        }
        HV::WorldWarm(kClipName);
        const HV::Event e = want == kLoopWalk ? HV::Event::Walk : want == kLoopIdle ? HV::Event::Idle : HV::Event::Eat;
        int pick = 0;
        if (want == kLoopWalk) {   // walk0 is the main loop; walk1/2 mixed in
            const unsigned r = g_rng() % 10u;
            pick = r < 6 ? 0 : r < 8 ? 1 : 2;
            if (pick >= HV::WorldClipCount(kClipName, e)) pick = 0;
        }
        const int take = HV::WorldPlay(kLoopChannel, kClipName, e, pick, false, at.x, at.y, at.z, kLoopGain, 0);
        if (take < 0) return;   // warming: tried again next tick
        HV::WorldRange(kLoopChannel, kLoopRangeCm);
        g_c.shownLoop = want;
        g_c.loopAt = now;
        return;
    }
    if (want != kLoopNone) HV::WorldMove(kLoopChannel, at.x, at.y, at.z);
}

// Kam 12-13 "didnt hear him Screeeech": the clip warms async, so the appear shot at spawn can find it cold --
// keep trying it for a few seconds until it plays.
int64_t g_appearRetryUntil = 0, g_appearRetryNext = 0;

void PlayShot(uint8_t shot) {
    const Pt at = Middle();
    HV::WorldWarm(kClipName);
    int take = -1;
    switch (shot) {
    case kShotAppear:   // heard by everyone, wherever they are (Kam 12-13)
        take = HV::WorldPlay(kAppearChannel, kClipName, HV::Event::Appear, -1, true, at.x, at.y, at.z, kAppearGain, 0);
        break;
    case kShotBark:
        take = HV::WorldPlay(kShotChannel, kClipName, HV::Event::Bark, -1, false, at.x, at.y, at.z, kShotGain, 0);
        break;
    case kShotAttack:
        take = HV::WorldPlay(kShotChannel, kClipName, HV::Event::Attack, -1, false, at.x, at.y, at.z, kShotGain, 0);
        break;
    case kShotHurt:
        g_c.flinchAt = NowMs();
        take = HV::WorldPlay(kShotChannel, kClipName, HV::Event::WHurt, -1, false, at.x, at.y, at.z, kShotGain, 0);
        break;
    case kShotDeath:
        take = HV::WorldPlay(kShotChannel, kClipName, HV::Event::WDeath, -1, false, at.x, at.y, at.z, kShotGain, 0);
        if (take < 0)   // no roach.death1.wav: a hurt clip stands in
            take = HV::WorldPlay(kShotChannel, kClipName, HV::Event::WHurt, -1, false, at.x, at.y, at.z, kShotGain, 0);
        break;
    default:
        return;
    }
    if (shot == kShotAppear) {
        if (take < 0 && g_appearRetryUntil == 0) g_appearRetryUntil = NowMs() + 6000;
        if (take >= 0) g_appearRetryUntil = 0;
    }
    if (take >= 0 && shot != kShotAppear) HV::WorldRange(kShotChannel, kShotRangeCm);
    UE_LOGI("roach_entity: sound %u %s", static_cast<unsigned>(shot), take >= 0 ? "plays" : "did NOT play (no clip, or not warm)");
}

// The host's one-shot: played here, and its kind and count ride the next pose to every client.
void HostShot(uint8_t shot) {
    g_c.shot = shot;
    ++g_c.shotSeq;
    g_c.shownShotSeq = g_c.shotSeq;
    g_c.lastPoseAt = 0;   // sent at once
    PlayShot(shot);
}

// Every peer, the end (leaving or death): the copy shrinks to nothing on the host's event clock, then a poof.
void TickVanish() {
    if ((g_c.phase != kPhLeave && g_c.phase != kPhDead) || g_c.endAt < 0) return;
    const int64_t in = EventMs() - g_c.endAt;
    const int64_t gone = g_c.phase == kPhDead ? kDeathGoneMs : kLeaveGoneMs;
    float share = 1.f;
    if (in >= gone) share = 0.f;
    else if (in > 0) share = 1.f - Smooth01(static_cast<float>(in) / static_cast<float>(gone));
    if (!ActorLive()) return;
    if (std::fabs(share - g_c.shownShare) > 0.01f || (share <= 0.f && g_c.shownShare > 0.f)) {
        g_c.shownShare = share;
        ApplyScale();

    }
    if (share <= 0.f && !g_c.poofed) {
        g_c.poofed = true;
        E::SetActorHiddenInGame(g_c.actor, true);
        const bool fx = coop::jack_actors::Emit(kPoofFx, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 40.f},
                                                0.6f * g_c.scale);
        UE_LOGI("roach_entity: he is gone (%s), poof %d", g_c.phase == kPhDead ? "dead" : "crawled off", fx ? 1 : 0);
    }
}

void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    if (g_appearRetryUntil != 0) {
        const int64_t now = NowMs();
        if (now > g_appearRetryUntil) g_appearRetryUntil = 0;
        else if (now >= g_appearRetryNext) { g_appearRetryNext = now + 250; PlayShot(kShotAppear); }
    }

    if (!ActorLive() && g_c.actor) {
        UE_LOGW("roach_entity: his copy is gone from the world -- made again once a player stands in one");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
        DestroyBlock();
        g_c.blockTried = false;
    }
    if (!host) {
        const float lead = g_c.cueAt != 0 ? static_cast<float>(std::min<int64_t>(NowMs() - g_c.cueAt, 200)) / 1000.f : 0.f;
        const Pt aim{g_c.target.x + g_c.vel.x * lead, g_c.target.y + g_c.vel.y * lead, g_c.target.z + g_c.vel.z * lead};
        const float d = Dist3D(aim, g_c.pos);
        const float k = d > 1500.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 12.f);
        g_c.pos.x += (aim.x - g_c.pos.x) * k;
        g_c.pos.y += (aim.y - g_c.pos.y) * k;
        g_c.pos.z += (aim.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
        if (g_c.shotSeq != g_c.shownShotSeq) {
            g_c.shownShotSeq = g_c.shotSeq;
            if (g_c.shotSeqSeen) PlayShot(g_c.shot);   // the first cue a joiner sees is history, not news
        }
        g_c.shotSeqSeen = true;
    }
    TickVanish();
    PlaceActor(g_c.pos, g_c.yaw);
    if (!g_c.played && ActorLive()) g_c.played = PlayWalk();
    const int64_t now = NowMs();
    {   // the clip rate eased toward his gait (no snap from walk to idle); a hurt is a fast leg-scrabble
        const float want = g_c.flinchAt != 0 && now - g_c.flinchAt < kScrabbleMs ? kScrabbleRate : g_c.rate;
        const float k = std::min(1.f, static_cast<float>(dtMs) / 1000.f / 0.25f);
        g_c.easedRate += (want - g_c.easedRate) * (want == kScrabbleRate ? 1.f : k);
    }
    if (ActorLive() && now - g_c.lastRateAt >= 100) {
        g_c.lastRateAt = now;
        if (std::fabs(g_c.easedRate - g_c.shownRate) > 0.04f) SetRate(g_c.easedRate);
    }
    TickLoop();
}

// ---- the wire ----
uint8_t PackClip() {
    const int q = std::clamp(static_cast<int>(std::lround(g_c.rate * 16.f)), 0, 63);
    return static_cast<uint8_t>((g_c.loop & 3) | (q << 2));
}

N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventRoach;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = PackClip();
    p.clipSeq = 0;
    p.scene = g_c.shot;
    p.order = g_c.shotSeq;
    p.speaker = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(g_c.scale * 100.f)), 1, 255));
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

// ---- the per-save days file: "<save slot>\t<death day>\t<last half he came>" (majin_buu's shape) ----
std::wstring DaysFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\roach_days.txt";
}
std::vector<std::string> ReadDayLines() {
    std::vector<std::string> lines;
    const std::wstring path = DaysFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}
void LoadDays() {
    g_daysRead = true;
    g_deathDay = -1000;
    g_lastHalf = -1000;
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadDayLines()) {
        if (l.compare(0, key.size(), key) != 0) continue;
        const char* p = l.c_str() + key.size();
        char* e = nullptr;
        g_deathDay = static_cast<int>(std::strtol(p, &e, 10));
        if (e && *e == '\t') g_lastHalf = static_cast<int>(std::strtol(e + 1, nullptr, 10));
    }
    UE_LOGI("roach_entity: this save's record -- died on day %d, last came in half %d", g_deathDay, g_lastHalf);
}
void StoreDays() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = DaysFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadDayLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + std::to_string(g_deathDay) + "\t" + std::to_string(g_lastHalf) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("roach_entity: his days were not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

int ReadDay(int* hourOut) {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d) || ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) {
        if (hourOut) *hourOut = h;
        return d;
    }
    return -1;
}
// The 12 h half a time falls in: day d's day is 2d (06:00-17:59), its night 2d+1 (18:00 to the next 05:59).
int HalfOf(int day, int hour) {
    if (hour < 6) return 2 * (day - 1) + 1;
    return hour < 18 ? 2 * day : 2 * day + 1;
}

// ---- the host's run ----

float TurnToward(float yaw, float want, int64_t dtMs) {
    const float d = std::fmod(want - yaw + 540.f, 360.f) - 180.f;
    const float step = kTurnDegS * static_cast<float>(dtMs) / 1000.f;
    return std::fabs(d) <= step ? want : yaw + (d > 0 ? step : -step);
}

// Does the floor segment a..b cross a CLOSED door's opening (its door line, a little wider than the door)?
bool CrossesClosedDoor(const Pt& a, const Pt& b) {
    for (const Run::DoorAt& d : g_r.doors) {
        if (d.open || !R::IsLiveByIndex(d.door, d.idx)) continue;
        if (std::fabs(a.z - d.mid.z) > 220.f && std::fabs(b.z - d.mid.z) > 220.f) continue;
        const float w = d.halfW + 40.f;
        // the door line p..q, and a 2D segment intersection
        const float px = d.thinX ? d.mid.x : d.mid.x - w, py = d.thinX ? d.mid.y - w : d.mid.y;
        const float qx = d.thinX ? d.mid.x : d.mid.x + w, qy = d.thinX ? d.mid.y + w : d.mid.y;
        auto cross = [](float ox, float oy, float ax, float ay, float bx, float by) {
            return (ax - ox) * (by - oy) - (ay - oy) * (bx - ox);
        };
        const float d1 = cross(px, py, qx, qy, a.x, a.y), d2 = cross(px, py, qx, qy, b.x, b.y);
        const float d3 = cross(a.x, a.y, b.x, b.y, px, py), d4 = cross(a.x, a.y, b.x, b.y, qx, qy);
        if (((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0))) return true;
    }
    return false;
}

bool NavPathFrom(const Pt& start, const Pt& goal, std::vector<ue_wrap::FVector>& out, bool quiet = false) {
    out.clear();
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    std::vector<ue_wrap::FVector> pts;
    const ue_wrap::FVector a{start.x, start.y, start.z}, b{goal.x, goal.y, goal.z};
    bool ok = E::FindNavPath(ctx, a, b, pts);
    if (!ok) {
        const ue_wrap::FVector ext{150.f, 150.f, 300.f};
        ue_wrap::FVector a2 = a, b2 = b;
        const bool pa = E::ProjectToNav(ctx, a, ext, &a2), pb = E::ProjectToNav(ctx, b, ext, &b2);
        if (pa || pb) ok = E::FindNavPath(ctx, a2, b2, pts);
    }
    if (!ok || pts.size() < 2) return false;
    // never a path through a shut door (the NavMesh runs through doors)
    Pt from = start;
    for (size_t i = 1; i < pts.size(); ++i) {
        const Pt to{pts[i].X, pts[i].Y, pts[i].Z};
        if (CrossesClosedDoor(from, to)) {
            static int s_said = 0;
            if (!quiet && s_said < 10) { ++s_said; UE_LOGI("roach_entity: the path to (%.0f, %.0f) runs through a shut door -- refused", goal.x, goal.y); }
            return false;
        }
        from = to;
    }
    out = std::move(pts);
    return true;
}
bool NavPathTo(const Pt& goal, std::vector<ue_wrap::FVector>& out) { return NavPathFrom(g_c.pos, goal, out); }

bool OnNav(const Pt& p, Pt& out, float ext = 600.f) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    ue_wrap::FVector q{};
    if (!E::ProjectToNav(ctx, ue_wrap::FVector{p.x, p.y, p.z}, ue_wrap::FVector{ext, ext, 3000.f}, &q)) return false;
    out = {q.X, q.Y, q.Z};
    return true;
}

enum class Walk { kMoving, kArrived, kBlocked, kNoPath };

// Something solid between his feet at `from` and `to` (feet places), at his knees or at his shell's top?
bool BodyBlocked(const Pt& from, const Pt& to, std::wstring* what) {
    if (CrossesClosedDoor(from, to)) {
        if (what) *what = L"a shut door";
        return true;
    }
    for (const float lift : {KneeCm(), 8.f + 0.9f * BodyTallCm()}) {
        if (Blocked(Pt{from.x, from.y, from.z + lift}, Pt{to.x, to.y, to.z + lift}, what)) return true;
    }
    return false;
}

// HOST: one step toward `goal` at `speed` along the NavMesh (straight on when there is no path and `straight`). A
// solid thing just ahead (a crate, a table, a closed door, a wall the path cuts) is steered round simply (Kam 12-13
// "try to path around simply"): a side-step left or right for kSideMs, then a new path. Shut again and again
// (kBlockedTries within kBlockedWindowMs, or no side free) is kBlocked, and he does not step into it.
constexpr int64_t kSideMs = 700, kBlockedWindowMs = 4000;
constexpr int kBlockedTries = 4;
Walk WalkTo(const Pt& goal, float speed, int64_t dtMs, float arriveCm, bool straight) {
    const int64_t ms = EventMs();
    if (Dist2D(g_c.pos, goal) <= arriveCm && std::fabs(g_c.pos.z - goal.z) < 250.f) return Walk::kArrived;
    // the stuck watchdog (Kam 12-13 "kinda just waits in front of the door"): a walk that has not taken him 80 cm
    // further in kStuckMs is blocked, whatever the traces say -- the caller picks another way
    if (g_r.progAt == 0 || ms - g_r.lastWalkAt > 600 || Dist2D(g_c.pos, g_r.progPos) > 80.f) {
        g_r.progAt = ms;
        g_r.progPos = g_c.pos;
    }
    g_r.lastWalkAt = ms;
    if (ms - g_r.progAt > kStuckMs) {
        g_r.progAt = ms;
        g_r.progPos = g_c.pos;
        static int s_said = 0;
        if (s_said < 12) { ++s_said; UE_LOGI("roach_entity: stuck %lld s short of (%.0f, %.0f) -- he gives that way up",
                                             static_cast<long long>(kStuckMs / 1000), goal.x, goal.y); }
        g_r.sideUntil = 0;
        g_r.pathAt = 0;
        return Walk::kBlocked;
    }
    const float step = speed * static_cast<float>(dtMs) / 1000.f;
    auto settle = [&](float nextZ) {   // his feet on the floor under him, from his knees down (never on a prop)
        float z = 0.f;
        if (GroundZ(g_c.pos, z)) g_c.pos.z = z;
        else g_c.pos.z += (nextZ - g_c.pos.z) * 0.1f;
    };
    // a side-step round what shut his way
    if (ms < g_r.sideUntil) {
        const Pt to{g_c.pos.x + g_r.sideX * (step + 30.f), g_c.pos.y + g_r.sideY * (step + 30.f), g_c.pos.z};
        if (!BodyBlocked(g_c.pos, to, nullptr)) {
            g_c.pos.x += g_r.sideX * step;
            g_c.pos.y += g_r.sideY * step;
            g_c.yaw = TurnToward(g_c.yaw, std::atan2(g_r.sideY, g_r.sideX) * 180.f / 3.14159265f, dtMs);
            g_r.speed = dtMs > 0 ? speed : 0.f;
            settle(g_c.pos.z);
            return Walk::kMoving;
        }
        g_r.sideUntil = 0;   // the side is shut too: think again below
    }
    if (g_r.pathAt == 0 || ms - g_r.pathAt > kRepathMs || Dist2D(goal, g_r.pathGoal) > 200.f) {
        g_r.pathAt = ms;
        g_r.pathGoal = goal;
        g_r.pathIdx = 1;
        g_r.havePath = NavPathTo(goal, g_r.path);
    }
    if (!g_r.havePath && !straight) return Walk::kNoPath;
    Pt next = goal;
    while (g_r.havePath && g_r.pathIdx < g_r.path.size() &&
           Dist2D(g_c.pos, Pt{g_r.path[g_r.pathIdx].X, g_r.path[g_r.pathIdx].Y, 0.f}) < 40.f)
        ++g_r.pathIdx;
    if (g_r.havePath && g_r.pathIdx < g_r.path.size())
        next = {g_r.path[g_r.pathIdx].X, g_r.path[g_r.pathIdx].Y, g_r.path[g_r.pathIdx].Z};
    const float dn = Dist2D(g_c.pos, next);
    if (dn > 0.1f && ms >= g_r.nextBlockLook) {
        g_r.nextBlockLook = ms + kBlockLookMs;
        const float look = std::min(dn, HalfLength() + 50.f);
        const float fx = (next.x - g_c.pos.x) / dn, fy = (next.y - g_c.pos.y) / dn;
        const Pt to{g_c.pos.x + fx * look, g_c.pos.y + fy * look, std::max(g_c.pos.z, next.z)};
        std::wstring what;
        if (BodyBlocked(g_c.pos, to, &what)) {
            g_r.speed = 0.f;
            if (ms - g_r.blockedSince > kBlockedWindowMs) { g_r.blockedSince = ms; g_r.blockedTries = 0; }
            static int s_said = 0;
            if (++g_r.blockedTries >= kBlockedTries) {
                if (s_said < 12) { ++s_said; UE_LOGI("roach_entity: his way is shut ahead (%ls)", what.c_str()); }
                g_r.blockedTries = 0;
                return Walk::kBlocked;
            }
            // a side-step: the nearest free turn off his way, left or right first at random
            const float sign = (g_rng() & 1u) ? 1.f : -1.f;
            const float side = 0.5f * BodyWideCm() + 60.f;
            for (const float deg : {55.f, -55.f, 90.f, -90.f, 125.f, -125.f}) {
                const float a = sign * deg * 3.14159265f / 180.f;
                const float sx = fx * std::cos(a) - fy * std::sin(a), sy = fx * std::sin(a) + fy * std::cos(a);
                const Pt t2{g_c.pos.x + sx * (side + HalfLength() * 0.5f), g_c.pos.y + sy * (side + HalfLength() * 0.5f),
                            g_c.pos.z};
                if (BodyBlocked(g_c.pos, t2, nullptr)) continue;
                g_r.sideX = sx;
                g_r.sideY = sy;
                g_r.sideUntil = ms + kSideMs;
                g_r.pathAt = 0;   // a new path once round it
                if (s_said < 12) { ++s_said; UE_LOGI("roach_entity: %ls in his way -- he steps round it (%.0f deg)",
                                                     what.c_str(), static_cast<double>(sign * deg)); }
                return Walk::kMoving;
            }
            g_r.blockedTries = 0;
            return Walk::kBlocked;
        }
    }
    if (dn > 0.1f) {
        const float m = std::min(dn, step);
        g_c.pos.x += (next.x - g_c.pos.x) * m / dn;
        g_c.pos.y += (next.y - g_c.pos.y) * m / dn;
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, next), dtMs);
    }
    g_r.speed = dtMs > 0 ? std::min(dn, step) * 1000.f / static_cast<float>(dtMs) : 0.f;
    settle(next.z);
    return Walk::kMoving;
}

void ResetPath() { g_r.pathAt = 0; g_r.havePath = false; }

void SetPhase(uint8_t ph, const char* why) {
    if (g_c.phase == ph) return;
    UE_LOGI("roach_entity: phase %u -> %u (%s, %lld ms in)", static_cast<unsigned>(g_c.phase), static_cast<unsigned>(ph),
            why, static_cast<long long>(EventMs()));
    g_c.phase = ph;
    g_c.lastPoseAt = 0;
    g_r.rush = -1;
    ResetPath();
}

// HOST: the nearest living player he can see (within kSeeCm, nothing solid between), or -1.
int SeenPlayer(Target& out) {
    float best = kSeeCm;
    int slot = -1;
    const Pt eye{g_c.pos.x, g_c.pos.y, g_c.pos.z + 50.f * g_c.scale};
    for (const Target& t : LivePlayers()) {
        const float d = Dist2D(t.at, g_c.pos);
        if (d > best || std::fabs(t.at.z - g_c.pos.z) > kSeeDzCm) continue;
        if (Blocked(eye, Pt{t.at.x, t.at.y, t.at.z + 50.f})) continue;
        best = d;
        out = t;
        slot = t.slot;
    }
    return slot;
}

// HOST: his bite on `t`: a light punch for a tenth of its own max health, never a kill, on its own machine.
void Bite(const Target& t) {
    float dx = t.at.x - g_c.pos.x, dy = t.at.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    const ue_wrap::FVector body{dx * 250.f, dy * 250.f, 120.f};
    const ue_wrap::FVector bone{dx * 300.f, dy * 300.f, 150.f};
    const ue_wrap::FVector at{t.at.x, t.at.y, t.at.z};
    bool ok = false;
    float dmg = 0.1f * kAssumedMaxHp;
    if (t.local) {
        float hp = 0.f, mx = 0.f;
        if (LocalHealth(t.body, hp, mx)) dmg = std::max(0.f, std::min(0.1f * mx, hp - 1.f));   // never kills
        ok = dmg > 0.f && E::InvokePunch(t.body, body, bone, L"lowlegs", dmg, at);
    } else {
        N::PlayerHitPayload p{};
        p.verb = N::kPlayerHitVerbPunch;
        p.bone = coop::player_hit::BoneIndex(L"lowlegs");
        p.cue = N::kPlayerHitCueTenthMax;   // the victim's machine takes a tenth of its own max health
        p.damage = dmg;
        p.v0[0] = body.X; p.v0[1] = body.Y; p.v0[2] = body.Z;
        p.v1[0] = bone.X; p.v1[1] = bone.Y; p.v1[2] = bone.Z;
        p.v2[0] = at.X;   p.v2[1] = at.Y;   p.v2[2] = at.Z;
        ok = coop::player_hit::Deliver(static_cast<uint8_t>(t.slot), p);
    }
    UE_LOGI("roach_entity: he bites slot %d (%s) for a tenth of its max health -- %s", t.slot,
            t.local ? "the host" : "a client", ok ? "landed" : "NOT delivered (or 1 HP left)");
}

// ---- the mess (HOST) ----
void* LoadClass(const wchar_t* path) {
    void* c = ue_wrap::asset_load::LoadObjectByPath(path);
    return c && R::IsLive(c) ? c : nullptr;
}

// A decal of `path`'s class flat on the floor at `at`, made here and on every client (spill_sync).
bool DropGrime(const wchar_t* path, const Pt& at, float sizeScale) {
    if (!GS::EnsureResolved()) return false;
    void* cls = LoadClass(path);
    if (!cls || !GS::IsDecalClass(cls)) {
        static int s_said = 0;
        if (s_said++ < 3) UE_LOGW("roach_entity: grime class %ls did not load", path);
        return false;
    }
    float z = at.z;
    GroundZ(at, z, 80.f, 200.f);
    GS::Spill sp;
    sp.className = R::ToString(R::NameOf(cls));   // the class's own name ("grime_poo_C")
    sp.location = ue_wrap::FVector{at.x, at.y, z + 2.f};
    sp.rotation = ue_wrap::FRotator{0.f, 0.f, 0.f};
    const float s = sizeScale * Rand(0.8f, 1.2f);
    sp.scale = ue_wrap::FVector{s, s, s};
    sp.decalRotation = ue_wrap::FRotator{-90.f, Rand(0.f, 360.f), 0.f};   // projected straight down
    sp.process = 100.f;   // as dirty as a decal gets
    sp.type = static_cast<int32_t>(g_rng() % 3u);
    void* d = GS::SpawnSpill(sp);
    if (!d) return false;
    const bool shared = coop::spill_sync::HostShare(d);
    static int s_said = 0;
    if (s_said++ < 6)
        UE_LOGI("roach_entity: grime %ls at (%.0f, %.0f, %.0f)%s", sp.className.c_str(), at.x, at.y, z,
                shared ? ", shared" : ", NOT shared (no session)");
    return true;
}

void TickGrime() {
    if (g_r.grimes >= kGrimeMax || !InBase(g_c.pos)) return;
    if (g_r.haveLastGrime && Dist2D(g_r.lastGrime, g_c.pos) < kGrimeEveryCm) return;
    g_r.lastGrime = g_c.pos;
    g_r.haveLastGrime = true;
    const Pt at{g_c.pos.x + Rand(-30.f, 30.f), g_c.pos.y + Rand(-30.f, 30.f), g_c.pos.z};
    const wchar_t* path = kGrimePaths[g_rng() % (sizeof(kGrimePaths) / sizeof(kGrimePaths[0]))];
    if (DropGrime(path, at, g_c.scale)) ++g_r.grimes;
    else g_r.grimes += 3;   // a class that will not load is not tried every step
}

// ---- his green blood (every peer: the shared splats arrive red on a client, so each peer tints its own) ----
Pt g_tintAt{};
float g_tintRadius = 0.f;
int64_t g_tintUntil = 0, g_tintNext = 0;
void* g_bloodCls = nullptr;
int32_t g_dynmatOff = -2;

bool TintDecal(void* decal) {
    if (g_dynmatOff == -2) {
        void* grimeCls = R::FindClass(L"grime_C");
        g_dynmatOff = grimeCls ? R::FindPropertyOffset(grimeCls, L"dynmat") : -1;
        if (g_dynmatOff < 0) UE_LOGW("roach_entity: grime_C.dynmat not found -- his blood stays red");
    }
    if (g_dynmatOff < 0 || !decal || !R::IsLive(decal)) return false;
    void* mid = *reinterpret_cast<void**>(static_cast<uint8_t*>(decal) + g_dynmatOff);
    if (!mid || !R::IsLive(mid)) return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* c = R::FindClass(L"MaterialInstanceDynamic")) s_fn = R::FindFunction(c, L"SetVectorParameterValue");
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return false;
    f.Set<R::FName>(L"ParameterName", ue_wrap::fname_utils::StringToFName(L"color"));
    f.Set<ue_wrap::FLinearColor>(L"Value", kInsectBlood);
    return ue_wrap::Call(mid, f);
}

void ArmTint(const Pt& at, float radius) {
    g_tintAt = at;
    g_tintRadius = radius;
    g_tintUntil = NowMs() + kTintForMs;
    g_tintNext = 0;
}

void TickTint() {
    const int64_t now = NowMs();
    if (g_tintUntil == 0) return;
    if (now > g_tintUntil) { g_tintUntil = 0; return; }
    if (now < g_tintNext) return;
    g_tintNext = now + 250;
    if (!g_bloodCls || !R::IsLive(g_bloodCls)) g_bloodCls = LoadClass(kBloodPath);
    if (!g_bloodCls) return;
    std::vector<void*> near;
    struct Ctx { std::vector<void*>* out; } ctx{&near};
    OI::ForEachInstance(g_bloodCls, [](void* c, void* obj, int32_t) { static_cast<Ctx*>(c)->out->push_back(obj); }, &ctx);
    int tinted = 0;
    for (void* d : near) {
        const Pt at = PlaceOf(d);
        if (Dist2D(at, g_tintAt) > g_tintRadius || std::fabs(at.z - g_tintAt.z) > 300.f) continue;
        if (TintDecal(d)) ++tinted;
    }
    static int s_said = 0;
    if (tinted > 0 && s_said < 4) { ++s_said; UE_LOGI("roach_entity: %d blood splats tinted insect green", tinted); }
}

// His burst (Kam 12-13): gore clumps that land as the game's gore piles, blood and poo grime, and lots of small roaches.
void Burst() {
    const Pt at = g_c.pos;
    int gore = 0;
    if (void* cls = LoadClass(kGorePath)) {
        for (int i = 0; i < kGoreChunks; ++i) {
            const ue_wrap::FVector from{at.x + Rand(-40.f, 40.f) * g_c.scale, at.y + Rand(-40.f, 40.f) * g_c.scale,
                                        at.z + 60.f + 15.f * static_cast<float>(i)};
            void* b = E::SpawnActor(cls, from, false);
            if (!b) continue;
            ++gore;
            if (void* root = E::RootComponentOf(b); root && E::IsComponentSimulatingPhysics(root)) {
                const float a = Rand(0.f, 6.2831853f), v = Rand(150.f, 350.f);
                E::SetComponentLinearVelocity(root, std::cos(a) * v, std::sin(a) * v, Rand(150.f, 350.f));
            }
        }
    } else {
        UE_LOGW("roach_entity: the gore clump %ls did not load -- only grime marks the burst", kGorePath);
    }
    int marks = 0;
    ArmTint(at, kTintRadiusCm * std::max(g_c.scale, 1.f));
    for (int i = 0; i < 6; ++i) {
        const Pt p{at.x + Rand(-90.f, 90.f) * g_c.scale, at.y + Rand(-90.f, 90.f) * g_c.scale, at.z};
        if (DropGrime(i == 5 ? kGrimePaths[0] : kBloodPath, p, 1.3f * g_c.scale)) ++marks;
    }
    const int roaches = coop::roach_sync::AddRoachesAt(at.x, at.y, at.z + 5.f, kBurstRoaches, 300.f * g_c.scale, 1.f);
    UE_LOGI("roach_entity: he bursts at (%.0f, %.0f, %.0f): %d gore clumps, %d grime marks, %d small roaches", at.x,
            at.y, at.z, gore, marks, roaches);
}

// ---- food (majin_buu's walk) ----
std::vector<void*> g_foodClasses;
uint64_t g_foodClassVersion = ~uint64_t{0};
void CollectFood(std::vector<void*>& out) {
    struct Walk { void* world; std::vector<void*>* out; } walk{ue_wrap::world_identity::CurrentWorld(), &out};
    if (!walk.world) return;
    const uint64_t version = OI::ClassSetVersion();
    if (version != g_foodClassVersion) {
        g_foodClassVersion = version;
        g_foodClasses.clear();
        OI::ForEachClass([](void*, void* cls, void*) { if (F::IsFoodClass(cls)) g_foodClasses.push_back(cls); }, nullptr);
    }
    for (void* cls : g_foodClasses)
        OI::ForEachInstance(
            cls,
            [](void* ctx, void* obj, int32_t) {
                auto* w = static_cast<Walk*>(ctx);
                if (ue_wrap::world_identity::WorldOf(obj) == w->world) w->out->push_back(obj);
            },
            &walk);
}
bool LooseFood(void* f) {
    return f && R::IsLive(f) && !R::NameStartsWith(R::NameOf(f), L"Default__") && !coop::hand_item::IsHandAxisActor(f);
}
bool Edible(void* f) {
    if (!LooseFood(f)) return false;
    for (const auto& s : g_r.skipped)
        if (s.first == f && R::IsLiveByIndex(f, s.second)) return false;
    const Pt p = PlaceOf(f);
    if (!std::isfinite(p.z) || p.z < kFoodZMin || p.z > kFoodZMax) return false;
    for (const Box& b : kBaseBoxes)
        if (p.x >= b.x0 - 60.f && p.x <= b.x1 + 60.f && p.y >= b.y0 - 60.f && p.y <= b.y1 + 60.f) return true;
    return false;
}
bool NearestFood(void*& out) {
    std::vector<void*> all;
    CollectFood(all);
    float best = 1e30f;
    out = nullptr;
    for (void* f : all) {
        if (!Edible(f)) continue;
        const float d = Dist2D(g_c.pos, PlaceOf(f)) + std::fabs(PlaceOf(f).z - g_c.pos.z) * 2.f;
        if (d < best) { best = d; out = f; }
    }
    return out != nullptr;
}
void EatFood(void* f) {
    if (!f || !R::IsLiveByIndex(f, g_r.foodIdx)) return;
    const std::wstring cls = R::ClassNameOf(f);
    coop::remote_prop::ReleaseAnyHandOn(f);
    const bool gone = E::DestroyActor(f);
    ++g_r.eaten;
    UE_LOGI("roach_entity: he eats %ls (%d so far) -- %s", cls.c_str(), g_r.eaten, gone ? "gone" : "the destroy was REFUSED");
}

// The dirt score (HOST): spoiled food near the base, food on its last stage (half), the game's roaches.
struct Dirt { int spoiled = 0, rotting = 0, roaches = -1; float score = 0.f; };
Dirt MeasureDirt() {
    Dirt d;
    std::vector<void*> all;
    CollectFood(all);
    for (void* f : all) {
        if (!LooseFood(f)) continue;
        if (Dist2D(PlaceOf(f), kBaseCentre) > kDirtRadiusCm) continue;
        F::Condition c;
        if (!F::Read(f, c)) continue;
        if (c.spoiled) ++d.spoiled;
        else if (c.freshnessSteps <= 0) ++d.rotting;
    }
    d.roaches = coop::roach_sync::LiveCount();
    d.score = kWeightSpoiled * static_cast<float>(d.spoiled) + kWeightRotting * static_cast<float>(d.rotting) +
              kWeightRoach * static_cast<float>(std::max(d.roaches, 0));
    return d;
}

// ---- the door fit (HOST) ----
float FitScale() {
    float minW = 1e30f, minH = 1e30f;
    int n = 0;
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        const Pt p = PlaceOf(d);
        bool near = false;
        for (const Box& b : kBaseBoxes)
            if (p.x >= b.x0 - 300.f && p.x <= b.x1 + 300.f && p.y >= b.y0 - 300.f && p.y <= b.y1 + 300.f &&
                p.z >= b.z0 - 200.f && p.z <= b.z1)
                near = true;
        if (!near) continue;
        ue_wrap::FVector o{}, ext{};
        if (!E::GetActorBounds(d, false, o, ext)) continue;
        const float w = 2.f * std::max(ext.X, ext.Y), h = 2.f * ext.Z;
        if (w < 60.f || w > 260.f || h < 150.f || h > 360.f) continue;   // not a person's door (a hatch, a gate)
        ++n;
        minW = std::min(minW, w);
        minH = std::min(minH, h);
    }
    if (n == 0) { minW = kDoorFallbackW; minH = kDoorFallbackH; }
    const float s = std::clamp(std::min((minW - kDoorMarginCm) / (kMeshWidthCm * kBodyOfSpan), (minH - kDoorMarginCm) / kMeshHeightCm),
                               kScaleMin, kScaleMax);
    UE_LOGI("roach_entity: base doors measured: %d, narrowest %.0f cm wide, lowest %.0f cm tall%s -> scale %.2f: "
            "%.0f cm long, %.0f wide, %.0f tall (margin %.0f cm); his clearance radius %.0f cm",
            n, minW, minH, n == 0 ? " (none measured: the fallback)" : "", s, kMeshLengthCm * s, kMeshWidthCm * s,
            kMeshHeightCm * s, kDoorMarginCm, 0.5f * kMeshWidthCm * s);
    return s;
}

// ---- the blows (HOST) ----
void Die(int slot);
void HostDamage(int slot, float dmg, const char* why) {
    if (!g_c.active || g_c.phase == kPhDead || g_c.phase == kPhEnded || g_c.phase == kPhNone) return;
    if (!(dmg > 0.f) || !std::isfinite(dmg)) return;
    dmg = std::min(dmg, kMaxBlow);
    g_r.hp -= dmg;
    UE_LOGI("roach_entity: hit by slot %d (%s, %.1f) -- %.1f / %.0f left", slot, why, static_cast<double>(dmg),
            static_cast<double>(std::max(g_r.hp, 0.f)), static_cast<double>(kHp));
    if (g_r.hp <= 0.f) { Die(slot); return; }
    HostShot(kShotHurt);
    // the recoil: ~45 cm away from the one who hit him over 0.15 s (HostRun steps it; poses carry it)
    {
        Pt from = g_c.pos;
        ue_wrap::FVector hl{};
        if (void* b = BodyOf(slot); b && E::TryGetActorLocation(b, hl)) from = {hl.X, hl.Y, hl.Z};
        float dx = g_c.pos.x - from.x, dy = g_c.pos.y - from.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > 1.f) { dx /= len; dy /= len; }
        else { const float a = g_c.yaw * 3.14159265f / 180.f; dx = -std::cos(a); dy = -std::sin(a); }
        g_r.recoilX = dx;
        g_r.recoilY = dy;
        g_r.recoilLeft = Rand(35.f, 55.f);
    }
    // struck while he flees: he scuttles to another hiding place
    if (g_r.retreat && g_c.phase == kPhInside) { g_r.haveHide = false; return; }
    // struck: he turns on the one who hit him (not in the 40 s after he broke off)
    if (g_c.phase != kPhLeave && EventMs() >= g_r.noChaseUntil && slot >= 0 && BodyOf(slot)) {
        if (g_c.phase != kPhChase) g_r.backPhase = g_c.phase;
        g_r.preySlot = slot;
        g_r.preySeenAt = EventMs();
        SetPhase(kPhChase, "struck");
    }
}

void StartEnd(uint8_t phase, const char* why) {
    g_c.phase = phase;
    g_c.endAt = EventMs();
    g_c.lastPoseAt = 0;
    g_c.loop = kLoopNone;
    Send(PoseNow(N::kStoryOpPose));
    UE_LOGI("roach_entity: %s (%lld ms in)", why, static_cast<long long>(g_c.endAt));
}

void Die(int slot) {
    g_c.rate = 0.f;
    HostShot(kShotDeath);
    StartEnd(kPhDead, "he dies");
    Burst();
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day >= 0) {
        g_deathDay = day;
        StoreDays();
    }
    UE_LOGI("roach_entity: killed by slot %d on day %d -- he cannot come again before day %d", slot, day,
            day + kDeathLockDays);
}

void HostEnd(const char* why) {
    g_c.phase = kPhEnded;
    Send(PoseNow(N::kStoryOpEnd));
    EndLocal(why);
    g_r = Run{};
}

// HOST: the base's person-sized doors (FitScale's filter), each with a stand-off point either side across its thin
// axis; the ones with one side in the base and one out are the entrances, put in order round the base.
void ListDoors() {
    if (g_r.doorsListed) return;
    g_r.doorsListed = true;
    ue_wrap::door::EnsureResolved();
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        ue_wrap::FVector o{}, ext{};
        if (!E::GetActorBounds(d, false, o, ext)) continue;
        const float w = 2.f * std::max(ext.X, ext.Y), h = 2.f * ext.Z;
        if (w < 60.f || w > 260.f || h < 150.f || h > 360.f) continue;
        Run::DoorAt a;
        a.door = d;
        a.idx = R::InternalIndexOf(d);
        a.mid = {o.X, o.Y, o.Z - ext.Z};
        bool nearBase = false;
        for (const Box& b : kBaseBoxes)
            if (a.mid.x >= b.x0 - 300.f && a.mid.x <= b.x1 + 300.f && a.mid.y >= b.y0 - 300.f && a.mid.y <= b.y1 + 300.f &&
                a.mid.z >= b.z0 - 200.f && a.mid.z <= b.z1)
                nearBase = true;
        if (!nearBase) continue;
        const bool thinX = ext.X < ext.Y;   // the thin axis is the way through
        const float off = std::clamp(kDoorSideCm + HalfLength(), 250.f, 350.f);   // 2.5-3.5 m out along its normal
        a.sideA = {a.mid.x + (thinX ? off : 0.f), a.mid.y + (thinX ? 0.f : off), a.mid.z + 20.f};
        a.sideB = {a.mid.x - (thinX ? off : 0.f), a.mid.y - (thinX ? 0.f : off), a.mid.z + 20.f};
        const bool navA = OnNav(a.sideA, a.sideA, 120.f), navB = OnNav(a.sideB, a.sideB, 120.f);
        a.exterior = InBase(a.sideA) != InBase(a.sideB) && (InBase(a.sideA) ? navB : navA);
        if (a.exterior && InBase(a.sideA)) std::swap(a.sideA, a.sideB);   // sideA outside, sideB in
        ue_wrap::door::TryReadOpenIntent(d, a.open);
        a.angle = std::atan2(a.mid.y - kBaseCentre.y, a.mid.x - kBaseCentre.x);
        a.halfW = std::max(ext.X, ext.Y);
        a.thinX = thinX;
        g_r.doors.push_back(a);
    }
    // the real entrances: an outside point he can reach from where he stands, hop by hop over reachable outside
    // points, never through a shut door (Kam 12-13 "Still camping": interior and upper doors passed the box test)
    std::vector<Run::PatrolPt> cand;
    for (int i = 0; i < static_cast<int>(g_r.doors.size()); ++i)
        if (g_r.doors[i].exterior) {
            const Pt& a = g_r.doors[i].sideA;
            cand.push_back({a, i, std::atan2(a.y - kBaseCentre.y, a.x - kBaseCentre.x)});
        }
    for (int k = 0; k < kWanderPoints; ++k) {
        const float a = 6.2831853f * static_cast<float>(k) / kWanderPoints;
        Pt p{kBaseCentre.x + std::cos(a) * kWanderRingCm, kBaseCentre.y + std::sin(a) * kWanderRingCm, kBaseCentre.z};
        if (!OnNav(p, p) || InBase(p)) continue;
        cand.push_back({p, -1, std::atan2(p.y - kBaseCentre.y, p.x - kBaseCentre.x)});
    }
    std::vector<Pt> reached{g_c.pos};
    std::vector<bool> ok(cand.size(), false);
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t c = 0; c < cand.size(); ++c) {
            if (ok[c]) continue;
            std::vector<const Pt*> from;
            for (const Pt& r : reached) from.push_back(&r);
            std::sort(from.begin(), from.end(), [&](const Pt* x, const Pt* y) {
                return Dist2D(*x, cand[c].at) < Dist2D(*y, cand[c].at);
            });
            if (from.size() > 3) from.resize(3);
            for (const Pt* f : from) {
                std::vector<ue_wrap::FVector> path;
                if (NavPathFrom(*f, cand[c].at, path, true)) { ok[c] = true; break; }
            }
            if (ok[c]) { reached.push_back(cand[c].at); grew = true; }
        }
    }
    int ring = 0;
    for (size_t c = 0; c < cand.size(); ++c) {
        if (cand[c].door >= 0) {
            Run::DoorAt& d = g_r.doors[cand[c].door];
            UE_LOGI("roach_entity:   door at (%.0f, %.0f, %.0f): outside point (%.0f, %.0f) %s", d.mid.x, d.mid.y, d.mid.z,
                    d.sideA.x, d.sideA.y, ok[c] ? "REACHABLE -- an entrance" : "not reachable -- dropped");
            if (!ok[c]) { d.exterior = false; continue; }
            g_r.entrances.push_back(cand[c].door);
        } else {
            if (!ok[c]) continue;
            ++ring;
        }
        g_r.patrolPts.push_back(cand[c]);
    }
    std::sort(g_r.patrolPts.begin(), g_r.patrolPts.end(),
              [](const Run::PatrolPt& a, const Run::PatrolPt& b) { return a.angle < b.angle; });
    // his leave timer: at least two full loops (walk + probes), never under kSeekMs
    float loopCm = 0.f;
    const size_t np = g_r.patrolPts.size();
    for (size_t i = 0; i < np; ++i) loopCm += Dist2D(g_r.patrolPts[i].at, g_r.patrolPts[(i + 1) % np].at);
    const int64_t loopMs = static_cast<int64_t>(loopCm / kSpeedSeek * 1000.f) +
                           static_cast<int64_t>(g_r.entrances.size()) * kProbeMaxMs + static_cast<int64_t>(ring) * 1500;
    g_r.seekCapMs = std::max<int64_t>(kSeekMs, 2 * loopMs + 20000);
    UE_LOGI("roach_entity: %zu base doors, %zu reachable entrances, %d ring points; a patrol loop is ~%lld s, he gives "
            "up after %lld s", g_r.doors.size(), g_r.entrances.size(), ring, static_cast<long long>(loopMs / 1000),
            static_cast<long long>(g_r.seekCapMs / 1000));
}

// HOST: every kDoorWatchMs, each door's open state; an opening (or an open entrance while he is outside) starts a
// sprint through it -- outside to its inside, inside (a door near him) to its far side when that is in the base.
void WatchDoors(int64_t ms) {
    if (ms < g_r.nextDoorWatch) return;
    g_r.nextDoorWatch = ms + kDoorWatchMs;
    const bool outside = g_c.phase == kPhSeek;
    const bool inside = g_c.phase == kPhInside && g_r.eatUntil == 0 && !(g_r.retreat && g_r.hideSince != 0);
    for (int i = 0; i < static_cast<int>(g_r.doors.size()); ++i) {
        Run::DoorAt& d = g_r.doors[i];
        if (!R::IsLiveByIndex(d.door, d.idx)) continue;
        bool open = d.open;
        if (!ue_wrap::door::TryReadOpenIntent(d.door, open)) continue;
        const bool opened = open && !d.open;
        if (open != d.open) {
            d.open = open;
            static int s_said = 0;
            if (s_said < 40) { ++s_said; UE_LOGI("roach_entity: door at (%.0f, %.0f)%s %s", d.mid.x, d.mid.y,
                                                 d.exterior ? " (entrance)" : "", open ? "OPENS" : "closes"); }
        }
        if (open && d.exterior && Dist2D(d.mid, g_c.pos) < HalfLength() + d.halfW + 120.f) g_r.nearOpenEntranceAt = ms;
        if (g_r.rush >= 0 || !open) continue;
        if (outside && d.exterior) {
            g_r.rush = i;
            g_r.rushTo = d.sideB;
        } else if (inside && opened && Dist2D(d.mid, g_c.pos) < kRushInsideCm) {
            const Pt far = Dist2D(d.sideA, g_c.pos) > Dist2D(d.sideB, g_c.pos) ? d.sideA : d.sideB;
            if (!InBase(far)) continue;
            g_r.rush = i;
            g_r.rushTo = far;
        } else {
            continue;
        }
        g_r.rushUntil = ms + kRushMaxMs;
        g_r.sideUntil = 0;
        ResetPath();
        UE_LOGI("roach_entity: an open door at (%.0f, %.0f) -- he SPRINTS for it (%.0f m off)", d.mid.x, d.mid.y,
                static_cast<double>(Dist2D(d.mid, g_c.pos) / 100.f));
    }
}

// HOST: one step of a door rush; true while it goes on.
bool TickRush(int64_t ms, int64_t dtMs) {
    if (g_r.rush < 0) return false;
    const Walk w = WalkTo(g_r.rushTo, kSpeedSprint, dtMs, 90.f, true);
    if (w == Walk::kMoving && ms < g_r.rushUntil) return true;
    if (w == Walk::kArrived && g_r.doors[g_r.rush].exterior && InBase(g_c.pos)) g_r.nearOpenEntranceAt = ms;
    UE_LOGI("roach_entity: his door rush ends (%s)", w == Walk::kArrived ? "through" : ms >= g_r.rushUntil ? "too long" : "shut");
    g_r.rush = -1;
    ResetPath();
    return false;
}

// HOST: the patrol outside -- entrance to entrance round the base, a few seconds' probe at each (a sniff, a bump at
// the door, a sniff), never longer than kProbeMaxMs at one. No entrance known: the old ring of NavMesh points.
void TickPatrol(int64_t ms, int64_t dtMs) {
    const int n = static_cast<int>(g_r.patrolPts.size());
    if (n == 0) { g_c.loop = kLoopIdle; return; }   // nowhere reachable: he waits out his timer, then leaves
    auto next = [&](const char* why) {
        g_r.patrol = (g_r.patrol + 1) % n;
        g_r.probeAt = 0;
        ResetPath();
        const Run::PatrolPt& p = g_r.patrolPts[g_r.patrol];
        UE_LOGI("roach_entity: patrol -> %s %d/%d at (%.0f, %.0f) (%s)", p.door >= 0 ? "entrance" : "ring point",
                g_r.patrol + 1, n, p.at.x, p.at.y, why);
    };
    if (g_r.patrol < 0) {   // the nearest point first
        float best = 1e30f;
        for (int i = 0; i < n; ++i) {
            const float dd = Dist2D(g_r.patrolPts[i].at, g_c.pos);
            if (dd < best) { best = dd; g_r.patrol = i - 1; }
        }
        g_r.patrol = (g_r.patrol + n) % n;
        next("the nearest");
    }
    const Run::PatrolPt& pp = g_r.patrolPts[g_r.patrol];
    if (g_r.probeAt == 0) {
        const Walk w = WalkTo(pp.at, kSpeedSeek, dtMs, 110.f, false);
        if (w == Walk::kArrived) {
            g_r.probeAt = ms;
            g_r.probeEnd = ms + (pp.door >= 0 ? static_cast<int64_t>(Rand(static_cast<float>(kProbeMinMs),
                                                                          static_cast<float>(kProbeMaxMs)))
                                              : static_cast<int64_t>(Rand(600.f, 1500.f)));
        } else if (w != Walk::kMoving) {
            next(w == Walk::kNoPath ? "no path to the last one" : "the last one was out of reach");
        }
        return;
    }
    if (pp.door < 0) {   // a ring point: a look round, then on
        g_c.loop = kLoopIdle;
        if (ms >= g_r.probeEnd) next("looked round");
        return;
    }
    const Run::DoorAt& d = g_r.doors[pp.door];
    // the probe: sniff (face the door), bump (a lunge at it), sniff, then on
    const int64_t t = ms - g_r.probeAt;
    if (t < 1200 || (t >= 2600 && ms < g_r.probeEnd)) {
        g_c.loop = kLoopIdle;
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, d.mid), dtMs);
    } else if (t < 2600) {
        // the bump stops short of the door line: a lunge at it, never into it
        const float dd = std::max(Dist2D(d.sideA, d.mid), 1.f), keep = std::min(HalfLength() + 40.f, dd);
        const Pt at{d.mid.x + (d.sideA.x - d.mid.x) * keep / dd, d.mid.y + (d.sideA.y - d.mid.y) * keep / dd, d.sideA.z};
        WalkTo(at, kSpeedSeek * 0.6f, dtMs, 30.f, true);
    } else {
        next("probed");
    }
}

// HOST: a hiding place inside the base -- a NavMesh point as far from every player as he can find, out of their
// sight when it can be (a far room or a corner).
bool PickHide(Pt& out) {
    const std::vector<Target> players = LivePlayers();
    float best = -1.f;
    for (int i = 0; i < kHideTries; ++i) {
        const Box& b = kBaseBoxes[g_rng() % (sizeof(kBaseBoxes) / sizeof(kBaseBoxes[0]))];
        Pt p{Rand(b.x0 + 80.f, b.x1 - 80.f), Rand(b.y0 + 80.f, b.y1 - 80.f), g_c.pos.z};
        if (!OnNav(p, p, 300.f) || !InBase(p)) continue;
        float near = 1e9f;
        bool seen = false;
        for (const Target& t : players) {
            near = std::min(near, Dist2D(t.at, p));
            if (!seen && !Blocked(Pt{t.at.x, t.at.y, t.at.z + 60.f}, Pt{p.x, p.y, p.z + 40.f})) seen = true;
        }
        const float score = near + (seen ? 0.f : 3000.f);
        if (score > best) { best = score; out = p; }
    }
    return best >= 0.f;
}

// HOST: two bites outside -- he runs 15-25 m off, away from the player, then back to his patrol; no chase for 40 s.
void StartFleeOut(const Pt& from) {
    g_r.bites = 0;
    g_r.noChaseUntil = EventMs() + kHideMs;
    float dx = g_c.pos.x - from.x, dy = g_c.pos.y - from.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    Pt best = g_c.pos;
    bool have = false;
    for (int i = 0; i < 10 && !have; ++i) {   // straight away first, then fanned out
        const float a = (i == 0 ? 0.f : Rand(-1.2f, 1.2f));
        const float r = Rand(1500.f, 2500.f);
        const float fx = dx * std::cos(a) - dy * std::sin(a), fy = dx * std::sin(a) + dy * std::cos(a);
        Pt p{g_c.pos.x + fx * r, g_c.pos.y + fy * r, g_c.pos.z};
        if (!OnNav(p, p, 400.f) || InBase(p)) continue;
        std::vector<ue_wrap::FVector> path;
        if (!NavPathTo(p, path)) continue;
        best = p;
        have = true;
    }
    g_r.fleeing = have;
    g_r.fleeTo = best;
    g_r.fleeUntil = EventMs() + 12000;
    g_r.patrol = -1;
    SetPhase(kPhSeek, "two bites outside");
    UE_LOGI("roach_entity: two bites -- he flees %s to (%.0f, %.0f), no chase for %lld s", have ? "off" : "(nowhere found)",
            best.x, best.y, static_cast<long long>(kHideMs / 1000));
}

void StartRetreat(const char* why) {
    g_r.bites = 0;
    g_r.noChaseUntil = EventMs() + kHideMs;
    g_r.retreat = true;
    g_r.ateThisRetreat = false;
    g_r.haveHide = false;
    g_r.hidePickAt = 0;
    g_r.hideUntil = EventMs() + kHideMs;
    g_r.food = nullptr;
    g_r.eatUntil = 0;
    g_r.insideBusyAt = EventMs();
    SetPhase(kPhInside, why);
    UE_LOGI("roach_entity: %s -- he runs off to eat and hide for %lld s", why, static_cast<long long>(kHideMs / 1000));
}

// HOST: back from hiding (or nothing left to eat): he hunts the nearest player, seen or not, for kHuntGraceMs.
bool StartHunt(const char* why) {
    if (EventMs() < g_r.noChaseUntil) return false;
    float best = 1e30f;
    int slot = -1;
    for (const Target& t : LivePlayers()) {
        if (!InBase(t.at)) continue;
        if (t.slot == g_r.ignoreSlot && EventMs() < g_r.ignoreUntil) continue;
        const float d = Dist2D(t.at, g_c.pos);
        if (d < best) { best = d; slot = t.slot; }
    }
    if (slot < 0) return false;
    g_r.backPhase = kPhInside;
    g_r.preySlot = slot;
    g_r.preySeenAt = EventMs() + kHuntGraceMs;
    HostShot(kShotBark);
    SetPhase(kPhChase, why);
    UE_LOGI("roach_entity: %s -- he hunts slot %d (%.0f m off)", why, slot, static_cast<double>(best / 100.f));
    return true;
}

void StartLeave(const char* why) {
    if (g_c.phase == kPhLeave || g_c.phase == kPhDead) return;
    // away from the base's middle, through where he stands
    float dx = g_c.pos.x - kBaseCentre.x, dy = g_c.pos.y - kBaseCentre.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    Pt goal{kBaseCentre.x + dx * 5000.f, kBaseCentre.y + dy * 5000.f, g_c.pos.z};
    Pt onNav{};
    if (OnNav(goal, onNav, 1500.f)) goal = onNav;
    g_r.leaveGoal = goal;
    g_r.leaveAt = EventMs();
    SetPhase(kPhLeave, why);
    UE_LOGI("roach_entity: he crawls off (%s)", why);
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    g_r.speed = 0.f;
    if (g_c.phase == kPhDead) {
        if (ms - g_c.endAt >= kDeathEndMs) HostEnd("his body is gone");
        return;
    }
    if (g_c.phase == kPhLeave && g_c.endAt >= 0) {
        if (ms - g_c.endAt >= kLeaveEndMs) HostEnd("he crawled off");
        return;
    }
    if (g_r.recoilLeft > 0.f && dtMs > 0) {
        const float step = std::min(g_r.recoilLeft, 300.f * static_cast<float>(dtMs) / 1000.f);   // ~0.15 s
        const Pt to{g_c.pos.x + g_r.recoilX * step, g_c.pos.y + g_r.recoilY * step, g_c.pos.z};
        if (BodyBlocked(g_c.pos, Pt{to.x + g_r.recoilX * HalfLength(), to.y + g_r.recoilY * HalfLength(), to.z}, nullptr)) {
            g_r.recoilLeft = 0.f;
        } else {
            g_c.pos = to;
            g_r.recoilLeft -= step;
            float z = 0.f;
            if (GroundZ(g_c.pos, z)) g_c.pos.z = z;
        }
    }
    if (!std::isfinite(g_c.pos.z) || g_c.pos.z < kVoidZ) { StartEnd(kPhLeave, "he fell out of the world"); return; }
    if (coop::perfect_cell::Active() || coop::majin_buu::Active()) { StartLeave("a bigger story came"); }
    if (ms >= kVisitCapMs && g_c.phase != kPhLeave) StartLeave("his time is up");

    // sight: a player he sees is barked at and chased (not while leaving)
    if (g_c.phase != kPhLeave && !g_r.retreat && ms >= g_r.noChaseUntil && ms >= g_r.nextSee) {
        g_r.nextSee = ms + kSeeEveryMs;
        Target t;
        const int seen = SeenPlayer(t);
        if (seen >= 0 && seen == g_r.ignoreSlot && ms < g_r.ignoreUntil) {
            // he could not reach this one a moment ago: let be
        } else if (seen >= 0) {
            if (g_c.phase != kPhChase) {
                g_r.backPhase = g_c.phase;
                g_r.preySlot = seen;
                HostShot(kShotBark);
                SetPhase(kPhChase, "he sees a player");
                UE_LOGI("roach_entity: he sees slot %d -- the chase", seen);
            }
            if (seen == g_r.preySlot) g_r.preySeenAt = ms;
        }
    }

    ListDoors();
    WatchDoors(ms);
    if (!g_r.inside && g_c.phase != kPhLeave && InBase(g_c.pos) && ms - g_r.nearOpenEntranceAt < 4000) {
        g_r.inside = true;
        UE_LOGI("roach_entity: he is in through an open entrance");
    }
    g_c.loop = kLoopWalk;
    switch (g_c.phase) {
    case kPhSeek: {
        if (!g_r.inside && InBase(g_c.pos) && ms - g_r.nearOpenEntranceAt < 4000) g_r.inside = true;
        if (g_r.inside) {
            g_r.insideSince = ms;
            g_r.insideBusyAt = ms;
            SetPhase(kPhInside, "he got in");
            break;
        }
        ListDoors();
        if (g_r.fleeing) {
            const Walk w = WalkTo(g_r.fleeTo, kSpeedChase, dtMs, 150.f, false);
            if (w == Walk::kMoving && ms < g_r.fleeUntil) break;
            g_r.fleeing = false;
            UE_LOGI("roach_entity: his flee ends (%s) -- back to the patrol", w == Walk::kArrived ? "far enough" : "cut short");
        }
        if (ms >= g_r.seekCapMs) { StartLeave("no way in after his patrols"); break; }
        if (TickRush(ms, dtMs)) break;
        TickPatrol(ms, dtMs);
        break;
    }
    case kPhChase: {
        Target prey;
        bool have = false;
        for (const Target& t : LivePlayers())
            if (t.slot == g_r.preySlot) { prey = t; have = true; }
        if (!have || ms - g_r.preySeenAt > kLoseMs) {
            const bool inside = g_r.inside;
            SetPhase(inside ? static_cast<uint8_t>(kPhInside) : static_cast<uint8_t>(kPhSeek),
                     have ? "he lost sight of his prey" : "his prey is gone");
            if (g_c.phase == kPhInside) g_r.insideBusyAt = ms;
            break;
        }
        Pt feet = prey.at;
        float fz = 0.f;
        if (GroundZ(prey.at, fz)) feet.z = fz;
        else feet.z -= 90.f;
        const float reach = HalfLength() + kBiteReachCm;
        if (Dist2D(g_c.pos, feet) > reach + 40.f) g_r.biteArmed = true;
        if (g_r.recoilLeft > 0.f) break;   // backing off from a bite
        if (Dist2D(g_c.pos, feet) <= reach && std::fabs(g_c.pos.z - feet.z) <= kBiteDzCm) {
            g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, feet), dtMs);
            g_c.loop = kLoopIdle;
            if (g_r.biteArmed && ms - g_r.biteAt >= kBiteEveryMs) {
                g_r.biteAt = ms;
                g_r.biteShowUntil = ms + 400;
                g_r.biteArmed = false;
                HostShot(kShotAttack);
                Bite(prey);
                ++g_r.bites;
                UE_LOGI("roach_entity: bite %d of %d (%s)", g_r.bites, kBitesBeforeFlee, g_r.inside ? "inside" : "outside");
                if (g_r.bites >= kBitesBeforeFlee) {
                    if (g_r.inside) StartRetreat("two bites");
                    else StartFleeOut(prey.at);
                    break;
                }
                // he backs off after a bite, and must close in again before the next
                float dx = g_c.pos.x - feet.x, dy = g_c.pos.y - feet.y;
                const float len = std::max(std::sqrt(dx * dx + dy * dy), 1.f);
                g_r.recoilX = dx / len;
                g_r.recoilY = dy / len;
                g_r.recoilLeft = 90.f;
            }
            break;
        }
        if (WalkTo(feet, kSpeedChase, dtMs, reach * 0.8f, true) == Walk::kBlocked) {
            // he cannot reach them (a shut door, a wall): let them be a while and go about his business
            g_r.ignoreSlot = g_r.preySlot;
            g_r.ignoreUntil = ms + 12000;
            const bool inside = g_r.inside;
            SetPhase(inside ? static_cast<uint8_t>(kPhInside) : static_cast<uint8_t>(kPhSeek), "his prey is out of reach");
            g_r.insideBusyAt = ms;
        }
        break;
    }
    case kPhInside: {
        TickGrime();
        if (TickRush(ms, dtMs)) break;   // a door that opened near him: through it
        const float insideSpeed = g_r.retreat ? kSpeedChase : kSpeedInside;
        if (g_r.retreat) g_r.insideBusyAt = ms;
        // fleeing: food first (once), then his hiding place until kHideMs from the second bite
        if (g_r.retreat && !g_r.ateThisRetreat && !g_r.food) {
            void* f = nullptr;
            if (NearestFood(f)) {
                g_r.food = f;
                g_r.foodIdx = R::InternalIndexOf(f);
                ResetPath();
                UE_LOGI("roach_entity: he flees to %ls to eat", R::ClassNameOf(f).c_str());
            }
        }
        if (g_r.retreat && (g_r.ateThisRetreat || !g_r.food)) {
            if (!g_r.ateThisRetreat) {
                g_r.ateThisRetreat = true;
                g_r.food = nullptr;
                UE_LOGI("roach_entity: no food to grab -- he goes straight to hide");
            }
            if (!g_r.haveHide && ms >= g_r.hidePickAt) {
                g_r.hidePickAt = ms + 1500;
                g_r.haveHide = PickHide(g_r.hideAt);
                ResetPath();
                if (g_r.haveHide)
                    UE_LOGI("roach_entity: he hides at (%.0f, %.0f, %.0f)", g_r.hideAt.x, g_r.hideAt.y, g_r.hideAt.z);
            }
            bool there = !g_r.haveHide;
            if (g_r.haveHide) {
                const Walk w = WalkTo(g_r.hideAt, kSpeedChase, dtMs, 100.f, false);
                there = w == Walk::kArrived;
                if (w == Walk::kNoPath || w == Walk::kBlocked) { g_r.haveHide = false; there = false; }
            }
            if (there) {
                g_c.loop = kLoopIdle;
                if (g_r.hideSince == 0) g_r.hideSince = ms;
                // a player found him: off to another spot
                Target t;
                if (ms >= g_r.nextSee) {
                    g_r.nextSee = ms + kSeeEveryMs;
                    if (SeenPlayer(t) >= 0 && Dist2D(t.at, g_c.pos) < 800.f) { g_r.haveHide = false; g_r.hideSince = 0; }
                }
            }
            if (ms >= g_r.hideUntil && g_r.hideSince != 0 && ms - g_r.hideSince >= kHideMinMs) {
                g_r.retreat = false;
                g_r.hideSince = 0;
                g_r.haveHide = false;
                if (!StartHunt("40 s are up")) UE_LOGI("roach_entity: 40 s are up -- nobody inside, he scavenges");
            }
            break;
        }
        if (g_r.food) {
            if (!R::IsLiveByIndex(g_r.food, g_r.foodIdx) || !Edible(g_r.food)) { g_r.food = nullptr; break; }
            const Pt fp = PlaceOf(g_r.food);
            if (g_r.eatUntil > 0) {
                g_c.loop = kLoopEat;
                g_r.insideBusyAt = ms;
                if (ms >= g_r.eatUntil) {
                    EatFood(g_r.food);
                    g_r.food = nullptr;
                    g_r.eatUntil = 0;
                    if (g_r.retreat) g_r.ateThisRetreat = true;
                }
                break;
            }
            const Walk w = WalkTo(fp, insideSpeed, dtMs, HalfLength() + kEatReachCm, false);
            if (w == Walk::kArrived) {
                g_c.yaw = YawTo(g_c.pos, fp);
                g_r.eatUntil = ms + kEatMs;
            } else if (w != Walk::kMoving) {
                if (g_r.skipped.size() < 64) g_r.skipped.push_back({g_r.food, g_r.foodIdx});
                g_r.food = nullptr;
                if (g_r.retreat) g_r.ateThisRetreat = true;   // out of reach: straight to hide
            }
            break;
        }
        void* f = nullptr;
        if (NearestFood(f)) {
            g_r.food = f;
            g_r.foodIdx = R::InternalIndexOf(f);
            g_r.insideBusyAt = ms;
            UE_LOGI("roach_entity: he goes for %ls", R::ClassNameOf(f).c_str());
            ResetPath();
            break;
        }
        if (ms - g_r.insideBusyAt > kInsideIdleMs) {
            // no food left: he still comes back to bite while a player is inside; else he goes
            if (StartHunt("no food left")) { g_r.insideBusyAt = ms; break; }
            if (ms < g_r.noChaseUntil) { g_r.insideBusyAt = ms; break; }   // still lying low after two bites
            StartLeave("no food left inside, nobody inside");
            break;
        }
        // nothing to eat: scuttle round the lobby
        if (ms < g_r.wanderPauseUntil) { g_c.loop = kLoopIdle; break; }
        const Box& b = kBaseBoxes[g_rng() % 2u];
        if (g_r.wander < 100) g_r.wander = 100;
        static Pt s_to{};
        if (g_r.wander == 100) {
            s_to = {Rand(b.x0 + 100.f, b.x1 - 100.f), Rand(b.y0 + 100.f, b.y1 - 100.f), g_c.pos.z};
            g_r.wander = 101;
        }
        if (WalkTo(s_to, kSpeedInside, dtMs, 120.f, false) != Walk::kMoving) {
            g_r.wander = 100;
            g_r.wanderPauseUntil = ms + 2500;
        }
        break;
    }
    case kPhLeave: {
        const Walk w = WalkTo(g_r.leaveGoal, kSpeedLeave, dtMs, 150.f, true);
        if (w == Walk::kArrived || w == Walk::kBlocked || ms - g_r.leaveAt >= kLeaveFadeAtMs) {
            g_c.loop = kLoopNone;
            StartEnd(kPhLeave, "he fades away");
        }
        break;
    }
    default:
        break;
    }
    // his clip's rate follows his speed; a bite is a quick flurry, eating a chew, standing a twitch
    if (ms < g_r.biteShowUntil) g_c.rate = kRateBite;
    else if (g_c.loop == kLoopEat) g_c.rate = kRateEat;
    else if (g_r.speed > 5.f) g_c.rate = std::clamp(g_r.speed / (kStrideCmS * g_c.scale), kRateIdle, kRateMax);
    else { g_c.rate = kRateIdle; if (g_c.loop == kLoopWalk) g_c.loop = kLoopIdle; }
}

// HOST: where he appears -- on the NavMesh kSpawnMinCm..kSpawnMaxCm from the base's middle, outside it, out of every
// player's sight when it can be (flight23_entity's SpawnPoint).
bool SpawnPoint(Pt& out) {
    const std::vector<Target> players = LivePlayers();
    bool haveAny = false;
    for (int i = 0; i < kSpawnTries; ++i) {
        const float a = Rand(0.f, 6.2831853f);
        const float r = Rand(kSpawnMinCm, kSpawnMaxCm);
        Pt p{kBaseCentre.x + std::cos(a) * r, kBaseCentre.y + std::sin(a) * r, kBaseCentre.z};
        if (!OnNav(p, p)) continue;
        if (InBase(p)) continue;
        float z = 0.f;
        if (GroundZ(p, z, 300.f, 600.f)) p.z = z;
        bool seen = false;
        for (const Target& t : players) {
            if (Dist2D(t.at, p) < 1200.f) { seen = true; break; }
            if (!Blocked(Pt{t.at.x, t.at.y, t.at.z + 60.f}, Pt{p.x, p.y, p.z + 50.f})) { seen = true; break; }
        }
        if (!seen) {
            out = p;
            UE_LOGI("roach_entity: he appears out of sight %.0f m from the base (try %d)", static_cast<double>(r / 100.f), i + 1);
            return true;
        }
        if (!haveAny) { out = p; haveAny = true; }
    }
    if (haveAny) UE_LOGW("roach_entity: no hidden spot outside the base -- he appears in sight");
    return haveAny;
}

void HostStart(const char* why) {
    if (g_c.active || LivePlayers().empty()) return;
    Pt spot{};
    if (!SpawnPoint(spot)) {
        UE_LOGW("roach_entity: no NavMesh spot outside the base -- not this time (%s)", why);
        return;
    }
    const float scale = FitScale();
    BeginLocal(spot, 0, scale);
    g_r = Run{};
    g_c.phase = kPhSeek;
    g_c.yaw = YawTo(spot, kBaseCentre);
    g_c.loop = kLoopIdle;
    HostShot(kShotAppear);
    Send(PoseNow(N::kStoryOpStart));
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day >= 0 && hour >= 0) {
        g_lastHalf = HalfOf(day, hour);
        StoreDays();
    }
    UE_LOGI("roach_entity: the Big Roach comes (%s) at (%.0f, %.0f, %.0f)", why, spot.x, spot.y, spot.z);
}

// ---- the trigger (host) ----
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
    g_testDone = false;
    g_daysRead = false;
}

bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
           coop::teto_visit::Active() || coop::yamcha_visit::Active() || coop::flight23_entity::Active() ||
           HV::StoryActive() || coop::jack_calls::HostCallBusy();
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_ROACH_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_testEnv) UE_LOGI("roach_entity: VOTVCOOP_ROACH_TEST=1 -- he comes %lld s after a world loads",
                               static_cast<long long>(kTestAfterMs / 1000));
    }
    if (!g_testEnv || !g_worldIn || g_testDone || now - g_worldInAt < kTestAfterMs) return;
    if (coop::perfect_cell::Active() || coop::majin_buu::Active() || coop::jack_calls::HostCallBusy()) return;
    g_testDone = true;
    HostStart("VOTVCOOP_ROACH_TEST");
}

// The dirt check (Kam 12-13: "a Natural Consequence for being dirty"): measured and logged every kPollMs; a clean base
// never gets him, a dirtier one a bigger chance each check, at most once a game half, never inside the death lockout.
void PollDirt() {
    if (!g_worldIn) return;
    if (!g_daysRead) LoadDays();
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < 0 || hour < 0) return;
    const Dirt d = MeasureDirt();
    const int half = HalfOf(day, hour);
    const bool locked = day < g_deathDay + kDeathLockDays;
    const bool cameThisHalf = half == g_lastHalf;
    float chance = 0.f;
    if (d.score >= kDirtMin)
        chance = kChanceMin + (kChanceMax - kChanceMin) * std::clamp((d.score - kDirtMin) / kDirtSpan, 0.f, 1.f);
    const char* gate = d.score < kDirtMin ? "clean enough" : locked ? "killed lately" : cameThisHalf ? "came this half"
                       : OtherStoryOn() ? "another story runs" : nullptr;
    bool roll = false;
    if (!gate) roll = static_cast<float>(g_rng() % 10000u) / 10000.f < chance;
    UE_LOGI("roach_entity: dirt check day %d %02d:00 -- spoiled %d, rotting %d, roaches %d -> score %.1f (min %.0f), "
            "chance %.1f%% -- %s", day, hour, d.spoiled, d.rotting, d.roaches, static_cast<double>(d.score),
            static_cast<double>(kDirtMin), static_cast<double>(chance * 100.f),
            gate ? gate : roll ? "HE COMES" : "not this time");
    if (!roll) return;
    char why[96];
    std::snprintf(why, sizeof(why), "the dirt, score %.1f on day %d %02d:00", static_cast<double>(d.score), day, hour);
    HostStart(why);
}

// ---- a local blow (any peer: its own player) ----
void LocalBlow(float dmg, const char* why) {
    if (!g_c.active || g_c.phase == kPhDead || g_c.phase == kPhEnded) return;
    const int self = coop::players::Registry::Get().LocalPeerId();
    if (IsHost()) {
        HostDamage(self, dmg, why);
        return;
    }
    N::Session* s = Sess();
    if (!s || !s->connected()) return;
    N::VegetaEventPayload p{};
    p.op = N::kVegOpRoachHit;
    p.x = g_c.pos.x;
    p.y = g_c.pos.y;
    p.z = g_c.pos.z;
    p.yaw = dmg;
    s->SendReliable(N::ReliableKind::VegetaEvent, &p, sizeof(p));
    UE_LOGI("roach_entity: struck him (%s, %.1f) -- asked the host", why, static_cast<double>(dmg));
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("roach", g_c.active);   // hero_voice's story priority while he visits
    TickTint();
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
            if (now >= g_nextPoll && g_worldIn && now - g_worldInAt > 15000) {
                g_nextPoll = now + kPollMs;
                PollDirt();
            }
            PollTest(now);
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
        EndLocal("the host's visit ended");
        return;
    case N::kStoryOpStart:
    case N::kStoryOpPose:
        break;
    default:
        return;
    }
    const float scale = std::clamp(static_cast<float>(p.speaker) / 100.f, kScaleMin, kScaleMax);
    if (!g_c.active) {
        if (p.phase == kPhEnded) return;
        BeginLocal(at, p.eventMs, scale);
        g_c.pos = at;
        g_c.yaw = p.yaw;
        // a fresh start plays its arrival; a joiner mid-visit does not hear old news
        g_c.shotSeqSeen = p.op == N::kStoryOpStart && p.eventMs < 3000;
        g_c.shownShotSeq = g_c.shotSeqSeen ? static_cast<uint8_t>(p.order - 1) : p.order;
    } else {
        const int64_t start = NowMs() - static_cast<int64_t>(p.eventMs);
        if (std::llabs(start - g_c.startAt) > 500) g_c.startAt = start;
    }
    if (std::fabs(scale - g_c.scale) > 0.01f) { g_c.scale = scale; ApplyScale(); }
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(at);
    const int64_t now = NowMs();
    const float sec = static_cast<float>(now - g_c.cueAt) / 1000.f;
    if (g_c.cueAt != 0 && sec > 0.02f && sec < 0.5f)
        g_c.vel = {(at.x - g_c.target.x) / sec, (at.y - g_c.target.y) / sec, (at.z - g_c.target.z) / sec};
    else
        g_c.vel = {};
    g_c.cueAt = now;
    g_c.target = at;
    g_c.targetYaw = p.yaw;
    g_c.phase = p.phase;
    g_c.loop = static_cast<uint8_t>(p.clip & 3);
    g_c.rate = static_cast<float>(p.clip >> 2) / 16.f;
    g_c.shot = p.scene;
    g_c.shotSeq = p.order;
    // the fade's start: a leave's (its loop gone) or a death -- on the host's clock, from the first cue that shows it
    if ((p.phase == kPhDead || (p.phase == kPhLeave && (p.clip & 3) == kLoopNone)) && g_c.endAt < 0) {
        g_c.endAt = static_cast<int64_t>(p.eventMs);
        g_c.vel = {};
        g_c.pos = at;
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("roach_entity: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }

void OnLocalSwing(void* player) {
    if (!g_c.active || !player || g_c.phase == kPhDead || g_c.phase == kPhEnded || g_c.poofed) return;
    const Pt me = PlaceOf(player);
    const Pt mid = Middle();
    const float dx = mid.x - me.x, dy = mid.y - me.y;
    const float h = std::sqrt(dx * dx + dy * dy);
    if (h > HalfLength() + kSwingReachCm || std::fabs(mid.z - me.z) > kSwingDzCm) return;
    ue_wrap::FRotator rot{};
    const float yaw = E::TryGetActorRotation(player, rot) ? rot.Yaw * 3.14159265f / 180.f : 0.f;
    if (h > HalfLength() && (dx * std::cos(yaw) + dy * std::sin(yaw)) / std::max(h, 1.f) < kFacingCos) return;
    const std::string& skin = coop::local_body::LocalSkinName();
    const float dmg = skin.rfind("goku_kakarot_ssj", 0) == 0 ? 2.f : 1.f;   // a crowbar or a fist: one; SS: two
    LocalBlow(dmg, "a swing");
}

void OnLocalKiHit(float x, float y, float z, float radiusCm, float damage) {
    if (!g_c.active || !(radiusCm > 0.f)) return;
    if (Dist3D(Middle(), Pt{x, y, z}) <= radiusCm + HalfLength()) LocalBlow(damage, "a ki blow");
}

void OnLocalKiBeam(float ax, float ay, float az, float bx, float by, float bz, float radiusCm, float damage) {
    if (!g_c.active || !(radiusCm > 0.f)) return;
    if (SegDist(Middle(), Pt{ax, ay, az}, Pt{bx, by, bz}) <= radiusCm + 0.5f * kMeshWidthCm * g_c.scale)
        LocalBlow(damage, "a Kamehameha");
}

void HostBeam(const ue_wrap::FVector& eye, const ue_wrap::FVector& end, float power) {
    if (!g_c.active || !IsHost() || g_c.phase == kPhDead || g_c.phase == kPhEnded) return;
    const int64_t now = NowMs();
    if (now - g_r.beamAt < kBeamEveryMs) return;
    if (SegDist(Middle(), Pt{eye.X, eye.Y, eye.Z}, Pt{end.X, end.Y, end.Z}) > kBeamHitCm * g_c.scale + 30.f) return;
    g_r.beamAt = now;
    HostDamage(-1, std::max(0.3f, power), "a Miku Beam");
}

void OnHitRequest(const coop::net::VegetaEventPayload& p, uint8_t senderSlot) {
    if (!IsHost() || !g_c.active || senderSlot >= coop::players::kMaxPeers) return;
    if (!std::isfinite(p.yaw) || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    const int64_t now = NowMs();
    if (now - g_r.lastBlow[senderSlot] < kBlowGapMs) return;
    void* body = BodyOf(senderSlot);
    const float near = p.yaw > 2.f ? kKiBodyNearCm : kBodyNearCm + HalfLength();
    if (!body || Dist3D(PlaceOf(body), Middle()) > near) {
        UE_LOGI("roach_entity: slot %u's blow refused -- its body is not near him here", static_cast<unsigned>(senderSlot));
        return;
    }
    g_r.lastBlow[senderSlot] = now;
    HostDamage(senderSlot, p.yaw, "a client's blow");
}

}  // namespace coop::roach_entity
