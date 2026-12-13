// coop/world/perfect_cell.cpp -- see coop/world/perfect_cell.h.
//
// Reused (template rule): event_world_sync's cue + join-replay shape; lib_C::setEvent as murderkerfur_C does it
// (true, true on arrival, false, true on leaving: the boss that brings its own theme); hero_voice's miniaudio output for
// the music and lines (its world channels); the explosion wrapper inside explosion_sync's LaneSpawnScope (the host's
// blast reaches every peer through its own capture); player_hit::Deliver for a client's body and the game's own
// addDamage / punch on the host's; morningUfo's hover-then-fly-away by place writes, no navmesh; door_C's own hit and
// doorOpen (the ariral follower's battering); goku_quirks' load of a /Game/Mods/VOTVCoop asset, pinned.
// Kam 12-10 (2): ki_fx's charge wind and energy as his held aura indoors (KiAura) and its Super Saiyan burst as his
// death; hit_judge's fist numbers (kFistDamage x kGokuDamageMul x kGokuSsjMul) and weapon_catalog for what a Super
// Saiyan Goku's swing deals him; economy::AddPoints for the reward (balance_sync carries the shared balance to every
// peer); ki_fx's feet trace (trace::LineHitForObjects, static only) for his feet on the floor.

#include "coop/world/perfect_cell.h"
#include "coop/world/roach_entity.h"
#include "coop/world/story_once.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/goku_quirks.h"
#include "coop/player/hand_item.h"
#include "coop/player/hero_voice.h"
#include "coop/player/ki_fx.h"
#include "coop/player/local_body.h"
#include "coop/player/player_hit.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/explosion_sync.h"
#include "coop/world/scare_fights.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_body.h"
#include "coop/world/visitor_light.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/devices/tv.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_player_verbs.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/economy.h"
#include "ue_wrap/world/explosion.h"
#include "ue_wrap/world/votv_lib.h"
#include "ue_wrap/world/weapon_catalog.h"
#include "l10n/l10n.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace coop::perfect_cell {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace X  = ue_wrap::explosion;
using Ev = HV::Event;

UE_FACT_FN(kRowAttack, "perfect_cell", L"mainPlayer_C", L"attack", Declared);
constexpr int kTagAttack = 0x43454C41;  // 'CELA'

// ---- the assets (the perfect_cell pak and the cell.*.wav clips beside the paks) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/cell/SK_PerfectCell.SK_PerfectCell";
constexpr const wchar_t* kAnimDir = L"/Game/Mods/VOTVCoop/cell/";
constexpr const char* kVoiceName = "cell";   // cell.sleeploop1 (music), cell.wake1/2 (speech), cell.punch1..8 (lines)
constexpr int kSpeechGokuTake = 0;           // cell.wake1.wav: the speech for a world with a Goku in it
constexpr int kSpeechPlainTake = 1;          // cell.wake2.wav
constexpr int kLaughTake = 0;                // cell.punch1.wav: L5, "...Heh heh heh..."
constexpr int kLineTakes = 8;                // cell.punch1..8.wav (hero_voice keeps 8 takes a kind)
constexpr int kSpeechGokuMs = 46420, kSpeechPlainMs = 50913;  // their lengths, when the clips are not loaded here
constexpr int kSecretBeforeDay = 100;        // beaten before this game day: vegeta_drop's Cell secret (Kam 12-11)

enum Clip : uint8_t {
    kFloat, kFloatBtl, kFloatF, kFloatB, kFloatL, kFloatR, kTalkLoop, kAtk1, kAtk2, kAtk3, kAtk4, kAtk5, kShove,
    kHeavyAtk2, kHitLightB, kHitLightC, kHitHeavyB, kHitHeavyC, kTaunt, kPowerUpLoop, kFloatUp, kFloatDown, kDashLoop,
    // Kam 12-10 (2), appended so the older ids hold: the grounded walk and stand indoors, his death's knockback.
    kWalk, kStand, kKnockbackStart, kKnockbackLoop,
    kClips
};
struct ClipDef { const wchar_t* name; float seconds; bool loop; float rate; };
// The walk clip (C000A_FLD_Run01_02LP, in place, no root travel): its planted foot moves ~160 cm/s at play rate 1.0
// (cell_event's measure); Kam's "SLOW walks VERY slowly" plays it at 0.4 and moves him at the same 0.4, so his feet
// do not slide.
constexpr float kWalkClipCmPerS = 160.f;
constexpr float kWalkRate = 0.4f;
constexpr float kWalkSpeed = kWalkClipCmPerS * kWalkRate;   // 64 cm/s
// Lengths from the pak's own import (cell_event/out/ue_anims.json; Walk 31 frames at 30 fps, a 1.0 s loop).
const ClipDef kClipDefs[kClips] = {
    {L"Float", 2.0f, true, 1.f},         {L"FloatBtl", 2.0f, true, 1.f},       {L"FloatF", 1.0f, true, 1.f},
    {L"FloatB", 1.0f, true, 1.f},        {L"FloatL", 1.0f, true, 1.f},         {L"FloatR", 1.0f, true, 1.f},
    {L"TalkLoop", 4.0f, true, 1.f},      {L"Atk1", 0.7333f, false, 1.f},       {L"Atk2", 0.9667f, false, 1.f},
    {L"Atk3", 0.6667f, false, 1.f},      {L"Atk4", 0.8667f, false, 1.f},       {L"Atk5Finisher", 1.6667f, false, 1.f},
    {L"Shove", 1.0f, false, 1.f},        {L"HeavyAtk2", 0.8f, false, 1.f},     {L"HitLightB", 0.6667f, false, 1.f},
    {L"HitLightC", 0.6667f, false, 1.f}, {L"HitHeavyB", 1.1667f, false, 1.f},  {L"HitHeavyC", 1.1667f, false, 1.f},
    {L"Taunt", 2.6667f, false, 1.f},     {L"PowerUpLoop", 1.0f, true, 1.f},    {L"FloatUp", 1.3f, false, 1.f},
    {L"FloatDown", 1.3f, false, 1.f},    {L"DashLoop", 0.2333f, true, 1.f},
    {L"Walk", 1.0f, true, kWalkRate},    {L"Stand", 3.3333f, true, 1.f},       {L"KnockbackStart", 0.3f, false, 1.f},
    {L"KnockbackLoop", 0.6f, true, 1.f},
};

// ---- the places (UE cm; the base's own actors, map_snapshots/actors_all_1117) ----
// Kam's "Main 3 Glass window": newbaseWindow_2 (493, 1794, 6327), the newbase's one d_window_C, whose three glass
// panes are its StaticMeshComponents newbaseWindow3_sig_002/003/004 (goku_punch/um_list.txt) -- the signal room's
// main window. The hover point is his chest level 5 m out of it (+X is outside: the signal room is x 100-460), facing
// in (yaw 180). The live actor is looked up at the start, and the point follows it if it stands elsewhere.
constexpr float kWindowX = 493.f, kWindowY = 1794.f, kWindowZ = 6327.f;
constexpr float kHoverOutCm = 497.f;
constexpr float kWindowFindCm = 400.f;
constexpr float kHoverX = kWindowX + kHoverOutCm, kHoverY = kWindowY, kHoverZ = 6500.f,  /* feet ~90 cm over the ground, so the landing shows */ kHoverYaw = 180.f;
constexpr float kChestAboveFeet = 150.f;     // a 2.3 m Cell's chest over his feet
constexpr float kAuraUpCm = 110.f;           // the aura's centre over his feet (the actor's origin is at his feet)
constexpr float kDescendFromZ = 9000.f;      // he comes down from here
constexpr float kFlyAwayZ = 20000.f;
constexpr float kHeightCm = 230.f;           // his Kakarot height; the mesh is native, so the scale stays 1.0
constexpr float kYawOffset = -90.f;          // the mesh faces +Y: the actor turns -90 so his forward is its yaw
constexpr float kBodyRadiusCm = 40.f;        // Kam 12-11: his collision capsule's radius (a slim 2.3 m body; arms in)
struct Pt { float x, y, z; };
// From the window round to the front door (door_2 at (125, 696, 6233), off the porch), feet heights.
const Pt kPathToDoor[] = {{900.f, 1500.f, 6260.f}, {700.f, 1200.f, 6260.f}, {317.f, 1068.f, 6250.f},
                          {200.f, 790.f, 6245.f}};
// Through the door into the lobby.
const Pt kPathInside[] = {{20.f, 690.f, 6245.f}, {-500.f, 700.f, 6245.f}};
// Out again: lobby, door, porch, the yard.
const Pt kPathOut[] = {{-500.f, 700.f, 6245.f}, {20.f, 690.f, 6245.f}, {200.f, 790.f, 6245.f},
                       {317.f, 1068.f, 6250.f}, {700.f, 1300.f, 6300.f}};
constexpr Pt kFrontDoor = {125.f, 696.f, 6233.f};
constexpr float kDoorFindCm = 300.f;
// The base's ground floor inside, as two boxes (feet; the same snapshot's indoor volumes and doors): the lobby and
// the corridor west of the front wall (door_2 at x 125; the side rooms' doors at x -1429), and the signal room east of
// it behind newbaseWindow_2 (x 493), which starts north of the porch (the porch path's (317, 1068) is outside). Kept
// a little inside the walls; the upstairs (z 6750+) and the basement are not his.
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 6600.f},   // the lobby and the corridor
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 6600.f},    // the signal room
};
constexpr Pt kLobby = {-500.f, 700.f, 6245.f};          // where he waits with nobody inside
constexpr float kDoorPathCm = 120.f;                    // the door path's width either side

// ---- the timeline (ms of the event clock, which starts at the blast) ----
constexpr int64_t kRadioBlastAtMs = 19000;    // into the theme's playback
constexpr int64_t kDescendMs = 6000;
constexpr int64_t kSpeechDelayMs = 2000;      // after he settles at the window
constexpr int64_t kStareMs = 60000;           // at least, from settling; the speech and laugh may stretch it
constexpr int64_t kNuisanceMs = 300000;
constexpr int64_t kLeaveLaughMs = 2700;
constexpr int64_t kFlyUpMs = 6000;
constexpr int64_t kMusicFadeMs = 3000;
constexpr int64_t kPoseEveryMs = 100;         // ~10 Hz
constexpr float kMusicGain = 0.5f;
constexpr float kLineGain = 1.0f;

// ---- the nuisance ----
constexpr float kFlySpeed = 350.f;            // cm/s on a path
constexpr float kStopCm = 140.f;              // close enough to swing
constexpr float kReachCm = 230.f;             // a swing lands within this
constexpr int64_t kAttackEveryMs = 2200;
constexpr float kLightDamage = 10.f;          // Kam: about 10, under the punch's 25 (no ragdoll)
constexpr float kShoveDamage = 28.f;          // Kam: sometimes about 28, a knock-down
constexpr unsigned kShoveOneIn = 4;
constexpr float kHpFloor = 0.30f;             // Kam: never below 30%
static_assert(kHpFloor == coop::goku_quirks::kCellHitFloor, "the victim's own floor (goku_quirks) is the same 30%");
constexpr float kAssumedMaxHp = 100.f;        // a client's max health is not on the wire (unverified default)
constexpr float kShoveSpeed = 900.f;          // the punch's body velocity, cm/s, away from him
constexpr int64_t kTauntMinMs = 20000, kTauntSpanMs = 20000;
constexpr int64_t kDoorHitEveryMs = 1500;
constexpr int kDoorHits = 3;
constexpr float kDoorHitDamage = 40.f;
constexpr float kPlayerHitReachCm = 300.f;    // a player's swing this close counts as a hit on him
constexpr float kHitReachSlackCm = 150.f;     // HOST: a client's swing, against where the host holds its puppet
constexpr int64_t kFlinchGapMs = 400;

// ---- Goku (Kam 12-10 (2)) ----
constexpr const char* kGokuPrefix = "goku_kakarot_";
constexpr const char* kSsjSkin = "goku_kakarot_ssj_01";
// Goku (not Super Saiyan): full force, no floor, so goku_quirks' once-a-day save turns him Super Saiyan.
constexpr float kGokuLightDamage = 30.f;
constexpr float kGokuShoveDamage = 50.f;
// Super Saiyan Goku: 40% less damage and 70% less force from him (the floor stays).
constexpr float kSsjDamageTaken = 0.6f;
constexpr float kSsjForceTaken = 0.3f;
// He dies to Super Saiyan Goku alone. The fist's most (hit_judge.cpp: kFistDamage 10 x kGokuDamageMul 10 x
// kGokuSsjMul 50 = 5000, goku_quirks' own kDamageMul x kSsjMul on the stock 10): Kam 12-10, exactly 50 such punches.
constexpr float kSsjFistDamage = 10.f * 10.f * 50.f;
constexpr float kSsjPunchesToKill = 50.f;
constexpr float kCellMaxHp = kSsjPunchesToKill * kSsjFistDamage;   // 250000
constexpr int64_t kLaughEveryMs = 6000;      // anyone else's hit: a laugh, at most this often
constexpr int64_t kKnockStartMs = 300;       // KnockbackStart's length, then KnockbackLoop
constexpr int64_t kDieBlastMs = 2000;        // the knockback, then the burst and he is gone
constexpr float kDieDriftSpeed = 120.f;      // cm/s, away from the blow, while knocked back
constexpr int32_t kRewardPoints = 5000;

// ---- indoors (Kam 12-10 (2): "Breaks doors open and SLOW walks VERY slowly Aura Farming") ----
constexpr float kFloorUpCm = 120.f, kFloorDownCm = 250.f;   // the floor trace, about his feet
constexpr float kFloorZMin = 6100.f, kFloorZMax = 6650.f;   // a hit outside this is not the ground floor
constexpr float kLandTraceDownCm = 1500.f;   // the landing's trace: the ground under the hover point, however far down
constexpr float kDoorBashCm = 170.f;         // a closed door this near is broken open
constexpr int64_t kDoorLookMs = 300;
constexpr int kDoorMaxSwings = 3;            // a door still shut after a swing is swung again, this many in all
constexpr int64_t kDoorReswingMs = 1500;     // after the last swing ends

// ---- the radio blast ----
constexpr float kBlastRadius = 280.f, kBlastDamage = 28.f, kBlastForce = 4000.f;
constexpr int64_t kRadioPollMs = 500;
constexpr float kRadioMatchCm = 150.f;

// kPhDie (knocked back) and kPhDead (the burst; gone, the music fading) are appended so the older values hold.
enum Phase : uint8_t { kPhNone = 0, kPhDescend, kPhStare, kPhApproach, kPhBatter, kPhEnter, kPhHunt, kPhLeave,
                       kPhFlyUp, kPhEnded, kPhDie, kPhDead };

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::minstd_rand g_rng{std::random_device{}()};

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;          // a visit is on here: the copy, the music, the event state
    int64_t startAt = 0;          // this peer's clock at the event's 0
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    float feetOffset = 0.f;       // actor Z above his feet (the mesh's origin)
    bool eventSet = false;        // setEvent(true) ran on the actor
    uint8_t phase = kPhNone;
    uint8_t shownClip = 0xFF, shownSeq = 0;
    Pt pos{}, target{};
    float yaw = kHoverYaw, targetYaw = kHoverYaw;
    uint8_t clip = kFloat, clipSeq = 0;
    int64_t fadeFrom = 0;         // the music's fade began (this peer's clock), 0 none
    int64_t lastPoseAt = 0;
    bool spawnTried = false;      // one-shot: his mesh did not load (the pak is missing), so no copy is made again
    int64_t nextSpawnAt = 0;      // a spawn that failed for another reason is tried again from here
    void* auraOn = nullptr;       // the actor his aura was started on (null: off)
    bool burstDone = false;       // his death's burst ran here (kPhDead)
    coop::visitor_body::Body body;   // Kam 12-11: his capsule, on while he stands on the ground
};
Copy g_c;
ue_wrap::GcPin g_meshPin;
ue_wrap::GcPin g_animPins[kClips];
void* g_anims[kClips] = {};
int32_t g_animIdx[kClips] = {};
bool g_animsLoaded = false;

// ---- the host's run of him ----
struct Run {
    int64_t phaseAt = 0;          // event ms the phase began
    int64_t lastTickMs = 0;
    int pathIdx = 0;
    bool speechSaid = false, laughSaid = false;
    int64_t speechEnd = 0, laughEnd = 0, stareEnd = 0;
    int speechTake = kSpeechPlainTake;
    int64_t nuisanceEnd = 0;
    int doorHits = 0;
    int64_t nextDoorHit = 0;
    void* door = nullptr;
    int32_t doorIdx = -1;         // its index at FindFrontDoor: a door freed and its slot reused is not hit
    int64_t nextAttack = 0, attackEnd = 0, hitAt = 0, flinchUntil = 0, lastFlinch = 0, nextTaunt = 0, tauntEnd = 0;
    bool hitPending = false, hitShove = false;
    int hitSlot = -1;
    int lastLine = -1;
    int64_t flyFrom = 0;
    Pt flyStart{};
    // Kam 12-10 (2)
    float hp = kCellMaxHp;
    int64_t nextLaughAt = 0;
    float knockDx = 0.f, knockDy = 0.f;   // his drift while knocked back, unit, away from the killing blow
    // `bashed`: given up on (kDoorMaxSwings swung and still shut); `nextSwing` (event ms) the earliest next swing.
    struct DoorAt { void* door; int32_t idx; Pt at; bool bashed = false; int swings = 0; int64_t nextSwing = 0; };
    std::vector<DoorAt> doors;   // the base's doors, listed once as he comes in
    bool doorsListed = false;
    int64_t nextDoorLook = 0;
    void* bashDoor = nullptr;
    int32_t bashIdx = -1;
    int64_t bashAt = 0;          // the swing lands (doorOpen) at this event ms; 0 none
    // Kam 12-10 22:58Z: the landing in front of the window, before the walk to the door
    bool landStarted = false, landed = false;
    float landFromZ = 0.f, landToZ = 0.f;
};
Run g_r;

// HOST trigger state: once per in-game week (Kam 12-10 (2)).
constexpr int kNoWeek = -1000;
int g_firedWeek = kNoWeek;         // the game week (day / 7) he last came in, in this world (per save slot on disk)
int64_t g_nextRadioPoll = 0;
int64_t g_nextRadioAsk = 0;        // CLIENT: its own radio's request is sent at most this often
// VOTVCOOP_CELL_TEST: re-armed once per world load (TrackWorld), not on a respawn; he comes once any player has stood
// inside the base boxes for kTestInsideMs (Kam 12-10: not before we are at the control center).
constexpr int64_t kTestInsideMs = 3000;
constexpr int64_t kTestPollMs = 250;
int64_t g_testInsideSince = 0;     // a player has been inside since here (0: nobody inside)
int64_t g_testNextPoll = 0;
bool g_testDone = true;
int g_testEnv = -1;

// Both roles: which world is in. A world is in while a local player stands; gone after 5 s without one (a respawn's
// gap is shorter); another one once the host's save slot is named again (save_transfer::HostSlotSerial).
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;

coop::net::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}

int64_t EventMs() { return g_c.active ? NowMs() - g_c.startAt : 0; }

float Dist2D(const Pt& a, const Pt& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
float Dist3D(const Pt& a, const Pt& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
float YawTo(const Pt& from, const Pt& to) {
    return std::atan2(to.y - from.y, to.x - from.x) * 180.f / 3.14159265f;
}
Pt PlaceOf(void* actor) {
    ue_wrap::FVector v{};
    if (actor) E::TryGetActorLocation(actor, v);
    return {v.X, v.Y, v.Z};
}

bool InBox(const Box& b, const Pt& p) {
    return p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1 && p.z >= b.z0 && p.z <= b.z1;
}
// Feet `p` inside the base (either box)?
bool InBase(const Pt& p) {
    for (const Box& b : kBaseBoxes)
        if (InBox(b, p)) return true;
    return false;
}
// Feet `p` on the way in and out (the door path, lobby to yard), within kDoorPathCm of it in plan?
bool OnDoorPath(const Pt& p) {
    const Pt* path = kPathOut;
    const int n = static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0]));
    for (int i = 0; i + 1 < n; ++i) {
        const float ax = path[i].x, ay = path[i].y, bx = path[i + 1].x, by = path[i + 1].y;
        const float vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
        float t = l2 > 1.f ? ((p.x - ax) * vx + (p.y - ay) * vy) / l2 : 0.f;
        t = std::clamp(t, 0.f, 1.f);
        const float dx = p.x - (ax + vx * t), dy = p.y - (ay + vy * t);
        if (dx * dx + dy * dy <= kDoorPathCm * kDoorPathCm) return true;
    }
    return false;
}
// `p` held inside the base or on the door path: else the nearest point of a box.
Pt ClampToBase(const Pt& p) {
    if (InBase(p) || OnDoorPath(p)) return p;
    Pt best = p;
    float bestD = 1e30f;
    for (const Box& b : kBaseBoxes) {
        const Pt c{std::clamp(p.x, b.x0, b.x1), std::clamp(p.y, b.y0, b.y1), std::clamp(p.z, b.z0, b.z1)};
        const float d = (c.x - p.x) * (c.x - p.x) + (c.y - p.y) * (c.y - p.y) + (c.z - p.z) * (c.z - p.z);
        if (d < bestD) { bestD = d; best = c; }
    }
    return best;
}

int GameDay() {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) return d;
    if (ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) return d;
    return -1;
}
// The game week (Kam: once per week, 7 game days); -1 when the day does not read.
int GameWeek() {
    const int d = GameDay();
    return d < 0 ? -1 : d / 7;
}

bool IsGokuSkin(const std::string& s) { return s.rfind(kGokuPrefix, 0) == 0; }
bool IsSsjSkin(const std::string& s) { return s == kSsjSkin; }
const std::string& SkinOf(int slot, bool local) {
    return local ? coop::local_body::LocalSkinName() : coop::player_handshake::SkinForSlot(slot);
}

// ---- the floor under him (indoors) ----

// The ground floor's Z under `p` (feet), from a static-only trace about his feet; false when none is in the band.
// `downCm` the trace's reach below his feet (the landing reaches further down than a step).
// Kam 12-10 23:52Z ("Walking on th air"): outdoors the static-only trace found nothing, so he landed and walked at
// the path's own height over the parking lot. Now two tries in order, each said once per phase (landing and walking
// apart) so the next test shows which one held, both a walkable face only (normal Z >= kWalkableNormalZ):
//   1. WorldStatic + WorldDynamic (ue_wrap::trace::LineHitStatDyn's set, the one every outdoor ground trace in the mod
//      uses -- atv_fleet, atv_passenger, detour, drill_props), the players' bodies ignored;
//   2. WorldStatic only (the building's floors), the fallback.
// No floor: the caller eases toward the path's own height (review 12-10: a player's feet are no floor for him -- a
// player upstairs or outside put him there). The trace starts no higher than just over the ground floor's band, so a
// ceiling or an upper floor over him is never the start's own face.
constexpr float kWalkableNormalZ = 0.7f;

// Why a trace gave no floor (for the log).
std::string TraceText(bool ran, const ue_wrap::trace::Hit& h) {
    char buf[200];
    if (!ran) return "unresolved";
    if (!h.blocked) return "clear";
    const std::wstring an = h.actor && R::IsLive(h.actor) ? R::ToString(R::NameOf(h.actor)) : L"?";
    const std::wstring ac = h.actor && R::IsLive(h.actor) ? R::ClassNameOf(h.actor) : L"?";
    std::snprintf(buf, sizeof(buf), "hit z=%.0f nz=%.2f on %ls (%ls)", h.point.Z, h.normal.Z, an.c_str(), ac.c_str());
    return buf;
}

bool InFloorBand(float z) { return std::isfinite(z) && z >= kFloorZMin && z <= kFloorZMax; }

bool FloorZ(const Pt& p, float& z, float downCm = kFloorDownCm) {
    // The log: each outcome (0 stat+dyn, 1 static, 3 none, 4 no context) said once per phase,
    // the landing's trace and the walk's apart, at most 6 lines per phase each.
    static uint8_t sPhase[2] = {0xFF, 0xFF};
    static uint8_t sSaidMask[2] = {0, 0};
    static int sSaidN[2] = {0, 0};
    const int which = downCm > kFloorDownCm ? 1 : 0;
    if (sPhase[which] != g_c.phase) {
        sPhase[which] = g_c.phase;
        sSaidMask[which] = 0;
        sSaidN[which] = 0;
    }
    auto shouldSay = [&](int outcome) {
        const uint8_t bit = static_cast<uint8_t>(1u << outcome);
        if ((sSaidMask[which] & bit) || sSaidN[which] >= 6) return false;
        sSaidMask[which] |= bit;
        ++sSaidN[which];
        return true;
    };
    const char* kind = which ? "land" : "walk";
    const unsigned ph = g_c.phase;

    void* ctx = g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx) ? g_c.actor
                                                                         : coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) {
        if (shouldSay(4)) UE_LOGW("perfect_cell: floor (%s, phase %u): no world context -- no floor", kind, ph);
        return false;
    }
    const float startZ = (std::min)(p.z + kFloorUpCm, kFloorZMax + 10.f);
    const ue_wrap::FVector a{p.x, p.y, startZ}, b{p.x, p.y, p.z - downCm};
    // 1. static + dynamic, the players ignored, a walkable face
    const uint8_t statDyn[] = {0, 1};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    ue_wrap::trace::Hit h1;
    const bool ran1 = ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h1);
    if (ran1 && h1.blocked && InFloorBand(h1.point.Z) && h1.normal.Z >= kWalkableNormalZ) {
        z = h1.point.Z;
        if (shouldSay(0))
            UE_LOGI("perfect_cell: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s", kind, ph, p.x, p.y, p.z,
                    TraceText(ran1, h1).c_str());
        return true;
    }
    // 2. the building's floors only, a walkable face
    const uint8_t stat[] = {0};
    ue_wrap::trace::Hit h2;
    const bool ran2 = ue_wrap::trace::LineHitForObjects(ctx, a, b, stat, 1, nullptr, 0, &h2);
    const std::string t1 = TraceText(ran1, h1), t2 = TraceText(ran2, h2);
    if (ran2 && h2.blocked && InFloorBand(h2.point.Z) && h2.normal.Z >= kWalkableNormalZ) {
        z = h2.point.Z;
        if (shouldSay(1))
            UE_LOGI("perfect_cell: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s; static %s -- used",
                    kind, ph, p.x, p.y, p.z, t1.c_str(), t2.c_str());
        return true;
    }
    if (shouldSay(3))
        UE_LOGW("perfect_cell: floor (%s, phase %u) at (%.0f,%.0f,%.0f): stat+dyn %s; static %s -- no floor (eases "
                "toward the path's height)", kind, ph, p.x, p.y, p.z, t1.c_str(), t2.c_str());
    return false;
}

// ---- the copy ----

bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }

void LoadAnims() {
    if (g_animsLoaded) return;
    g_animsLoaded = true;
    int ok = 0;
    for (int i = 0; i < kClips; ++i) {
        const std::wstring n = std::wstring(L"A_Cell_") + kClipDefs[i].name;
        const std::wstring path = std::wstring(kAnimDir) + n + L"." + n;
        void* a = ue_wrap::asset_load::LoadObjectByPath(path.c_str());
        if (a && R::IsLive(a)) {
            g_animPins[i].Pin(a);
            g_anims[i] = a;
            g_animIdx[i] = R::InternalIndexOf(a);
            ++ok;
        } else {
            g_anims[i] = nullptr;
        }
    }
    UE_LOGI("perfect_cell: %d of %d animation clips loaded from the pak", ok, static_cast<int>(kClips));
}

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

bool PlayClip(uint8_t clip) {
    if (clip >= kClips || !g_c.comp || !ActorLive()) return false;
    void* anim = g_anims[clip];
    if (!anim || !R::IsLiveByIndex(anim, g_animIdx[clip])) return false;
    static void* s_fn = nullptr;
    static void* s_rateFn = nullptr;
    if (!s_fn || !s_rateFn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) {
            if (!s_fn) s_fn = R::FindFunction(cls, L"PlayAnimation");
            if (!s_rateFn) s_rateFn = R::FindFunction(cls, L"SetPlayRate");
        }
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", anim)) return false;
    f.Set<bool>(L"bLooping", kClipDefs[clip].loop);
    if (!ue_wrap::Call(g_c.comp, f)) return false;
    // The single-node instance PlayAnimation made takes the clip's rate (the walk's 0.4; 1 for every other clip).
    if (s_rateFn) {
        ue_wrap::ParamFrame r(s_rateFn);
        if (r.valid() && r.Set<float>(L"Rate", kClipDefs[clip].rate)) ue_wrap::Call(g_c.comp, r);
    } else {
        static bool s_said = false;
        if (!s_said) {
            s_said = true;
            UE_LOGW("perfect_cell: SkeletalMeshComponent.SetPlayRate not found -- the walk plays at full rate");
        }
    }
    return true;
}

// Places the actor so his feet are at `feet`, facing `yaw` (his forward).
void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        g_c.spawnTried = true;   // the one-shot latch: a missing pak does not come back by trying again
        UE_LOGW("perfect_cell: his mesh %ls did not load (%ls) -- the perfect_cell pak is missing; the visit runs unseen",
                kMeshPath, mesh ? R::ClassNameOf(mesh).c_str() : L"not found");
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("perfect_cell: his copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);   // a kinematic visitor: no player is blocked by his bounds
    // Kam 12-10 (2): his normal Kakarot size. The mesh is native (230 cm, UE units = VotV's), so the scale stays 1.0;
    // what the bounds would have asked for is logged to check it lands about 1.0. Then where his feet sit under the
    // actor's origin.
    ue_wrap::FVector o{}, ext{};
    const float scale = 1.f;
    E::SetActorScale3D(actor, ue_wrap::FVector{scale, scale, scale});
    float boundsScale = 0.f;
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) boundsScale = kHeightCm / (2.f * ext.Z);
    UE_LOGI("perfect_cell: his bounds stand %.0f cm -- a bounds-forced scale would be %.2f; kept 1.0",
            2.f * ext.Z, boundsScale);
    g_c.feetOffset = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) g_c.feetOffset = at.z - (o.Z - ext.Z);
    LoadAnims();
    g_c.shownClip = 0xFF;
    PlaceActor(feet, g_c.yaw);
    coop::visitor_light::Attach(actor, comp, kChestAboveFeet, g_c.feetOffset, scale, kYawOffset);   // Kam 12-11: seen at night
    g_c.body = coop::visitor_body::Add(actor, comp, kBodyRadiusCm, kHeightCm * 0.5f, g_c.feetOffset, scale, IsHost());
    // The event state rides on his actor (a fresh one after a level change made the old one go).
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, true, actor);
    UE_LOGI("perfect_cell: his copy stands (%p), scale %.2f, feet %.0f cm under its origin, event state set %d", actor,
            scale, g_c.feetOffset, g_c.eventSet ? 1 : 0);
}

// This peer's visit begins: his copy, the event state, the music's clips.
void BeginLocal(const Pt& feet, uint32_t eventMs) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    HV::WorldWarm(kVoiceName);
    SpawnCopy(feet);   // sets the event state on his actor when it stands
    UE_LOGI("perfect_cell: the visit began here at %u ms of its clock (event state set %d)", eventMs,
            g_c.eventSet ? 1 : 0);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    HV::WorldStop(0);
    HV::WorldStop(1);
    if (ActorLive()) {
        if (g_c.auraOn) coop::ki_fx::KiAura(g_c.actor, 0.f, false);
        if (g_c.eventSet) ue_wrap::votv_lib::SetEvent(false, true, g_c.actor);
        E::DestroyActor(g_c.actor);
    }
    UE_LOGI("perfect_cell: the visit ended here (%s)", why);
    g_c = Copy{};
}

// The music on this peer: started (or started again, after a device reopen or a warm-up) where the event's clock says
// it is, faded once he flies off or is beaten.
void TickMusic(int64_t now) {
    if (!g_c.active) return;
    const int64_t ms = now - g_c.startAt;
    if (g_c.phase == kPhFlyUp || g_c.phase == kPhEnded || g_c.phase == kPhDead) {
        if (g_c.fadeFrom == 0) g_c.fadeFrom = now;
        const float k = 1.f - static_cast<float>(now - g_c.fadeFrom) / static_cast<float>(kMusicFadeMs);
        if (k <= 0.f) HV::WorldStop(0);
        else HV::WorldGain(0, kMusicGain * k);
        return;
    }
    if (ms < 0 || HV::WorldPlaying(0)) return;
    HV::WorldWarm(kVoiceName);
    HV::WorldPlay(0, kVoiceName, Ev::SleepLoop, 0, true, 0.f, 0.f, 0.f, kMusicGain, static_cast<uint32_t>(ms));
}

void PlayLine(Ev kind, int pick) {
    HV::WorldPlay(1, kVoiceName, kind, pick, false, g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet, kLineGain, 0,
                  /*line*/ true);
}

// The copy follows its pose (a client eases toward the host's), and plays the clip the pose names.
void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();   // Kam 12-11: the night light follows him (on by night, off by day)
    if (!ActorLive()) {
        if (g_c.actor) {   // gone under us (a level change): the event state went with the world
            UE_LOGW("perfect_cell: his copy is gone from the world -- made again once a player stands in one");
            g_c.actor = nullptr;
            g_c.comp = nullptr;
            g_c.eventSet = false;
            g_c.spawnTried = false;
            g_c.nextSpawnAt = 0;
            g_c.auraOn = nullptr;
        }
    }
    if (!host) {
        const float d = Dist3D(g_c.pos, g_c.target);
        const float k = d > 1500.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 10.f);
        g_c.pos.x += (g_c.target.x - g_c.pos.x) * k;
        g_c.pos.y += (g_c.target.y - g_c.pos.y) * k;
        g_c.pos.z += (g_c.target.z - g_c.pos.z) * k;
        float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
    }
    PlaceActor(g_c.pos, g_c.yaw);
    // Kam 12-11: his capsule pushes props and players while he is on his feet (walking, battering, inside, hunting,
    // walking out), never while he floats down, hovers or flies -- nothing knocked off the roof on his way.
    {
        const bool floating = g_c.clip == kFloat || g_c.clip == kFloatBtl || g_c.clip == kFloatF ||
                              g_c.clip == kFloatB || g_c.clip == kFloatL || g_c.clip == kFloatR ||
                              g_c.clip == kFloatUp || g_c.clip == kFloatDown || g_c.clip == kDashLoop;
        const bool ground = (g_c.phase == kPhApproach || g_c.phase == kPhBatter || g_c.phase == kPhEnter ||
                             g_c.phase == kPhHunt || g_c.phase == kPhLeave) && !floating;
        coop::visitor_body::Set(g_c.body, ground && ActorLive());
    }
    // His death here: the knockback's end is the Super Saiyan burst on him, and he is gone (hidden; the copy goes
    // with the visit's end, after the music's fade).
    if (g_c.phase == kPhDead) {
        if (!g_c.burstDone && ActorLive()) {
            g_c.burstDone = true;
            if (g_c.auraOn) coop::ki_fx::KiAura(g_c.actor, 0.f, false);
            g_c.auraOn = nullptr;
            coop::ki_fx::KiBurst(g_c.actor);
            // Only his mesh: hiding the actor would hide the burst and the aura's fade attached to him (UE4 skips a
            // component whose owner is hidden). The copy itself goes at EndLocal.
            if (g_c.comp && !E::SetComponentVisible(g_c.comp, false, /*propagate=*/false))
                E::SetActorHiddenInGame(g_c.actor, true);
            UE_LOGI("perfect_cell: he is beaten -- the burst, and he is gone");
        }
        return;
    }
    // The aura, the whole time he is inside (Kam 12-10 (2): "Aura Farming"), on every peer's own copy -- and from his
    // landing outside the window (kPhApproach, Kam 12-10 22:58Z) through the door's battering.
    const bool inside = g_c.phase == kPhApproach || g_c.phase == kPhBatter || g_c.phase == kPhEnter ||
                        g_c.phase == kPhHunt || g_c.phase == kPhDie ||
                        (g_c.phase == kPhLeave && (InBase(g_c.pos) || g_c.clip == kWalk));
    if (ActorLive()) {
        if (inside && g_c.auraOn != g_c.actor) {
            coop::ki_fx::KiAura(g_c.actor, kAuraUpCm, true);
            g_c.auraOn = g_c.actor;
        } else if (!inside && g_c.auraOn) {
            coop::ki_fx::KiAura(g_c.actor, 0.f, false);
            g_c.auraOn = nullptr;
        }
    }
    if (g_c.clip != g_c.shownClip || g_c.clipSeq != g_c.shownSeq) {
        if (PlayClip(g_c.clip) || !ActorLive()) {
            g_c.shownClip = g_c.clip;
            g_c.shownSeq = g_c.clipSeq;
        }
    }
    HV::WorldMove(1, g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet);
}

// ---- the wire ----

N::CellEventPayload PoseNow(uint8_t op) {
    N::CellEventPayload p{};
    p.op = op;
    p.phase = g_c.phase;
    p.clip = g_c.clip;
    p.clipSeq = g_c.clipSeq;
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, EventMs()));
    p.x = g_c.pos.x;
    p.y = g_c.pos.y;
    p.z = g_c.pos.z;
    p.yaw = g_c.yaw;
    return p;
}

void Send(const N::CellEventPayload& p, int onlySlot = -1) {
    auto* s = Sess();
    if (!s || !s->connected()) return;
    if (onlySlot >= 0) s->SendReliableToSlot(onlySlot, N::ReliableKind::CellEvent, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::CellEvent, &p, sizeof(p));
}

// HOST: a line here and on every peer.
void HostLine(Ev kind, int pick) {
    PlayLine(kind, pick);
    N::CellEventPayload p = PoseNow(N::kCellOpVoice);
    p.voiceKind = static_cast<uint8_t>(kind);
    p.voicePick = static_cast<uint8_t>(pick);
    Send(p);
}

// HOST: a random attack line, never the last one twice.
void HostRandomLine() {
    int pick = static_cast<int>(g_rng() % kLineTakes);
    if (pick == g_r.lastLine) pick = (pick + 1) % kLineTakes;
    g_r.lastLine = pick;
    HostLine(Ev::Punch, pick);
}

void SetClip(uint8_t clip, bool restart = false) {
    if (clip == g_c.clip && !restart) return;
    g_c.clip = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;   // sent at once
}

void SetPhase(uint8_t ph) {
    g_c.phase = ph;
    g_r.phaseAt = EventMs();
    g_r.pathIdx = 0;
    g_c.lastPoseAt = 0;
    UE_LOGI("perfect_cell: phase %u at %lld ms", static_cast<unsigned>(ph), static_cast<long long>(g_r.phaseAt));
}

// ---- the host's view of the players ----

struct Target {
    int slot = -1;        // peer slot; the host's own is its LocalPeerId
    bool local = false;
    void* body = nullptr;
    Pt at{};
    float frac = 1.f;     // health / max
    float maxHp = kAssumedMaxHp;
};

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
        Target t;
        t.slot = reg.LocalPeerId();
        t.local = true;
        t.body = me;
        t.at = PlaceOf(me);
        float hp = 0.f, mx = 0.f;
        if (LocalHealth(me, hp, mx)) { t.frac = hp / mx; t.maxHp = mx; }
        if (t.frac > 0.f) out.push_back(t);
    }
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) continue;
        Target t;
        t.slot = slot;
        t.body = a;
        t.at = PlaceOf(a);
        t.frac = rp->GetHealth();
        out.push_back(t);
    }
    return out;
}

// The nearest player inside the base (feet in a base box): he hunts nobody outside it.
bool NearestInside(const Pt& from, Target& out) {
    float best = 1e30f;
    bool any = false;
    for (const Target& t : LivePlayers()) {
        if (!InBase(Pt{t.at.x, t.at.y, t.at.z - 90.f})) continue;   // a capsule's centre is ~90 over its feet
        const float d = Dist3D(from, t.at);
        if (d < best) { best = d; out = t; any = true; }
    }
    return any;
}

bool AnyGoku() {
    if (coop::local_body::LocalSkinName().rfind("goku_kakarot_", 0) == 0) return true;
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot)
        if (coop::player_handshake::SkinForSlot(slot).rfind("goku_kakarot_", 0) == 0) return true;
    return false;
}

// HOST: one of his swings lands on `t`: the light hit through addDamage (under the punch's 25, no ragdoll) or the
// shove through punch (the knock-down), the damage cut so the player stays at or above the floor. Kam 12-10 (2): a
// Goku (not Super Saiyan) is hit at full force with no floor, so the blow that would kill him starts goku_quirks'
// save (the change to Super Saiyan, on his own machine); a Super Saiyan Goku takes 40% less damage and 70% less force,
// the floor kept.
// Kam 12-10 (3): a Goku whose save is spent today is hit as anyone (the floor), so Cell never kills a Goku. The
// host's own player is read here (goku_quirks); a client's save is not on the wire, so its machine holds the floor
// itself (kPlayerHitCueCell -> goku_quirks::CellHitScope). Every hit of his goes through that scope, which also skips
// the Super Saiyan 1/50 cut, so a Super Saiyan Goku takes exactly 60% damage and 30% force of the full-force numbers.
void HitPlayer(const Target& t, bool shove) {
    const std::string& skin = SkinOf(t.slot, t.local);
    const bool ssj = IsSsjSkin(skin);
    const bool goku = IsGokuSkin(skin) && !ssj && (!t.local || coop::goku_quirks::SaveReadyToday());
    float want = shove ? kShoveDamage : kLightDamage;
    float force = 1.f;
    if (goku) {
        want = shove ? kGokuShoveDamage : kGokuLightDamage;
    } else if (ssj) {
        want *= kSsjDamageTaken;
        force = kSsjForceTaken;
    }
    const float allowed = goku ? want : (t.frac - kHpFloor) * t.maxHp;
    float dmg = std::min(want, allowed);
    if (!(dmg >= 1.f)) dmg = 0.f;
    float dx = t.at.x - g_c.pos.x, dy = t.at.y - g_c.pos.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 1.f; dy = 0.f; }
    if (!shove && dmg <= 0.f) {
        UE_LOGI("perfect_cell: a swing at slot %d held back (health %.0f%% at the floor)", t.slot, t.frac * 100.f);
        return;
    }
    const float sp = kShoveSpeed * force;
    const ue_wrap::FVector body{dx * sp, dy * sp, 300.f * force};
    const ue_wrap::FVector bone{dx * sp * 1.5f, dy * sp * 1.5f, 400.f * force};
    const ue_wrap::FVector impact{dx * 300.f * force, dy * 300.f * force, 0.f};
    const ue_wrap::FVector at{t.at.x, t.at.y, t.at.z};
    bool ok = false;
    if (t.local) {
        const coop::goku_quirks::CellHitScope cell;
        ok = shove ? E::InvokePunch(t.body, body, bone, L"chest", dmg, at)
                   : E::InvokeAddDamage(t.body, nullptr, dmg, impact);
    } else {
        N::PlayerHitPayload p{};
        p.verb = shove ? N::kPlayerHitVerbPunch : N::kPlayerHitVerbAddDamage;
        p.bone = shove ? coop::player_hit::BoneIndex(L"chest") : 0;
        p.cue = N::kPlayerHitCueCell;
        p.damage = dmg;
        if (shove) {
            p.v0[0] = body.X; p.v0[1] = body.Y; p.v0[2] = body.Z;
            p.v1[0] = bone.X; p.v1[1] = bone.Y; p.v1[2] = bone.Z;
            p.v2[0] = at.X;   p.v2[1] = at.Y;   p.v2[2] = at.Z;
        } else {
            p.v0[0] = impact.X; p.v0[1] = impact.Y; p.v0[2] = impact.Z;
        }
        ok = coop::player_hit::Deliver(static_cast<uint8_t>(t.slot), p);
    }
    UE_LOGI("perfect_cell: %s on slot %d (%s): %.0f damage (health %.0f%%) -- %s", shove ? "a shove" : "a hit", t.slot,
            goku ? "Goku, full force" : (ssj ? "Super Saiyan Goku" : (IsGokuSkin(skin) ? "Goku, save spent: floored" : "floored")), dmg, t.frac * 100.f,
            ok ? "landed" : "NOT delivered");
}

// HOST: what a Super Saiyan Goku's swing deals him, as hit_judge reckons a swing: an empty hand the fist's most
// (kSsjFistDamage), a held item its list_weapons row's (weapon_catalog; not scaled, as goku_quirks scales the fist
// alone), an item with no row the fist. 0 when the catalog is unusable (hit_judge refuses then too).
float SwingDamage(int slot, bool local) {
    std::wstring held;
    if (local) {
        void* me = coop::players::Registry::Get().Local();
        E::MainPlayerGrabState hand{};
        if (me && E::ReadMainPlayerGrabState(me, hand) && hand.mainHand) {
            static R::InstanceOffset s_name{L"holdingObjectName_main"};
            const int32_t o = s_name.Of(me);
            if (o >= 0) {
                R::FName n{};
                std::memcpy(&n, static_cast<const uint8_t*>(me) + o, sizeof(n));
                held = R::ToString(n);
            }
            if (held.empty() || held == L"None") held = L"?";   // holds something unnamed: not the fist
        }
    } else {
        held = coop::hand_item::HeldItem(static_cast<uint8_t>(slot));
    }
    if (held.empty()) return kSsjFistDamage;
    ue_wrap::weapon_catalog::Swing sw;
    if (!ue_wrap::weapon_catalog::Lookup(held, sw)) return 0.f;
    return sw.canSwing ? sw.maxDamage : kSsjFistDamage;
}

void StartDie(float fromX, float fromY);

// HOST: a player struck him (Kam 12-10 (2)). Only a Super Saiyan Goku hurts him: the damage, a flinch, and at 0 his
// death. Anyone else (Goku not Super Saiyan too): no damage, he laughs at them, at most every kLaughEveryMs.
// `slot` is the striker's peer slot (the host's own LocalPeerId when `local`).
void HostStruck(int slot, bool local, const char* who) {
    if (!g_c.active || g_c.phase < kPhDescend || g_c.phase > kPhLeave) return;
    const int64_t ms = EventMs();
    const std::string& skin = SkinOf(slot, local);
    Pt from = g_c.pos;
    if (local) {
        if (void* me = coop::players::Registry::Get().Local()) from = PlaceOf(me);
    } else {
        // The host's own check of a client's claim: its puppet stands within a swing of his chest.
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) return;
        from = PlaceOf(a);
        const Pt chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
        if (Dist3D(from, chest) > kPlayerHitReachCm + kHitReachSlackCm) {
            UE_LOGI("perfect_cell: %s says it struck him from %.0f cm -- out of reach, not counted", who,
                    Dist3D(from, chest));
            return;
        }
    }
    if (!IsSsjSkin(skin)) {
        if (ms < g_r.nextLaughAt) return;
        g_r.nextLaughAt = ms + kLaughEveryMs;
        // Not over his window speech (same world channel): the laugh would cut it.
        if (g_c.phase >= kPhApproach) HostLine(Ev::Punch, kLaughTake);
        if (g_c.phase == kPhHunt && ms >= g_r.attackEnd && g_r.flinchUntil == 0) {
            SetClip(kTaunt, true);
            g_r.tauntEnd = ms + static_cast<int64_t>(kClipDefs[kTaunt].seconds * 1000.f);
        }
        UE_LOGI("perfect_cell: struck by %s (%s) -- no harm; he laughs", who, skin.empty() ? "no skin" : skin.c_str());
        return;
    }
    const float dmg = SwingDamage(slot, local);
    g_r.hp -= dmg;
    UE_LOGI("perfect_cell: Super Saiyan Goku (%s) struck him for %.0f -- %.0f of %.0f left", who, dmg,
            std::max(0.f, g_r.hp), kCellMaxHp);
    if (g_r.hp <= 0.f) {
        StartDie(from.x, from.y);
        // Kam 12-11: beaten before day 100 (before the Cell Games), the Goku asks the team to keep it from Vegeta.
        const int day = GameDay();
        if (day >= 0 && day < kSecretBeforeDay) coop::vegeta_drop::OnCellBeaten(slot, g_c.pos.x, g_c.pos.y, g_c.pos.z);
        else UE_LOGI("perfect_cell: beaten on game day %d -- no Cell secret (only before day %d)", day, kSecretBeforeDay);
        return;
    }
    if (ms - g_r.lastFlinch < kFlinchGapMs) return;
    g_r.lastFlinch = ms;
    static const uint8_t kHits[] = {kHitLightB, kHitLightC, kHitLightB, kHitHeavyB, kHitLightC, kHitHeavyC};
    const uint8_t clip = kHits[g_rng() % (sizeof(kHits) / sizeof(kHits[0]))];
    SetClip(clip, true);
    g_r.flinchUntil = ms + static_cast<int64_t>(kClipDefs[clip].seconds * 1000.f);
    g_r.hitPending = false;   // a swing in the air is spoiled
    g_r.attackEnd = 0;
    UE_LOGI("perfect_cell: struck by %s -- he flinches", who);
}

// ---- the host's run ----

// Moves him toward `to` at `speed`; true once there.
bool MoveToward(const Pt& to, float speed, int64_t dtMs) {
    const float d = Dist3D(g_c.pos, to);
    const float step = speed * static_cast<float>(dtMs) / 1000.f;
    if (d <= std::max(step, 5.f)) {
        g_c.pos = to;
        return true;
    }
    const float k = step / d;
    if (Dist2D(g_c.pos, to) > 5.f) g_c.yaw = YawTo(g_c.pos, to);
    g_c.pos.x += (to.x - g_c.pos.x) * k;
    g_c.pos.y += (to.y - g_c.pos.y) * k;
    g_c.pos.z += (to.z - g_c.pos.z) * k;
    return false;
}

// Follows `path` (n points) from g_r.pathIdx; true at its end.
bool FollowPath(const Pt* path, int n, float speed, int64_t dtMs) {
    while (g_r.pathIdx < n && MoveToward(path[g_r.pathIdx], speed, dtMs)) ++g_r.pathIdx;
    return g_r.pathIdx >= n;
}

// Indoors (Kam 12-10 (2)): he walks on the floor at the walk clip's own speed at its 0.4 rate, his feet put on the
// floor the trace finds under him (else where the move left them). True once at `to` in plan.
bool WalkToward(const Pt& to, int64_t dtMs) {
    const bool there = MoveToward(Pt{to.x, to.y, g_c.pos.z}, kWalkSpeed, dtMs);
    float z = 0.f;
    if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
    else g_c.pos.z += (to.z - g_c.pos.z) * 0.1f;   // no floor hit: ease toward the path point's own height
    return there;
}

// ---- walls (Kam 12-10 23:54Z: "He also just clipped thru all walls") ----
// Every walking step is swept at his waist (three parallel lines, his middle and either side, WorldStatic +
// WorldDynamic, the players' bodies and himself ignored); a blocked step slides along the wall or is not taken. The
// way to a goal is a NavMesh path (engine_nav's FindNavPath, the director's routes' query), re-asked when the goal
// moved, when a step was blocked, or when the path ran out short of the goal; without a path he walks straight at
// the goal (the old route), the sweep still holding him out of the walls.
constexpr float kSweepUpCm = 100.f;          // the sweep's height over his feet
constexpr float kSweepRadiusCm = 35.f;       // his body's half width, and the look-ahead past the step
constexpr float kRepathMovedCm = 150.f;      // a goal this far from the last path's end is asked again at once
constexpr int64_t kRepathEveryMs = 1000;     // otherwise (blocked, run out, no path) at most this often
constexpr float kPathArriveCm = 150.f;       // a path ending further than this from the goal is partial
constexpr float kDoorDetourCm = 800.f;       // no path: a closed door this near is walked to (and bashed)
// Review 12-10: on a NavMesh path the mesh already keeps him off the static walls (built at its agent radius), so only
// his middle line is swept, a short look-ahead past the step -- that catches the doors and props the mesh ignores. The
// side lines (no path) sit just inside the mesh's agent radius so a path hugging a wall is not called blocked.
constexpr float kNavLookCm = 10.f;           // on a path: the middle line's look-ahead past the step
constexpr float kSideFallbackCm = 20.f;      // the side lines' offset when the NavMesh's radius is unread
constexpr float kPathPointCm = 30.f;         // a path point this near (in plan) is passed
constexpr int64_t kStuckMs = 1500;           // blocked this long, having moved less than kStuckMovedCm: stuck
constexpr float kStuckMovedCm = 20.f;
constexpr int64_t kUnsweptMs = 1000;         // stuck on a path: the NavMesh's own step, unswept, this long
struct Nav {
    std::vector<Pt> pts;
    int idx = 0;
    bool ok = false, blocked = false;
    Pt goal{};
    int64_t at = 0, nextLog = 0;
    int fails = 0;
    int64_t blockedSince = 0, unsweptUntil = 0, nextStuckLog = 0;   // the stuck timer (NowMs), 0 none
    Pt blockedFrom{};
};
Nav g_nav;

void* WorldCtx() {
    void* ctx = ActorLive() ? g_c.actor : coop::players::Registry::Get().Local();
    return ctx && R::IsLive(ctx) ? ctx : nullptr;
}

// The side lines' offset: the NavMesh's agent radius - 10 cm (read once it reads), else kSideFallbackCm.
float SweepSideCm() {
    static float sSide = 0.f;
    static int64_t sNextTry = 0;
    if (sSide > 0.f) return sSide;
    const int64_t now = NowMs();
    if (now >= sNextTry) {
        sNextTry = now + 5000;
        E::NavLimits n;
        if (E::ReadNavLimits(&n) && std::isfinite(n.radiusCm) && n.radiusCm - 10.f >= 5.f) {
            sSide = (std::min)(n.radiusCm - 10.f, kSweepRadiusCm);
            UE_LOGI("perfect_cell: the sweep's side lines at %.0f cm (the NavMesh's agent radius %.0f - 10)", sSide,
                    n.radiusCm);
            return sSide;
        }
    }
    return kSideFallbackCm;
}

// The step `from` -> `to` (feet) blocked by a wall at his waist? `nx`/`ny` the wall's normal in plan, `by` the
// actor hit. A walkable face (a stair, a ramp, the ground) does not block. `middleOnly` (on a NavMesh path) sweeps his
// middle line alone; `lookCm` the look-ahead past the step.
bool StepBlocked(const Pt& from, const Pt& to, float* nx = nullptr, float* ny = nullptr, bool middleOnly = false,
                 float lookCm = kSweepRadiusCm, void** by = nullptr) {
    void* ctx = WorldCtx();
    float dx = to.x - from.x, dy = to.y - from.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!ctx || len < 0.01f) return false;
    dx /= len;
    dy /= len;
    void* ignore[coop::players::kMaxPeers + 1];
    int nIgnore = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
    if (ActorLive()) ignore[nIgnore++] = g_c.actor;
    const uint8_t statDyn[] = {0, 1};
    const float s = middleOnly ? 0.f : SweepSideCm();
    const float side[] = {0.f, s, -s};
    for (int i = 0; i < (middleOnly ? 1 : 3); ++i) {
        const float o = side[i];
        const float px = -dy * o, py = dx * o;
        const ue_wrap::FVector a{from.x + px, from.y + py, from.z + kSweepUpCm};
        const ue_wrap::FVector b{to.x + dx * lookCm + px, to.y + dy * lookCm + py, to.z + kSweepUpCm};
        ue_wrap::trace::Hit h;
        if (!ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, ignore, nIgnore, &h) || !h.blocked) continue;
        if (h.normal.Z >= kWalkableNormalZ) continue;
        if (by) *by = h.actor;
        if (nx && ny) {
            const float nl = std::sqrt(h.normal.X * h.normal.X + h.normal.Y * h.normal.Y);
            *nx = nl > 0.01f ? h.normal.X / nl : -dx;
            *ny = nl > 0.01f ? h.normal.Y / nl : -dy;
        }
        return true;
    }
    return false;
}

// One swept walking step toward `to`: WalkToward's move, undone when the sweep finds a wall, then slid along the
// wall if that way is clear. True once at `to` in plan. `onNav`: `to` is a NavMesh path point (the middle line
// alone, kNavLookCm ahead). Stuck (blocked over kStuckMs, moved under kStuckMovedCm): on a path the NavMesh's own
// step is taken unswept for kUnsweptMs; without one the step is tried turned 45 degrees either way.
bool WalkStep(const Pt& to, int64_t dtMs, bool onNav = false) {
    const int64_t now = NowMs();
    if (onNav && now < g_nav.unsweptUntil) {
        g_nav.blockedSince = 0;
        return WalkToward(to, dtMs);
    }
    const Pt before = g_c.pos;
    const bool there = WalkToward(to, dtMs);
    const float look = onNav ? kNavLookCm : kSweepRadiusCm;
    float nx = 0.f, ny = 0.f;
    void* by = nullptr;
    if (!StepBlocked(before, g_c.pos, &nx, &ny, onNav, look, &by)) {
        g_nav.blockedSince = 0;
        return there;
    }
    g_nav.blocked = true;
    const float mx = g_c.pos.x - before.x, my = g_c.pos.y - before.y;
    const float into = mx * nx + my * ny;
    const Pt slid{before.x + mx - into * nx, before.y + my - into * ny, before.z};
    g_c.pos = before;
    if (into < 0.f && Dist2D(before, slid) > 0.5f && !StepBlocked(before, slid, nullptr, nullptr, onNav, look)) {
        g_c.pos = slid;
        float z = 0.f;
        if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
    }
    // the stuck timer
    if (g_nav.blockedSince == 0 || Dist2D(g_c.pos, g_nav.blockedFrom) >= kStuckMovedCm) {
        g_nav.blockedSince = now;
        g_nav.blockedFrom = g_c.pos;
        return false;
    }
    if (now - g_nav.blockedSince <= kStuckMs) return false;
    if (now >= g_nav.nextStuckLog) {
        g_nav.nextStuckLog = now + 1000;
        const std::wstring cls = by && R::IsLive(by) ? R::ClassNameOf(by) : L"?";
        UE_LOGW("perfect_cell: stuck at (%.0f,%.0f,%.0f) blocked by %ls (phase %u, %s)", g_c.pos.x, g_c.pos.y,
                g_c.pos.z, cls.c_str(), static_cast<unsigned>(g_c.phase),
                onNav ? "on a path: its step unswept for a second" : "no path: tries 45 degrees either way");
    }
    if (onNav) {
        g_nav.unsweptUntil = now + kUnsweptMs;
        g_nav.blockedSince = 0;
        g_nav.blocked = false;   // keep the path he is on; it is walked unswept
        return WalkToward(to, dtMs);
    }
    const Pt cur = g_c.pos;
    constexpr float kC = 0.70710678f;
    for (const float sgn : {1.f, -1.f}) {
        const float rx = mx * kC - my * kC * sgn, ry = mx * kC * sgn + my * kC;
        const Pt turned{cur.x + rx, cur.y + ry, cur.z};
        if (Dist2D(cur, turned) > 0.5f && !StepBlocked(cur, turned)) {
            g_c.pos = turned;
            float z = 0.f;
            if (FloorZ(g_c.pos, z)) g_c.pos.z = z;
            return false;
        }
    }
    return false;
}

// No path: the nearest closed door (of the base's, listed by BashDoors) within kDoorDetourCm that is nearer the goal
// than he is -- the navmesh may hold a closed door shut. False when none.
bool DoorDetour(const Pt& goal, Pt& out) {
    float bestD = kDoorDetourCm;
    bool found = false;
    for (const Run::DoorAt& d : g_r.doors) {
        if (d.bashed || !R::IsLiveByIndex(d.door, d.idx)) continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(d.door, open) || open) continue;
        const float dd = Dist2D(g_c.pos, d.at);
        if (dd < bestD && Dist2D(d.at, goal) < Dist2D(g_c.pos, goal)) {
            bestD = dd;
            out = d.at;
            found = true;
        }
    }
    return found;
}

// Asks the NavMesh for his way to `goal`; a start or end off the mesh is projected onto it and asked again once.
void Repath(const Pt& goal, int64_t now) {
    g_nav.at = now;
    g_nav.goal = goal;
    g_nav.blocked = false;
    g_nav.idx = 1;   // the query's own first point is its start
    g_nav.pts.clear();
    std::vector<ue_wrap::FVector> pts;
    void* ctx = WorldCtx();
    const ue_wrap::FVector from{g_c.pos.x, g_c.pos.y, g_c.pos.z}, to{goal.x, goal.y, goal.z};
    bool ok = ctx && E::FindNavPath(ctx, from, to, pts);
    if (ctx && !ok) {
        const ue_wrap::FVector ext{150.f, 150.f, 300.f};
        ue_wrap::FVector f2 = from, t2 = to;
        const bool pf = E::ProjectToNav(ctx, from, ext, &f2), pt = E::ProjectToNav(ctx, to, ext, &t2);
        if (pf || pt) ok = E::FindNavPath(ctx, f2, t2, pts);
    }
    const char* why = !ctx ? "no world context" : !ok ? "no path" : nullptr;
    if (ok) {
        const ue_wrap::FVector& last = pts.back();
        if (Dist2D(Pt{last.X, last.Y, last.Z}, goal) > kPathArriveCm) { ok = false; why = "partial"; }
    }
    g_nav.ok = ok;
    if (ok)
        for (const ue_wrap::FVector& v : pts) g_nav.pts.push_back(Pt{v.X, v.Y, v.Z});
    g_nav.fails = ok ? 0 : g_nav.fails + 1;
    if (now >= g_nav.nextLog) {
        g_nav.nextLog = now + 1000;
        if (ok)
            UE_LOGI("perfect_cell: nav path (phase %u) (%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f): %zu points",
                    static_cast<unsigned>(g_c.phase), from.X, from.Y, from.Z, to.X, to.Y, to.Z, g_nav.pts.size());
        else
            UE_LOGW("perfect_cell: nav path (phase %u) (%.0f,%.0f,%.0f) -> (%.0f,%.0f,%.0f): %s (%d in a row) -- "
                    "straight at it, swept", static_cast<unsigned>(g_c.phase), from.X, from.Y, from.Z, to.X, to.Y,
                    to.Z, why, g_nav.fails);
    }
}

// Walks him toward `goal` along a NavMesh path, every step swept. True once at `goal` in plan.
bool NavWalk(const Pt& goal, int64_t dtMs) {
    const int64_t now = NowMs();
    const bool moved = g_nav.at == 0 || Dist2D(goal, g_nav.goal) > kRepathMovedCm;
    const bool stale = g_nav.blocked || !g_nav.ok || g_nav.idx >= static_cast<int>(g_nav.pts.size());
    if (moved || (stale && now - g_nav.at >= kRepathEveryMs)) Repath(goal, now);
    if (!g_nav.ok) {
        Pt door{};
        if (DoorDetour(goal, door)) {   // toward the shut door; BashDoors breaks it at kDoorBashCm
            WalkStep(door, dtMs);
            return false;
        }
        return WalkStep(goal, dtMs);
    }
    const int n = static_cast<int>(g_nav.pts.size());
    while (g_nav.idx < n && Dist2D(g_c.pos, g_nav.pts[g_nav.idx]) <= kPathPointCm) ++g_nav.idx;
    if (g_nav.idx < n) {
        if (WalkStep(g_nav.pts[g_nav.idx], dtMs, true)) ++g_nav.idx;
        return false;
    }
    return WalkStep(goal, dtMs);
}

bool WalkPath(const Pt* path, int n, int64_t dtMs) {
    if (g_r.pathIdx < n && NavWalk(path[g_r.pathIdx], dtMs)) ++g_r.pathIdx;
    return g_r.pathIdx >= n;
}

// HOST, indoors: a closed door near him is broken open -- a swing, then the door's own hit and doorOpen, as the front
// door's battering does. The base's doors are listed once as he comes in (they do not move). True while a bash holds
// him (the swing playing).
bool BashDoors(int64_t ms) {
    if (g_r.bashAt != 0) {
        if (ms < g_r.bashAt) return true;
        if (g_r.bashDoor && R::IsLiveByIndex(g_r.bashDoor, g_r.bashIdx)) {
            ue_wrap::door::CallHit(g_r.bashDoor, ActorLive() ? g_c.actor : nullptr, kDoorHitDamage);
            const bool opened = ue_wrap::door::CallDoorOpen(g_r.bashDoor, true);
            UE_LOGI("perfect_cell: he breaks a door open (doorOpen %d)", opened ? 1 : 0);
        }
        g_r.bashAt = 0;
        g_r.bashDoor = nullptr;
        return ms < g_r.attackEnd;
    }
    if (ms < g_r.attackEnd || ms < g_r.nextDoorLook) return false;   // never in the middle of a swing at a player
    g_r.nextDoorLook = ms + kDoorLookMs;
    if (!g_r.doorsListed) {
        g_r.doorsListed = true;
        for (void* d : R::FindObjectsByClass(L"door_C")) {
            if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
            const Pt at = PlaceOf(d);
            if (!InBase(at) && !OnDoorPath(at) && Dist3D(at, kFrontDoor) > kDoorFindCm) continue;
            g_r.doors.push_back({d, R::InternalIndexOf(d), at});
        }
        UE_LOGI("perfect_cell: %zu doors in his way indoors", g_r.doors.size());
    }
    for (Run::DoorAt& d : g_r.doors) {
        if (d.bashed || ms < d.nextSwing || !R::IsLiveByIndex(d.door, d.idx) || Dist2D(g_c.pos, d.at) > kDoorBashCm)
            continue;
        bool open = true;
        if (!ue_wrap::door::TryReadOpenIntent(d.door, open) || open) continue;
        static const uint8_t kSwings[] = {kAtk1, kAtk2, kHeavyAtk2};
        const uint8_t clip = kSwings[g_rng() % 3];
        const int64_t len = static_cast<int64_t>(kClipDefs[clip].seconds * 1000.f);
        // up to kDoorMaxSwings per door, kDoorReswingMs apart: a door that does not open is not swung at forever
        if (++d.swings >= kDoorMaxSwings) d.bashed = true;
        d.nextSwing = ms + len + kDoorReswingMs;
        if (d.swings > 1)
            UE_LOGI("perfect_cell: a door still shut -- swing %d of %d", d.swings, kDoorMaxSwings);
        SetClip(clip, true);
        g_c.yaw = YawTo(g_c.pos, d.at);
        g_r.attackEnd = ms + len;
        g_r.bashAt = ms + len * 45 / 100;
        g_r.bashDoor = d.door;
        g_r.bashIdx = d.idx;
        g_r.hitPending = false;   // a swing at a player in the air is spoiled
        return true;
    }
    return false;
}

// HOST: Kam's main window, live: newbaseWindow_2 (d_window_C) near where the snapshot has it; his hover point 5 m out
// of it. The snapshot's own point when it is not found.
Pt HoverPoint() {
    Pt best{kHoverX, kHoverY, kHoverZ};
    float bestD = kWindowFindCm;
    for (void* w : R::FindObjectsByClass(L"d_window_C")) {
        if (!w || !R::IsLive(w) || !R::NameStartsWith(R::NameOf(w), L"newbaseWindow")) continue;
        const Pt at = PlaceOf(w);
        const float d = Dist3D(at, Pt{kWindowX, kWindowY, kWindowZ});
        if (d < bestD) { bestD = d; best = Pt{at.x + kHoverOutCm, at.y, kHoverZ}; }
    }
    UE_LOGI("perfect_cell: the main window %s -- he hovers at (%.0f, %.0f, %.0f)",
            bestD < kWindowFindCm ? "found live" : "not found (the snapshot's place)", best.x, best.y, best.z);
    return best;
}
Pt g_hover{kHoverX, kHoverY, kHoverZ};

// HOST: Super Saiyan Goku beat him: the knockback (KnockbackStart, then KnockbackLoop drifting away from the blow),
// then the burst and he is gone (HostRun's kPhDie / kPhDead).
void StartDie(float fromX, float fromY) {
    if (g_c.phase == kPhDie || g_c.phase == kPhDead) return;
    float dx = g_c.pos.x - fromX, dy = g_c.pos.y - fromY;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.f) { dx /= len; dy /= len; } else { dx = 0.f; dy = 0.f; }
    g_r.knockDx = dx;
    g_r.knockDy = dy;
    g_r.hitPending = false;
    g_r.attackEnd = 0;
    g_r.flinchUntil = 0;
    g_r.bashAt = 0;
    if (len > 1.f) g_c.yaw = YawTo(g_c.pos, Pt{fromX, fromY, g_c.pos.z});
    SetPhase(kPhDie);
    SetClip(kKnockbackStart, true);
    HostRandomLine();
    UE_LOGI("perfect_cell: Super Saiyan Goku beat him");
}

// HOST: the reward line on this peer (each client shows its own on kCellOpReward).
void RewardLine() {
    char buf[160];
    l10n::Fmt(buf, sizeof(buf), l10n::T("Perfect Cell is beaten! Everyone gets %d points."), kRewardPoints);
    coop::chat_feed::Push(std::string(buf), coop::chat_feed::Keep::History);
}

// HOST: the burst. A blast where he stands for the look alone (no damage, no force), through the explosion lane like
// the radio's, so every peer sees it; the points (the shared balance: balance_sync carries it to every peer); the line.
void HostDieBlast() {
    if (X::ResolveNow(X::Cls::Explosion)) {
        const float loc[3] = {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
        const float rot[3] = {0.f, 0.f, 0.f}, scale[3] = {1.f, 1.f, 1.f};
        const X::Params p{0.f, kBlastRadius, 0.f, 0.f, 0.f, false, false};
        void* blast = nullptr;
        {
            coop::explosion_sync::LaneSpawnScope scope;
            blast = X::SpawnDeferred(X::Cls::Explosion, loc, rot, scale, p, nullptr);
        }
        UE_LOGI("perfect_cell: his death's blast %p (no damage)", blast);
    }
    const bool paid = ue_wrap::economy::AddPoints(kRewardPoints);
    UE_LOGI("perfect_cell: the reward, %d points -- %s", kRewardPoints, paid ? "added" : "NOT added (no saveSlot)");
    RewardLine();
    N::CellEventPayload r = PoseNow(N::kCellOpReward);
    Send(r);
}

void* FindFrontDoor() {
    void* best = nullptr;
    float bestD = kDoorFindCm;
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d) || R::NameStartsWith(R::NameOf(d), L"Default__")) continue;
        const float dd = Dist3D(PlaceOf(d), kFrontDoor);
        if (dd < bestD) { bestD = dd; best = d; }
    }
    return best;
}

void StartLeave() {
    SetPhase(kPhLeave);
    HostLine(Ev::Punch, kLaughTake);
    SetClip(kTaunt, true);
    // Out through the door: from inside, by the lobby (index 0) -- or straight to the inside of the door from the
    // lobby's end of the base -- so no straight line cuts a wall to the porch; from outside, from the nearest point of
    // the way out that is outside (the door's own and the porch on).
    int bestI = 0;
    if (InBase(g_c.pos)) {
        bestI = g_c.pos.y < 1300.f && g_c.pos.x <= 100.f ? 1 : 0;
    } else {
        float bestD = 1e30f;
        for (int i = 1; i < static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0])); ++i) {
            const float d = Dist3D(g_c.pos, kPathOut[i]);
            if (d < bestD) { bestD = d; bestI = i; }
        }
    }
    g_r.pathIdx = bestI;
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    const int64_t inPhase = ms - g_r.phaseAt;
    // The nuisance's five minutes end the visit from wherever he is.
    if (g_c.phase >= kPhApproach && g_c.phase <= kPhHunt && ms >= g_r.nuisanceEnd) StartLeave();
    // A flinch holds him still while its clip plays; at the window his stare goes on under it.
    if (g_r.flinchUntil != 0 && ms >= g_r.flinchUntil) {
        g_r.flinchUntil = 0;
        if (g_c.phase == kPhStare) SetClip(g_r.speechSaid && ms < g_r.speechEnd ? kTalkLoop : kFloat);
    }
    if (g_r.flinchUntil != 0 && g_c.phase >= kPhApproach && g_c.phase <= kPhHunt) return;
    switch (g_c.phase) {
    case kPhDescend: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kDescendMs));
        const float s = t * t * (3.f - 2.f * t);
        const float feetZ = g_hover.z - kChestAboveFeet;
        g_c.pos = {g_hover.x, g_hover.y, kDescendFromZ + (feetZ - kDescendFromZ) * s};
        g_c.yaw = kHoverYaw;
        if (g_r.flinchUntil == 0) SetClip(t < 0.8f ? kFloatDown : kFloat);   // a flinch's clip plays out
        if (t >= 1.f) {
            SetPhase(kPhStare);
            g_r.speechTake = AnyGoku() ? kSpeechGokuTake : kSpeechPlainTake;
            g_r.stareEnd = ms + kStareMs;
        }
        break;
    }
    case kPhStare: {
        g_c.yaw = kHoverYaw;
        if (!g_r.speechSaid && inPhase >= kSpeechDelayMs) {
            g_r.speechSaid = true;
            // Kam 12-11: each speech (plain / with Goku) only the first time it would play in a save; after that he
            // skips straight to his laugh.
            const char* onceKey = g_r.speechTake == kSpeechGokuTake ? "cell_speech_goku" : "cell_speech_plain";
            if (!coop::story_once::Done(onceKey)) {
                coop::story_once::Mark(onceKey);
                HostLine(Ev::Wake, g_r.speechTake);
                int len = HV::WorldClipMs(kVoiceName, Ev::Wake, g_r.speechTake);
                if (len <= 0) len = g_r.speechTake == kSpeechGokuTake ? kSpeechGokuMs : kSpeechPlainMs;
                g_r.speechEnd = ms + len;
            } else {
                UE_LOGI("perfect_cell: '%s' already said in this save -- no speech this visit", onceKey);
                g_r.speechEnd = ms;
            }
            SetClip(kFloat);   // Kam 12-10: he stays flying through the speech (TalkLoop is a grounded stand)
        } else if (g_r.speechSaid && !g_r.laughSaid && ms >= g_r.speechEnd + 300) {
            g_r.laughSaid = true;
            HostLine(Ev::Punch, kLaughTake);
            SetClip(kFloatBtl, true);   // still airborne: the grounded Taunt made him stand on nothing
            g_r.laughEnd = ms + kLeaveLaughMs;
        } else if (g_r.laughSaid && ms >= g_r.laughEnd) {
            if (g_r.flinchUntil == 0) SetClip(kFloat);
            if (ms >= std::max(g_r.stareEnd, g_r.laughEnd + 1000)) {
                SetPhase(kPhApproach);
                g_r.nuisanceEnd = ms + kNuisanceMs;
                g_r.nextTaunt = ms + kTauntMinMs + static_cast<int64_t>(g_rng() % kTauntSpanMs);
            }
        }
        break;
    }
    case kPhApproach: {
        // Kam 12-10 22:58Z: after the speech he LANDS (FloatDown, straight down in front of the window onto the
        // ground a trace finds), then WALKS on the ground to the front door -- the walk clip at its 0.4 rate, his feet
        // on the floor -- the aura on from the landing.
        if (!g_r.landed) {
            if (!g_r.landStarted) {
                g_r.landStarted = true;
                g_r.landFromZ = g_c.pos.z;
                float z = 0.f;
                g_r.landToZ = FloorZ(g_c.pos, z, kLandTraceDownCm) ? z : kPathToDoor[0].z;
                UE_LOGI("perfect_cell: he lands -- feet %.0f -> %.0f (%s)", g_r.landFromZ, g_r.landToZ,
                        g_r.landToZ == kPathToDoor[0].z ? "no ground found: the path's height" : "the ground");
            }
            const float landMs = kClipDefs[kFloatDown].seconds * 1000.f;
            const float t = std::min(1.f, static_cast<float>(inPhase) / landMs);
            const float s = t * t * (3.f - 2.f * t);
            g_c.pos.z = g_r.landFromZ + (g_r.landToZ - g_r.landFromZ) * s;
            g_c.yaw = kHoverYaw;
            SetClip(t < 1.f ? kFloatDown : kStand);
            if (t >= 1.f) {
                g_r.landed = true;
                g_r.pathIdx = 0;
            }
            break;
        }
        SetClip(kWalk);
        if (WalkPath(kPathToDoor, static_cast<int>(sizeof(kPathToDoor) / sizeof(kPathToDoor[0])), dtMs)) {
            g_r.door = FindFrontDoor();
            g_r.doorIdx = g_r.door ? R::InternalIndexOf(g_r.door) : -1;
            bool open = false;
            const bool known = g_r.door && ue_wrap::door::TryReadOpen(g_r.door, open);
            SetPhase(known && open ? kPhEnter : kPhBatter);
            g_r.doorHits = 0;
            g_r.nextDoorHit = ms + 300;
            if (!g_r.door) UE_LOGW("perfect_cell: no door_C within %.0f cm of the front door -- he goes in anyway", kDoorFindCm);
        }
        break;
    }
    case kPhBatter: {
        g_c.yaw = YawTo(g_c.pos, kFrontDoor);
        if (ms >= g_r.nextDoorHit) {
            g_r.nextDoorHit = ms + kDoorHitEveryMs;
            if (g_r.doorHits < kDoorHits) {
                static const uint8_t kSwings[] = {kAtk1, kAtk2, kHeavyAtk2};
                SetClip(kSwings[g_r.doorHits % 3], true);
                if (g_r.door && R::IsLiveByIndex(g_r.door, g_r.doorIdx))
                    ue_wrap::door::CallHit(g_r.door, ActorLive() ? g_c.actor : nullptr, kDoorHitDamage);
                ++g_r.doorHits;
            } else {
                if (g_r.door && R::IsLiveByIndex(g_r.door, g_r.doorIdx)) {
                    const bool opened = ue_wrap::door::CallDoorOpen(g_r.door, true);
                    UE_LOGI("perfect_cell: the front door gives way (doorOpen %d)", opened ? 1 : 0);
                }
                HostRandomLine();
                SetPhase(kPhEnter);
            }
        }
        break;
    }
    case kPhEnter: {
        // Through the broken door on foot, slowly, the aura on (every peer's TickCopy).
        if (BashDoors(ms) || ms < g_r.attackEnd) break;
        SetClip(kWalk);
        if (WalkPath(kPathInside, static_cast<int>(sizeof(kPathInside) / sizeof(kPathInside[0])), dtMs))
            SetPhase(kPhHunt);
        break;
    }
    case kPhHunt: {
        Target t;
        const bool have = NearestInside(g_c.pos, t);
        // A swing: it lands part-way through its clip, on whoever is still in reach.
        if (g_r.hitPending && ms >= g_r.hitAt) {
            g_r.hitPending = false;
            Target v;
            bool found = false;
            for (const Target& c : LivePlayers())
                if (c.slot == g_r.hitSlot) { v = c; found = true; }
            if (found && Dist3D(g_c.pos, Pt{v.at.x, v.at.y, v.at.z - 90.f}) <= kReachCm + 90.f) {
                HitPlayer(v, g_r.hitShove);
                HostRandomLine();
            }
        }
        if (BashDoors(ms)) break;
        if (ms < g_r.attackEnd || ms < g_r.tauntEnd) break;
        if (ms >= g_r.nextTaunt) {
            g_r.nextTaunt = ms + kTauntMinMs + static_cast<int64_t>(g_rng() % kTauntSpanMs);
            HostRandomLine();
            SetClip(kTaunt, true);
            g_r.tauntEnd = ms + static_cast<int64_t>(kClipDefs[kTaunt].seconds * 1000.f);
            break;
        }
        // Kam 12-10 (2): indoors he walks VERY slowly on the floor (no float, no dash), and stands when still.
        if (!have) {   // nobody inside: he walks back to the lobby
            if (Dist2D(g_c.pos, kLobby) > kStopCm) {
                SetClip(kWalk);
                NavWalk(kLobby, dtMs);
                g_c.pos = ClampToBase(g_c.pos);
            } else {
                SetClip(kStand);
            }
            break;
        }
        // Toward their feet (a capsule's centre is ~90 up), never outside the base.
        const Pt feet = ClampToBase(Pt{t.at.x, t.at.y, t.at.z - 90.f});
        const float d = Dist2D(g_c.pos, feet);
        if (d > kStopCm) {
            SetClip(kWalk);
            NavWalk(feet, dtMs);
            g_c.pos = ClampToBase(g_c.pos);
            break;
        }
        g_c.yaw = YawTo(g_c.pos, feet);
        if (ms < g_r.nextAttack) { SetClip(kStand); break; }
        const bool shove = g_rng() % kShoveOneIn == 0;
        static const uint8_t kLight[] = {kAtk1, kAtk2, kAtk3, kAtk4};
        const uint8_t clip = shove ? kHeavyAtk2 : kLight[g_rng() % 4];
        SetClip(clip, true);
        const int64_t len = static_cast<int64_t>(kClipDefs[clip].seconds * 1000.f);
        g_r.attackEnd = ms + len;
        g_r.hitAt = ms + len * 45 / 100;
        g_r.hitPending = true;
        g_r.hitShove = shove;
        g_r.hitSlot = t.slot;
        g_r.nextAttack = ms + kAttackEveryMs;
        break;
    }
    case kPhLeave: {
        if (inPhase < kLeaveLaughMs) break;
        // On foot while inside (the lobby, the door, the porch: the way out's first three points), floating after.
        if (g_r.pathIdx < 3) {
            if (BashDoors(ms) || ms < g_r.attackEnd) break;
            SetClip(kWalk);
            if (NavWalk(kPathOut[g_r.pathIdx], dtMs)) ++g_r.pathIdx;
            break;
        }
        SetClip(kFloatF);
        if (FollowPath(kPathOut, static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0])), kFlySpeed, dtMs)) {
            SetPhase(kPhFlyUp);
            g_r.flyStart = g_c.pos;
            SetClip(kFloatUp, true);
        }
        break;
    }
    case kPhFlyUp: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kFlyUpMs));
        g_c.pos.z = g_r.flyStart.z + (kFlyAwayZ - g_r.flyStart.z) * t * t;
        if (inPhase > 1300) SetClip(kFloat);
        if (t >= 1.f) {
            SetPhase(kPhEnded);
            Send(PoseNow(N::kCellOpEnd));
            EndLocal("he flew off");
        }
        break;
    }
    case kPhDie: {
        if (inPhase >= kKnockStartMs) SetClip(kKnockbackLoop);
        // The drift never carries him out through a wall: inside, a step that would leave the base is not taken.
        const float step = kDieDriftSpeed * static_cast<float>(dtMs) / 1000.f;
        const Pt next{g_c.pos.x + g_r.knockDx * step, g_c.pos.y + g_r.knockDy * step, g_c.pos.z};
        if ((!InBase(g_c.pos) || InBase(next)) && !StepBlocked(g_c.pos, next)) g_c.pos = next;
        if (inPhase >= kDieBlastMs) {
            SetPhase(kPhDead);   // every peer's copy bursts and is gone (TickCopy); the music fades
            HostDieBlast();
        }
        break;
    }
    case kPhDead: {
        if (inPhase >= kMusicFadeMs + 500) {
            SetPhase(kPhEnded);
            Send(PoseNow(N::kCellOpEnd));
            EndLocal("he was beaten");
        }
        break;
    }
    default:
        break;
    }
}

// HOST: the visit begins here and on every peer.
void HostStart(const char* why) {
    if (g_c.active) return;
    g_hover = HoverPoint();
    const Pt top{g_hover.x, g_hover.y, kDescendFromZ};
    BeginLocal(top, 0);
    g_r = Run{};
    g_nav = Nav{};
    g_c.yaw = kHoverYaw;
    SetPhase(kPhDescend);
    SetClip(kFloatDown, true);
    g_r.lastTickMs = NowMs();
    Send(PoseNow(N::kCellOpStart));
    UE_LOGI("perfect_cell: Perfect Cell's visit begins (%s), game day %d", why, GameDay());
}

// ---- the trigger (host) ----

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// The week he last came, per save: <mod data dir>/perfect_cell_days.txt (the name kept from the once-a-day rule), one
// "<save slot, UTF-8>\tw<week>" line a save, keyed on the slot the host's world was loaded from
// (save_transfer::HostSlot, the key the player profiles use too). An older "<slot>\t<day>" line (no 'w') is read as
// that day's week, so a save he came to under the daily rule keeps its week. A New Game with no slot yet is kept in
// memory only.
std::wstring FiredDaysFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\perfect_cell_days.txt";
}

std::vector<std::string> ReadFiredDayLines() {
    std::vector<std::string> lines;
    const std::wstring path = FiredDaysFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

int LoadFiredWeek() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return kNoWeek;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadFiredDayLines()) {
        if (l.compare(0, key.size(), key) != 0) continue;
        const char* v = l.c_str() + key.size();
        const bool isWeek = *v == 'w';
        const int n = std::atoi(isWeek ? v + 1 : v);
        const int week = isWeek ? n : (n >= 0 ? n / 7 : kNoWeek);
        UE_LOGI("perfect_cell: save '%ls' last had him in week %d%s", slot.c_str(), week,
                isWeek ? "" : " (an older day line)");
        return week;
    }
    return kNoWeek;
}

void StoreFiredWeek(int week) {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = FiredDaysFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadFiredDayLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + "w" + std::to_string(week) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok())
        UE_LOGW("perfect_cell: the week he came was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

// Both roles, every tick: a new world (in again after one went, or the host's save slot named again) forgets the
// last world's week and reads this one's, and arms the test start once.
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
    g_firedWeek = LoadFiredWeek();
    g_testInsideSince = 0;
    g_testNextPoll = 0;
    g_testDone = false;
}

bool IsCellTrack(void* radio) {
    std::wstring name, link;
    if (!ue_wrap::tv::ReadCurrent(radio, &name, &link, nullptr)) return false;
    const std::wstring all = Lower(name + L" " + link);
    return all.find(L"perfect cell") != std::wstring::npos || all.find(L"perfect_cell") != std::wstring::npos;
}

// A small blast where the radio stands, then the radio itself breaks (its own forceDestroy: sound, particles, gibs),
// and every client's copy of it is told to go. A null `radio` (a client's radio the host holds no copy of near its
// place): the blast at `at` alone.
void BlowRadio(void* radio, const Pt& radioAt) {
    const Pt at = radio ? PlaceOf(radio) : radioAt;
    // Never lethal: the damage is cut so nobody the blast can reach ends under the 30% floor (a client's max health
    // assumed, as for his swings). A capsule's half-height of margin, since its centre is what is measured. The force
    // and the look stay.
    float blastDamage = kBlastDamage;
    for (const Target& t : LivePlayers()) {
        if (Dist3D(at, t.at) > kBlastRadius + 90.f) continue;
        blastDamage = std::min(blastDamage, std::max(0.f, (t.frac - kHpFloor) * t.maxHp));
    }
    if (blastDamage < kBlastDamage)
        UE_LOGI("perfect_cell: the radio's blast damage cut to %.0f (a player in reach near the floor)", blastDamage);
    if (X::ResolveNow(X::Cls::Explosion)) {
        const float loc[3] = {at.x, at.y, at.z}, rot[3] = {0.f, 0.f, 0.f}, scale[3] = {1.f, 1.f, 1.f};
        const X::Params p{blastDamage, kBlastRadius, kBlastForce, 0.f, 0.f, false, false};
        void* blast = nullptr;
        {
            coop::explosion_sync::LaneSpawnScope scope;
            blast = X::SpawnDeferred(X::Cls::Explosion, loc, rot, scale, p, nullptr);
        }
        UE_LOGI("perfect_cell: the radio blows up at (%.0f, %.0f, %.0f) -- blast %p", at.x, at.y, at.z, blast);
    } else {
        UE_LOGW("perfect_cell: the explosion class did not resolve -- the radio breaks without a blast");
    }
    bool broke = false;
    for (void* c : radio ? R::FindObjectsByClass(L"comp_physicsImpact_C") : std::vector<void*>{}) {
        if (!c || !R::IsLive(c) || R::OuterOf(c) != radio) continue;
        if (void* fn = R::FindDispatchFunctionCached(R::ClassOf(c), L"forceDestroy")) {
            ue_wrap::ParamFrame f(fn);
            broke = f.valid() && ue_wrap::Call(c, f);
        }
        break;
    }
    if (!broke && radio && R::IsLive(radio)) broke = E::DestroyActor(radio);
    UE_LOGI("perfect_cell: the radio is %s", broke ? "gone" : "STILL THERE (neither forceDestroy nor a destroy ran)");
    N::CellEventPayload p{};
    p.op = N::kCellOpRadio;
    p.x = at.x;
    p.y = at.y;
    p.z = at.z;
    Send(p);
}

// HOST: the theme reached 0:19 on a radio (the host's own, or a client's by its kCellOpRadioReq): he comes, once per
// in-game week (Kam 12-10 (2)), and that radio blows up. `radio` may be null (a client's radio the host has no copy
// of near `at`). True when he came.
bool HostRadioStart(void* radio, const Pt& at, const char* why) {
    if (g_c.active) return false;
    // Vegeta's visit may be on: Cell wins (Kam 12-11) -- vegeta_drop sees him come, says VEG_EDGE 7 and flies off, and
    // leaves the world channels 0/1 to him. (Vegeta still never starts during Cell.)
    const int week = GameWeek();
    if (week < 0) {   // the day is not read: once a week cannot be kept, so he does not come
        static bool s_saidNoDay = false;
        if (!s_saidNoDay) {
            s_saidNoDay = true;
            UE_LOGW("perfect_cell: the theme reached 0:19 but the game day did not read -- he does not come");
        }
        return false;
    }
    if (week == g_firedWeek) {
        static int s_saidWeek = kNoWeek;
        if (s_saidWeek != week) {
            s_saidWeek = week;
            UE_LOGI("perfect_cell: the theme plays again in week %d (day %d) -- he came this week already", week,
                    GameDay());
        }
        return false;
    }
    g_firedWeek = week;
    StoreFiredWeek(week);
    BlowRadio(radio, at);
    HostStart(why);
    return true;
}

// The first radio here playing the theme 0:19-0:25 in.
void* CellRadioAtBlast() {
    for (void* radio : R::FindObjectsByClass(L"prop_radio_internet_C")) {
        if (!radio || !R::IsLive(radio) || R::NameStartsWith(R::NameOf(radio), L"Default__")) continue;
        if (ue_wrap::tv::IsPlaying(radio) != 1 || !IsCellTrack(radio)) continue;
        const double t = ue_wrap::tv::PlayTime(radio);
        if (t < kRadioBlastAtMs / 1000.0 || t > kRadioBlastAtMs / 1000.0 + 6.0) continue;
        return radio;
    }
    return nullptr;
}

// Both roles: the radio watch. The host runs it on its own radios; a client watches its own and asks the host
// (kCellOpRadioReq, at most once a radio's blast window), which keeps the once-a-week rule (Kam: "Client radio too").
void PollRadios(int64_t now, bool host) {
    if (now < g_nextRadioPoll) return;
    g_nextRadioPoll = now + kRadioPollMs;
    void* radio = CellRadioAtBlast();
    if (!radio) return;
    const Pt at = PlaceOf(radio);
    if (host) {
        HostRadioStart(radio, at, "the host's radio reached 0:19 of the theme");
        return;
    }
    if (now < g_nextRadioAsk) return;
    g_nextRadioAsk = now + 10000;   // past the 6 s window: one ask a play
    N::CellEventPayload p{};
    p.op = N::kCellOpRadioReq;
    p.x = at.x;
    p.y = at.y;
    p.z = at.z;
    Send(p);
    UE_LOGI("perfect_cell: this client's radio reached 0:19 of the theme at (%.0f, %.0f, %.0f) -- the host is asked",
            at.x, at.y, at.z);
}

// HOST: a client's radio reached 0:19: the host's own copy of that radio if it stands there, else the spot.
void HostRadioRequest(const Pt& at, uint8_t senderSlot) {
    if (g_c.active) return;
    void* best = nullptr;
    float bestD = kRadioMatchCm * 2.f;
    for (void* radio : R::FindObjectsByClass(L"prop_radio_internet_C")) {
        if (!radio || !R::IsLive(radio) || R::NameStartsWith(R::NameOf(radio), L"Default__")) continue;
        const float d = Dist3D(PlaceOf(radio), at);
        if (d < bestD) { bestD = d; best = radio; }
    }
    char why[64];
    std::snprintf(why, sizeof(why), "slot %u's radio reached 0:19 of the theme", static_cast<unsigned>(senderSlot));
    HostRadioStart(best, at, why);
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_CELL_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_testEnv)
            UE_LOGI("perfect_cell: VOTVCOOP_CELL_TEST=1 -- he comes once a player has been inside the base for %lld s",
                    static_cast<long long>(kTestInsideMs / 1000));
    }
    if (!g_testEnv || !g_worldIn || g_testDone) return;
    if (now < g_testNextPoll) return;
    g_testNextPoll = now + kTestPollMs;
    // Any player (the host's own or a puppet) with feet in a base box (a capsule's centre is ~90 over its feet).
    int insideSlot = -1;
    Pt insideAt{};
    for (const Target& t : LivePlayers()) {
        if (!InBox(kBaseBoxes[1], Pt{t.at.x, t.at.y, t.at.z - 90.f})) continue;   // the signal room only
        insideSlot = t.slot;
        insideAt = t.at;
        break;
    }
    if (insideSlot < 0) {
        if (g_testInsideSince != 0) {
            g_testInsideSince = 0;
            UE_LOGI("perfect_cell: VOTVCOOP_CELL_TEST -- nobody inside the base now, the test start waits again");
        }
        return;
    }
    if (g_testInsideSince == 0) {
        g_testInsideSince = now;
        UE_LOGI("perfect_cell: VOTVCOOP_CELL_TEST armed -- slot %d is inside the base at (%.0f, %.0f, %.0f), he comes "
                "in %lld s if someone stays inside",
                insideSlot, insideAt.x, insideAt.y, insideAt.z, static_cast<long long>(kTestInsideMs / 1000));
        return;
    }
    if (now - g_testInsideSince < kTestInsideMs) return;
    g_testDone = true;
    UE_LOGI("perfect_cell: VOTVCOOP_CELL_TEST fires -- a player was inside the base for %lld ms (slot %d now)",
            static_cast<long long>(now - g_testInsideSince), insideSlot);
    HostStart("VOTVCOOP_CELL_TEST");
}

// ---- a player's swing (every peer, its own player) ----

void OnAttackPost(const SG::Call& call) {
    // The same swing may strike Vegeta (his visit has no watch of its own: this one is shared).
    if (call.object && coop::players::Registry::Get().IsLocal(call.object)) coop::vegeta_drop::OnLocalSwing(call.object);
    // And a scare (Kam 12-12: Goku beats the Krampus, the Shadow Figura, the Insomniac).
    if (call.object && coop::players::Registry::Get().IsLocal(call.object)) coop::scare_fights::OnLocalSwing(call.object);
    // And the Big Roach (Kam 12-13: any player's crowbar or fist).
    if (call.object && coop::players::Registry::Get().IsLocal(call.object)) coop::roach_entity::OnLocalSwing(call.object);
    if (!g_c.active || !call.object || !coop::players::Registry::Get().IsLocal(call.object)) return;
    const Pt me = PlaceOf(call.object);
    const Pt chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (Dist3D(me, chest) > kPlayerHitReachCm) return;
    if (IsHost()) {
        HostStruck(coop::players::Registry::Get().LocalPeerId(), true, "the host's player");
    } else {
        N::CellEventPayload p{};
        p.op = N::kCellOpHit;
        Send(p);
    }
}

void DestroyNearestRadio(const Pt& at) {
    void* best = nullptr;
    float bestD = kRadioMatchCm * 2.f;   // the same reach the host matched the request with
    for (void* radio : R::FindObjectsByClass(L"prop_radio_internet_C")) {
        if (!radio || !R::IsLive(radio) || R::NameStartsWith(R::NameOf(radio), L"Default__")) continue;
        const float d = Dist3D(PlaceOf(radio), at);
        if (d < bestD) { bestD = d; best = radio; }
    }
    if (best) E::DestroyActor(best);
    UE_LOGI("perfect_cell: the host's radio blew up -- this peer's copy %s", best ? "destroyed" : "was already gone");
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched) return;
    g_watched = true;
    if (!SG::WatchName(kRowAttack, kTagAttack, nullptr, &OnAttackPost))
        UE_LOGW("perfect_cell: the attack watch was refused -- a player's swing does not make him flinch");
}

void Tick() {
    HV::SetStory("cell", g_c.active);   // hero_voice's story priority: his visit owns the voices while it runs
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
            PollTest(now);
            PollRadios(now, true);
        } else {
            HostRun(dt);
            if (g_c.active && now - g_c.lastPoseAt >= kPoseEveryMs) {
                g_c.lastPoseAt = now;
                Send(PoseNow(N::kCellOpPose));
            }
        }
    }
    if (!host && !g_c.active && g_worldIn) PollRadios(now, false);
    if (!g_c.active) return;
    // The world went (a level change, the menu): no local player for a while, not a respawn's moment.
    static int64_t s_noLocalSince = 0;
    if (!coop::players::Registry::Get().Local()) {
        if (s_noLocalSince == 0) s_noLocalSince = now;
        if (now - s_noLocalSince > 5000) {
            s_noLocalSince = 0;
            if (host) Send(PoseNow(N::kCellOpEnd));
            EndLocal("the world unloaded");
        }
        return;
    }
    s_noLocalSince = 0;
    // His copy went with a world (a level change mid-visit): made again where he is, the event state with it (not
    // once he is beaten and gone).
    if (!ActorLive() && !g_c.spawnTried && g_c.phase != kPhDead) SpawnCopy(g_c.pos);
    TickCopy(dt, host);
    TickMusic(now);
}

void OnCue(const coop::net::CellEventPayload& p, uint8_t senderSlot) {
    auto* s = Sess();
    if (!s) return;
    const bool placeOk = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw) &&
                         std::fabs(p.x) <= 1e7f && std::fabs(p.y) <= 1e7f && std::fabs(p.z) <= 1e7f;
    if (s->role() == N::Role::Host) {
        if (senderSlot == 0xFF) return;
        if (p.op == N::kCellOpHit) {
            char who[24];
            std::snprintf(who, sizeof(who), "slot %u", static_cast<unsigned>(senderSlot));
            HostStruck(senderSlot, false, who);
        } else if (p.op == N::kCellOpRadioReq && placeOk) {
            HostRadioRequest(Pt{p.x, p.y, p.z}, senderSlot);
        }
        return;
    }
    if (!placeOk || p.clip >= kClips) return;
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kCellOpRadio:
        DestroyNearestRadio(at);
        return;
    case N::kCellOpReward:
        RewardLine();
        return;
    case N::kCellOpEnd:
        g_c.phase = kPhEnded;
        EndLocal("the host's visit ended");
        return;
    case N::kCellOpStart:
    case N::kCellOpPose:
    case N::kCellOpVoice:
        break;
    default:
        return;
    }
    if (!g_c.active) {
        if (p.phase == kPhDead || p.phase == kPhEnded) return;   // a late look at a beaten/ended Cell: nothing to show
        BeginLocal(at, p.eventMs);
        g_c.pos = at;
        g_c.yaw = p.yaw;
    } else {
        // The host's clock: drift past half a second is taken.
        const int64_t start = NowMs() - static_cast<int64_t>(p.eventMs);
        if (std::llabs(start - g_c.startAt) > 500) g_c.startAt = start;
    }
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy(at);
    g_c.target = at;
    g_c.targetYaw = p.yaw;
    g_c.phase = p.phase;
    g_c.clip = p.clip;
    g_c.clipSeq = p.clipSeq;
    if (p.op == N::kCellOpVoice) {
        g_c.pos = at;   // the line comes from where he is
        PlayLine(static_cast<Ev>(p.voiceKind), p.voicePick);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded || g_c.phase == kPhDead) return;
    Send(PoseNow(N::kCellOpStart), slot);
    UE_LOGI("perfect_cell: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    // A host whose last client left: the session lives on (net_pump's all-peers-gone path), and so does his visit.
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_nav = Nav{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }
bool Leaving() { return g_c.active && (g_c.phase == kPhLeave || g_c.phase == kPhFlyUp); }

}  // namespace coop::perfect_cell
