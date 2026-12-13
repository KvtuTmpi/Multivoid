// coop/world/yamcha_visit.cpp -- see coop/world/yamcha_visit.h.
//
// Reused (template rule): teto_visit as it stands -- the copy (a SkeletalMeshActor wearing a pak mesh, PlayAnimation one
// clip at a time with SetPlayRate, the feet offset from the bounds, collision off, visitor_light), the host's pose
// stream at ~10 Hz on StoryEvent and a client's easing toward it, the join replay, the world-unload end, the line player
// (chatter.tsv rows through FindEventLine, the visitor's lines at his copy with ChatPlayAt / ChatMoveAt -- the calls
// louder and base-wide -- a hero's at that body with ChatPlay as a story line, the subtitle a transient chat_feed line
// within earshot), the line queue, the story priority, the live-player list, the base's boxes and perimeter, the front
// door and its door spot, the floor trace, the night roll of a day block, the per-save file (save_transfer::HostSlot,
// atomic_file) and the VOTVCOOP_*_TEST start; teto's bread on a hand bone (engine_attach's socket snap) for his
// bottle. vegeta_drop's: the mesh and clips loaded from a pak path by name (its Kakarot rip pipeline, the same
// A_<Name>_<Clip> names), the fly-in from 300 m (FlyLoop, then FloatDown over the spot), the FloatUp and the t^2 fly-out
// with its numbers, Smooth, the -90 yaw of the Kakarot meshes. New here: the gamemode's wakeup() on every peer.

#include "coop/world/yamcha_visit.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_drive_host.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/flight23_entity.h"
#include "coop/world/roach_entity.h"
#include "coop/world/majin_buu.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/teto_visit.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_light.h"

#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_bones.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_physics.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/votv_lib.h"
#include "ue_wrap/world/world_singleton.h"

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

namespace coop::yamcha_visit {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;

// ---- the assets (the yamcha pak, mounted at /Game/Mods/VOTVCoop/yamcha/) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/yamcha/SK_Yamcha.SK_Yamcha";
constexpr const wchar_t* kAnimDir = L"/Game/Mods/VOTVCoop/yamcha/A_Yamcha_";
enum Clip : uint8_t {
    kStand, kStandSad, kSitStart, kSitLoop, kSitEnd, kTalk, kHand, kFloat, kFloatUp, kFloatDown, kFlyLoop, kLand,
    kTaunt, kClips
};
struct ClipDef { const wchar_t* name; float seconds; bool loop; };
// Lengths from the pak's own import (u7_rips README, 30 fps).
const ClipDef kClipDefs[kClips] = {
    {L"Stand", 2.0f, true},     {L"StandV01Loop", 2.0f, true}, {L"SitStart", 1.13f, false}, {L"SitLoop", 1.27f, true},
    {L"SitEnd", 1.9f, false},   {L"TalkLoop", 4.0f, true},     {L"Hand", 2.0f, false},      {L"Float", 1.33f, true},
    {L"FloatUp", 1.3f, false},  {L"FloatDown", 1.3f, false},   {L"FlyLoop", 1.93f, true},   {L"Land", 0.47f, false},
    {L"Taunt", 0.43f, false},
};
// His bottle: the pak's green glass bottle (40.6 cm, pivot at its base) on AttachPoint_r, at Kakarot's
// eff_attachpoint_r offset (that socket is on the shared Cpl001p1 skeleton, not in the cooked one).
constexpr const wchar_t* kBottlePath = L"/Game/Mods/VOTVCoop/yamcha/SM_YamchaBottle.SM_YamchaBottle";
constexpr const wchar_t* kHandBone = L"AttachPoint_r";
constexpr float kBottleScale = 0.6f;
const ue_wrap::FVector kBottleLoc{6.89f, -2.57f, -6.06f};
const ue_wrap::FRotator kBottleRot{-24.76f, -5.92f, -168.47f};
// His empties (Kam 12-12: "drop a ton of beer bottles around like a slob"): the game's own beer, as its empty (the
// `trash` row an emptied prop_snack_beer_C turns into), tossed from his hand. Real props: the host's birth goes out to
// every peer, they can be picked up, and they stay after he leaves.
constexpr const wchar_t* kBeerPath = L"/Game/objects/prop_snack_beer.prop_snack_beer_C";
constexpr int kEmptiesMax = 10;                         // a long visit cannot flood the base
constexpr int kEmptiesAtLeave = 3;                      // kept back for his going
constexpr int64_t kEmptyFirstMs = 8000;                 // after he lands
constexpr int64_t kEmptyMinMs = 20000, kEmptyMaxMs = 40000;
constexpr float kEmptyOverGroundCm = 40.f;              // remover_drill: a beer bottle born at floor height falls through
constexpr float kEmptyClearCm = 15.f;                   // birth point kept this far off a wall/door the hand reaches into
constexpr int64_t kEmptyWatchMs = 15000;                // the safety net watches each empty this long
constexpr float kEmptyLostCm = 150.f;                   // ...and calls it lost this far under the floor at its XY
constexpr float kEmptyRescueCm = 20.f;                  // ...and puts it back this far over that floor

// ---- his body ----
constexpr float kChestAboveFeet = 140.f;     // ~1.89 m tall
constexpr float kYawOffset = -90.f;          // the Kakarot meshes face +Y: the actor turns -90
constexpr float kTurnDegS = 200.f;

// ---- the places (teto_visit's) ----
struct Pt { float x, y, z; };
constexpr Pt kFrontDoor = {125.f, 696.f, 6233.f};
constexpr Pt kDoorSpot = {245.f, 860.f, 6245.f};
constexpr Pt kYard = {900.f, 1500.f, 6260.f};   // the door path's far end: he comes from (and leaves toward) that side
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 6600.f},
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 6600.f},
};
constexpr float kPerimeterMarginCm = 6000.f;
constexpr float kPerimeterZMin = 5600.f, kPerimeterZMax = 7600.f;

// ---- the flight (vegeta_drop's numbers) ----
constexpr float kFlyInFromCm = 30000.f, kFlyInUpCm = 4000.f, kHoverUpCm = 300.f, kFlySpeed = 2500.f;
constexpr int64_t kDescendMs = 1600;
constexpr int64_t kFloatUpMs = 1333;
constexpr float kFloatUpCm = 150.f;
constexpr int64_t kFlyOutMs = 9000;
constexpr float kFlyOutUpCm = 9000.f, kFlyOutAwayCm = 30000.f;

// ---- the wait ----
constexpr float kMeetCm = 400.f;             // Kam: "within ~4 m"
constexpr float kMeetDzCm = 300.f;
constexpr float kLookCm = 800.f;
constexpr int64_t kScanMs = 250;
constexpr int64_t kFirstCallMs = 1500;
constexpr int64_t kCallMinMs = 40000, kCallMaxMs = 60000;
constexpr int64_t kWaitLineMinMs = 40000, kWaitLineMaxMs = 70000;   // Kam: "YAM_WAIT every 40-70 s"
constexpr float kCallGain = 1.3f;
constexpr float kCallRangeCm = 8000.f;
constexpr int64_t kWaitMs = 10 * 60 * 1000;  // Kam: "~10 min"
constexpr int64_t kTestWaitMs = 90000;
constexpr int64_t kLineGapMs = 400;
constexpr float kHearCm = 3000.f;
constexpr int64_t kWakeGapMs = 3000;

// ---- the rule ----
constexpr const char* kGokuPrefix = "goku_kakarot_";
constexpr const char* kJackPrefix = "bl2_handsomejack_";
constexpr const char* kMikuPrefix = "hatsune_miku";
constexpr int kHourFrom = 21, kHourTo = 24;
constexpr int64_t kPollMs = 2000;
constexpr int64_t kTestAfterMs = 20000;
constexpr int64_t kVisitCapMs = 25 * 60 * 1000;
constexpr int64_t kPoseEveryMs = 100;
constexpr int kTalks = 4;

const char* const kSceneIds[] = {"YAM_CALL",     "YAM_WAIT",    "YAM_GIVEUP",  "YD_JACK_GET", "YD_JACK_OUT",
                                 "YD_JACK_NONE", "YD_MIKU_GET", "YD_MIKU_OUT", "YD_MIKU_NONE", "YAM_R_GET",
                                 "YAM_R_OUT",    "YAM_R_NONE",  "YAM_TALK_1",  "YAM_TALK_2",  "YAM_TALK_3",
                                 "YAM_TALK_4",   "YAM_BYE"};
static_assert(sizeof(kSceneIds) / sizeof(kSceneIds[0]) == N::kYamSceneLast + 1, "one chatter.tsv id per scene");

enum Phase : uint8_t { kPhNone = 0, kPhFlyIn, kPhDescend, kPhWait, kPhAnswer, kPhWaitGoku, kPhTalk, kPhBye, kPhGiveUp,
                       kPhFloatUp, kPhFlyOut, kPhEnded };
bool Flying(uint8_t ph) { return ph == kPhFlyIn || ph == kPhDescend || ph == kPhFloatUp || ph == kPhFlyOut; }

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
float Smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

// The game's event state while he is here. He brings no music of his own, so the game's event track is left on
// (Perfect Cell and Buu, with their own, pass true).
constexpr bool kEventTrackOff = false;

// ---- this peer's copy of him (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    void* bottle = nullptr;
    int32_t bottleIdx = -1;
    float feetOffset = 0.f;
    uint8_t phase = kPhNone;
    uint8_t shownClip = 0xFF, shownSeq = 0;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    uint8_t clip = kFlyLoop, clipSeq = 0;
    int64_t lastPoseAt = 0;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool placedVoice = false;
    bool eventSet = false;        // setEvent(true) ran on his actor (Perfect Cell's way)
    uint8_t gokuSlot = 0xFF;
    int64_t lastWakeAt = 0;
};
Copy g_c;
ue_wrap::GcPin g_meshPin, g_bottlePin;
ue_wrap::GcPin g_animPins[kClips];
void* g_anims[kClips] = {};
int32_t g_animIdx[kClips] = {};
bool g_animsLoaded = false;

// ---- the host's run of him ----
struct Step { uint8_t scene; uint8_t order; uint8_t speaker; };
struct Run {
    int64_t phaseAt = 0;
    std::vector<Step> queue;
    int64_t lineFreeAt = 0;
    int64_t nextScan = 0, nextCall = 0, nextWaitLine = 0, clipBackAt = 0;
    int lastCall = -1, lastWait = -1;
    int64_t waitUntil = 0;
    uint8_t branch = N::kYamBranchNone;
    Pt land{}, hover{}, from{}, upFrom{};
    float awayX = 1.f, awayY = 0.f;
    int talk = 0;                 // 0..3: YAM_TALK_(talk+1)
    bool persist = true;
    int empties = 0;              // beer empties he dropped this visit (kEmptiesMax at most)
    int64_t nextEmpty = 0;        // 0 until he lands
};
Run g_r;

// HOST trigger state
int g_doneWindow = -1;
int g_nextTalk = 0;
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
float Dist3D(const Pt& a, const Pt& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
float YawTo(const Pt& from, const Pt& to) { return std::atan2(to.y - from.y, to.x - from.x) * 180.f / 3.14159265f; }
Pt PlaceOf(void* actor) {
    ue_wrap::FVector v{};
    if (actor) E::TryGetActorLocation(actor, v);
    return {v.X, v.Y, v.Z};
}

bool InBox(const Box& b, const Pt& p) {
    return p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1 && p.z >= b.z0 && p.z <= b.z1;
}
bool InBase(const Pt& p) {
    for (const Box& b : kBaseBoxes)
        if (InBox(b, p)) return true;
    return false;
}
bool InPerimeter(const Pt& p) {
    if (!(p.z >= kPerimeterZMin && p.z <= kPerimeterZMax)) return false;
    for (const Box& b : kBaseBoxes) {
        if (InBox(b, p)) return true;
        const float dx = std::max({b.x0 - p.x, 0.f, p.x - b.x1});
        const float dy = std::max({b.y0 - p.y, 0.f, p.y - b.y1});
        if (dx * dx + dy * dy <= kPerimeterMarginCm * kPerimeterMarginCm) return true;
    }
    return false;
}

// ---- the lines (chatter.tsv) ----
bool FindRow(uint8_t scene, int order, coop::hero_chatter::EventLine& row) {
    return scene <= N::kYamSceneLast && coop::hero_chatter::FindEventLine(kSceneIds[scene], order, row);
}
int SceneLines(uint8_t scene) {
    int n = 0;
    coop::hero_chatter::EventLine row;
    while (n < 20 && FindRow(scene, n + 1, row)) ++n;
    return n;
}
std::string RoleOf(uint8_t scene, int order) {
    coop::hero_chatter::EventLine row;
    return FindRow(scene, order, row) && !row.role.empty() ? row.role : std::string("YAMCHA");
}
std::string SpeakerName(const std::string& role) {
    if (role == "YAMCHA") return "Yamcha";
    if (role == "GOKU") return "Goku";
    if (role == "JACK") return "Jack";
    if (role == "MIKU") return "Miku";
    return role;
}
const std::string& SkinOf(int slot, bool local) {
    return local ? coop::local_body::LocalSkinName() : coop::player_handshake::SkinForSlot(slot);
}
bool IsGokuSkin(const std::string& s) { return s.rfind(kGokuPrefix, 0) == 0; }

// ---- the players ----
struct Target { int slot = -1; bool local = false; void* body = nullptr; Pt at{}; };
std::vector<Target> LivePlayers() {
    std::vector<Target> out;
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me)) out.push_back(Target{reg.LocalPeerId(), true, me, PlaceOf(me)});
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a)) continue;
        out.push_back(Target{slot, false, a, PlaceOf(a)});
    }
    return out;
}
bool BodyAt(int slot, Pt& out) {
    for (const Target& t : LivePlayers())
        if (t.slot == slot) { out = t.at; return true; }
    return false;
}

// ---- the wake-up (every peer) ----
// The game's own end of a sleep, so his arrival and his calls wake whoever sleeps here.
void WakeHere(const char* why) {
    const int64_t now = NowMs();
    if (now - g_c.lastWakeAt < kWakeGapMs) return;
    if (!ue_wrap::sleep::EnsureResolved() || !ue_wrap::sleep::IsSleeping()) return;
    g_c.lastWakeAt = now;
    const bool ok = ue_wrap::sleep::CallWakeup();
    UE_LOGI("yamcha_visit: woke this player (%s)%s", why, ok ? "" : " -- the gamemode's wakeup() did not run");
}

// ---- the copy ----
bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }
bool BottleLive() { return g_c.bottle && R::IsLiveByIndex(g_c.bottle, g_c.bottleIdx); }

void LoadAnims() {
    if (g_animsLoaded) return;
    g_animsLoaded = true;
    int ok = 0;
    for (int i = 0; i < kClips; ++i) {
        const std::wstring name = kClipDefs[i].name;
        const std::wstring path = std::wstring(kAnimDir) + name + L".A_Yamcha_" + name;
        void* a = ue_wrap::asset_load::LoadObjectByPath(path.c_str());
        if (!a || !R::IsLive(a)) { g_anims[i] = nullptr; continue; }
        g_animPins[i].Pin(a);
        g_anims[i] = a;
        g_animIdx[i] = R::InternalIndexOf(a);
        ++ok;
    }
    UE_LOGI("yamcha_visit: %d of %d of his clips loaded", ok, static_cast<int>(kClips));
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
    if (!s_fn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) s_fn = R::FindFunction(cls, L"PlayAnimation");
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", anim)) return false;
    f.Set<bool>(L"bLooping", kClipDefs[clip].loop);
    return ue_wrap::Call(g_c.comp, f);
}

void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
}

// An actor's relative place under its attach parent (AActor::K2_SetActorRelativeLocation / Rotation).
void SetRelative(void* actor, const ue_wrap::FVector& loc, const ue_wrap::FRotator& rot) {
    static void* s_loc = nullptr;
    static void* s_rot = nullptr;
    if (!s_loc || !s_rot) {
        if (void* cls = R::FindClass(L"Actor")) {
            if (!s_loc) s_loc = R::FindFunction(cls, L"K2_SetActorRelativeLocation");
            if (!s_rot) s_rot = R::FindFunction(cls, L"K2_SetActorRelativeRotation");
        }
    }
    if (s_loc) {
        ue_wrap::ParamFrame f(s_loc);
        if (f.valid() && f.SetRaw(L"NewRelativeLocation", &loc, sizeof(loc))) ue_wrap::Call(actor, f);
    }
    if (s_rot) {
        ue_wrap::ParamFrame f(s_rot);
        if (f.valid() && f.SetRaw(L"NewRelativeRotation", &rot, sizeof(rot))) ue_wrap::Call(actor, f);
    }
}

// His bottle on his right hand's prop bone (teto's bread: a StaticMeshActor snapped to the bone), then Kakarot's
// eff_attachpoint_r offset under it.
void SpawnBottle() {
    if (BottleLive() || !ActorLive()) return;
    static bool s_failSaid = false;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kBottlePath);
    void* cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || R::ClassNameOf(mesh) != L"StaticMesh" || !cls) {
        if (!s_failSaid) { s_failSaid = true; UE_LOGW("yamcha_visit: the bottle %ls did not load -- no bottle", kBottlePath); }
        return;
    }
    g_bottlePin.Pin(mesh);
    void* b = E::SpawnActor(cls, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 100.f});
    void* comp = b ? E::GetStaticMeshComponent(b) : nullptr;
    if (!b || !comp) {
        if (b) E::DestroyActor(b);
        return;
    }
    E::SetComponentMobility(comp, 2);
    E::SetStaticMesh(comp, mesh);
    E::SetActorEnableCollision(b, false);
    if (!E::AttachActorToComponentSocket(b, g_c.comp, kHandBone)) {
        if (!s_failSaid) { s_failSaid = true; UE_LOGW("yamcha_visit: the bottle did not attach to %ls", kHandBone); }
        E::DestroyActor(b);
        return;
    }
    SetRelative(b, kBottleLoc, kBottleRot);
    E::SetActorScale3D(b, ue_wrap::FVector{kBottleScale, kBottleScale, kBottleScale});   // the attach keeps world scale
    g_c.bottle = b;
    g_c.bottleIdx = R::InternalIndexOf(b);
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || !R::IsLive(mesh)) {
        g_c.spawnTried = true;   // a missing pak does not come back by trying again
        UE_LOGW("yamcha_visit: his mesh %ls did not load -- yamcha.pak is missing; the visit runs unseen", kMeshPath);
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("yamcha_visit: his copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);
    ue_wrap::FVector o{}, ext{};
    g_c.feetOffset = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) g_c.feetOffset = at.z - (o.Z - ext.Z);
    LoadAnims();
    g_c.shownClip = 0xFF;
    PlaceActor(feet, g_c.yaw);
    coop::visitor_light::Attach(actor, comp, kChestAboveFeet, g_c.feetOffset, 1.f, kYawOffset);
    SpawnBottle();
    // Kam 12-12: the game's event state (its event music and behaviour), on his actor as Perfect Cell's is: a fresh
    // copy after a level change sets it again.
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, kEventTrackOff, actor);
    UE_LOGI("yamcha_visit: his copy is made (%p), %.0f cm tall, feet %.0f cm under its origin, event state set %d",
            actor, 2.f * ext.Z, g_c.feetOffset, g_c.eventSet ? 1 : 0);
}

void BeginLocal(const Pt& at, uint32_t eventMs) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = at;
    SpawnCopy(at);
    WakeHere("Yamcha is coming");
    UE_LOGI("yamcha_visit: the visit began here at %u ms of its clock", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    if (g_c.placedVoice) HV::ChatStopAt();
    if (BottleLive()) E::DestroyActor(g_c.bottle);
    const bool eventCleared =
        ActorLive() && g_c.eventSet && ue_wrap::votv_lib::SetEvent(false, kEventTrackOff, g_c.actor);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    UE_LOGI("yamcha_visit: the visit ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    g_c = Copy{};
}

// Plays line `order` of `scene` here: his at his copy (a call louder and base-wide), a hero's (GOKU, JACK, MIKU) at
// `speaker`'s body; the subtitle within earshot. Returns the line's length in ms; 0 when this peer has no such row.
int PlayLine(uint8_t scene, int order, uint8_t speaker) {
    coop::hero_chatter::EventLine row;
    if (scene > N::kYamSceneLast || !FindRow(scene, order, row)) {
        UE_LOGW("yamcha_visit: no chatter.tsv row %s %d here -- skipped",
                scene <= N::kYamSceneLast ? kSceneIds[scene] : "?", order);
        return 0;
    }
    const bool visitor = speaker == N::kStorySpeakerVisitor;
    const bool call = scene == N::kYamSceneCall;
    if (call) WakeHere("his call");
    const std::string role = row.role.empty() ? std::string("YAMCHA") : row.role;
    auto& reg = coop::players::Registry::Get();
    const bool localSpeaker = !visitor && speaker == reg.LocalPeerId();
    Pt at{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet};
    if (!visitor) BodyAt(speaker, at);
    int ms = row.durMs > 0 ? row.durMs : 0;
    bool played = false;
    if (row.hasClip) {
        const int clipMs = HV::ChatLoad(row.file, row.path);
        if (clipMs > 0) {
            if (ms <= 0) ms = clipMs;
            if (visitor) {
                played = call ? HV::ChatPlayAt(row.file, at.x, at.y, at.z, kCallGain, kCallRangeCm)
                              : HV::ChatPlayAt(row.file, at.x, at.y, at.z);
                g_c.placedVoice = played;
            } else {
                played = HV::ChatPlay(row.file, speaker, localSpeaker, true);
            }
        }
    }
    if (ms <= 0) ms = std::clamp(static_cast<int>(row.text.size()) * 60 + 800, 1800, 9000);
    bool near = localSpeaker && !row.text.empty();
    if (!near && !row.text.empty()) {
        void* me = reg.Local();
        near = me && R::IsLive(me) && Dist3D(PlaceOf(me), at) <= (call ? kCallRangeCm : kHearCm);
    }
    if (near) coop::chat_feed::Push(SpeakerName(role) + ": " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("yamcha_visit: %s line %d by %s (speaker %u)%s, %d ms", kSceneIds[scene], order, role.c_str(),
            static_cast<unsigned>(speaker), played ? " (voiced)" : " (subtitle only)", ms);
    return ms;
}

void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();
    if (!ActorLive() && g_c.actor) {
        UE_LOGW("yamcha_visit: his copy is gone from the world -- made again");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;   // the event state went with the world; the new copy sets it again
        g_c.bottle = nullptr;
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!host) {
        const float d = Dist3D(g_c.pos, g_c.target);
        const float k = d > 1500.f && !Flying(g_c.phase) ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * 10.f);
        g_c.pos.x += (g_c.target.x - g_c.pos.x) * k;
        g_c.pos.y += (g_c.target.y - g_c.pos.y) * k;
        g_c.pos.z += (g_c.target.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
    }
    PlaceActor(g_c.pos, g_c.yaw);
    if (ActorLive() && !BottleLive()) SpawnBottle();
    if (g_c.clip != g_c.shownClip || g_c.clipSeq != g_c.shownSeq) {
        if (PlayClip(g_c.clip) || !ActorLive()) {
            g_c.shownClip = g_c.clip;
            g_c.shownSeq = g_c.clipSeq;
        }
    }
    if (g_c.placedVoice) HV::ChatMoveAt(g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet);
}

// ---- the wire ----
N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventYamcha;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = g_c.clip;
    p.clipSeq = g_c.clipSeq;
    p.speaker = g_c.gokuSlot;
    p.scene = g_r.branch;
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

// The clip he stands in while he waits: sitting once an answer sent him to wait for Goku, the sad idle before.
uint8_t IdleClip() { return g_c.phase == kPhWaitGoku ? kSitLoop : g_c.phase == kPhTalk ? kTalk : kStandSad; }

void SetClip(uint8_t clip, bool restart = false) {
    if (clip == g_c.clip && !restart) return;
    g_c.clip = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;
    g_r.clipBackAt = kClipDefs[clip].loop ? 0 : EventMs() + static_cast<int64_t>(kClipDefs[clip].seconds * 1000.f);
}

void SetPhase(uint8_t ph) {
    g_c.phase = ph;
    g_r.phaseAt = EventMs();
    g_c.lastPoseAt = 0;
    UE_LOGI("yamcha_visit: phase %u at %lld ms", static_cast<unsigned>(ph), static_cast<long long>(g_r.phaseAt));
}

int HostLine(const Step& st) {
    const int ms = PlayLine(st.scene, st.order, st.speaker);
    N::StoryEventPayload p = PoseNow(N::kStoryOpLine);
    p.scene = st.scene;
    p.order = st.order;
    p.speaker = st.speaker;
    Send(p);
    return ms;
}

bool TickLines(int64_t ms) {
    if (ms < g_r.lineFreeAt) return true;
    if (g_r.queue.empty()) return false;
    const Step st = g_r.queue.front();
    g_r.queue.erase(g_r.queue.begin());
    const int len = HostLine(st);
    g_r.lineFreeAt = ms + len + kLineGapMs;
    return true;
}
bool LineFree(int64_t ms) { return ms >= g_r.lineFreeAt && g_r.queue.empty(); }

// HOST: every line of `scene`, a GOKU row at the Goku's body, a JACK / MIKU row at `heroSlot`'s, the rest at his copy.
void QueueScene(uint8_t scene, int heroSlot = -1) {
    const int n = SceneLines(scene);
    for (int i = 1; i <= n; ++i) {
        const std::string role = RoleOf(scene, i);
        uint8_t sp = N::kStorySpeakerVisitor;
        if (role == "GOKU" && g_c.gokuSlot < coop::players::kMaxPeers) sp = g_c.gokuSlot;
        else if ((role == "JACK" || role == "MIKU") && heroSlot >= 0) sp = static_cast<uint8_t>(heroSlot);
        g_r.queue.push_back(Step{scene, static_cast<uint8_t>(i), sp});
    }
    if (n <= 0) UE_LOGW("yamcha_visit: no %s rows in chatter.tsv -- that scene is skipped", kSceneIds[scene]);
}
// HOST: one line of `scene` at random (never `last` again when there are two or more), by `speaker`.
int QueueOne(uint8_t scene, uint8_t speaker, int last = -1) {
    const int n = SceneLines(scene);
    if (n <= 0) {
        UE_LOGW("yamcha_visit: no %s rows in chatter.tsv -- skipped", kSceneIds[scene]);
        return -1;
    }
    int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n)) + 1;
    if (n > 1 && pick == last) pick = pick % n + 1;
    g_r.queue.push_back(Step{scene, static_cast<uint8_t>(pick), speaker});
    return pick;
}

// ---- the host's run ----

float TurnToward(float yaw, float want, int64_t dtMs) {
    const float d = std::fmod(want - yaw + 540.f, 360.f) - 180.f;
    const float step = kTurnDegS * static_cast<float>(dtMs) / 1000.f;
    return std::fabs(d) <= step ? want : yaw + (d > 0 ? step : -step);
}

bool GroundZ(const Pt& p, float& z) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statDyn[] = {0, 1};
    void* bodies[coop::players::kMaxPeers];
    const int nBodies = coop::players::Registry::Get().LiveBodies(bodies, coop::players::kMaxPeers);
    ue_wrap::trace::Hit h;
    const ue_wrap::FVector a{p.x, p.y, p.z + 150.f}, b{p.x, p.y, p.z - 400.f};
    if (ue_wrap::trace::LineHitForObjects(ctx, a, b, statDyn, 2, bodies, nBodies, &h) && h.blocked &&
        h.normal.Z >= 0.7f && std::isfinite(h.point.Z)) {
        z = h.point.Z;
        return true;
    }
    return false;
}

// ---- his empties (HOST) ----
// What an emptied beer becomes, read from the game: prop_snack_beer_C's `trash` row and the class its list_props row
// names (a plain prop_C when none), as prop_snack_c's own empty-out spawns it. When that does not read, the beer
// itself, opened with no uses left. Resolved once.
struct EmptyKind {
    bool tried = false;
    void* cls = nullptr;
    int32_t nameOff = -1, usesOff = -1, openOff = -1;
    R::FName name{0, 0};
};
EmptyKind g_empty;
ue_wrap::GcPin g_beerPin;

bool ResolveEmpty() {
    if (g_empty.tried) return g_empty.cls != nullptr;
    g_empty.tried = true;
    void* beer = ue_wrap::asset_load::LoadObjectByPath(kBeerPath);
    void* cdo = beer ? R::FindClassDefaultObject(L"prop_snack_beer_C") : nullptr;
    if (!beer || !cdo) {
        UE_LOGW("yamcha_visit: prop_snack_beer_C did not load -- he drops no empties");
        return false;
    }
    g_beerPin.Pin(beer);
    const int32_t trashOff = R::FindPropertyOffset(beer, L"trash");
    R::FName trash{0, 0};
    if (trashOff >= 0) std::memcpy(&trash, static_cast<const uint8_t*>(cdo) + trashOff, sizeof(trash));
    void* table = trash.ComparisonIndex != 0 ? R::FindObject(L"list_props", L"DataTable") : nullptr;
    void* rs = table ? ue_wrap::data_table::RowStruct(table) : nullptr;
    const int32_t oObject = rs ? R::FindPropertyOffsetByPrefix(rs, L"object_") : -1;
    std::vector<ue_wrap::data_table::RowRef> rows;
    const uint8_t* row = nullptr;
    if (table && ue_wrap::data_table::Rows(table, rows, "yamcha_visit"))
        for (const auto& r : rows)
            if (r.key.ComparisonIndex == trash.ComparisonIndex && r.key.Number == trash.Number) { row = r.row; break; }
    if (row) {
        void* objCls = nullptr;
        if (oObject >= 0) std::memcpy(&objCls, row + oObject, sizeof(objCls));
        g_empty.cls = objCls && R::IsLive(objCls) ? objCls : R::FindClass(L"prop_C");
        g_empty.name = trash;
        g_empty.nameOff = g_empty.cls ? R::FindPropertyOffset(g_empty.cls, L"name") : -1;
        if (g_empty.cls && g_empty.nameOff >= 0) {
            UE_LOGI("yamcha_visit: his empties are list_props row '%ls' (%ls)", R::ToString(trash).c_str(),
                    R::ToString(R::NameOf(g_empty.cls)).c_str());
            return true;
        }
    }
    // The fallback: the beer itself, open with no uses left (prop_snack_c `uses`, 8 when full).
    g_empty = EmptyKind{true, beer, -1, R::FindPropertyOffset(beer, L"uses"), R::FindPropertyOffset(beer, L"open")};
    const int32_t openedOff = R::FindPropertyOffset(beer, L"opened");
    g_empty.nameOff = openedOff >= 0 ? R::FindPropertyOffset(beer, L"name") : -1;
    if (openedOff >= 0) std::memcpy(&g_empty.name, static_cast<const uint8_t*>(cdo) + openedOff, sizeof(g_empty.name));
    UE_LOGW("yamcha_visit: the beer's empty row did not read (trash '%ls', row %d) -- his empties are opened beers "
            "with no uses left (uses@%d open@%d)", R::ToString(trash).c_str(), row ? 1 : 0, g_empty.usesOff,
            g_empty.openOff);
    return g_empty.usesOff >= 0;
}

void WriteEmpty(void* ctx, void* actor) {
    const auto* k = static_cast<const EmptyKind*>(ctx);
    auto* p = static_cast<uint8_t*>(actor);
    if (k->nameOff >= 0 && k->name.ComparisonIndex != 0) std::memcpy(p + k->nameOff, &k->name, sizeof(k->name));
    if (k->usesOff >= 0) *reinterpret_cast<int32_t*>(p + k->usesOff) = 0;
    if (k->openOff >= 0) p[k->openOff] = 1;
}

float Rand(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(g_rng() % 10001u) / 10000.f; }

// The floor under (x, y), traced down from `top`: the first WorldStatic/WorldDynamic face that looks up, the players and
// `skip` (the bottle itself) ignored. False on no floor within 600 cm below `top`.
bool FloorUnder(float x, float y, float top, void* skip, float& z) {
    void* ctx = coop::players::Registry::Get().Local();
    if (!ctx || !R::IsLive(ctx)) return false;
    const uint8_t statDyn[] = {0, 1};
    void* ignore[coop::players::kMaxPeers + 1];
    int n = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
    if (skip) ignore[n++] = skip;
    ue_wrap::trace::Hit h;
    if (ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{x, y, top}, ue_wrap::FVector{x, y, top - 600.f}, statDyn,
                                          2, ignore, n, &h) &&
        h.blocked && h.normal.Z >= 0.7f && std::isfinite(h.point.Z)) {
        z = h.point.Z;
        return true;
    }
    return false;
}

// The birth point, clear of the world. A prop born overlapping a wall, the door or the floor is pushed out by the
// physics on its first step and goes through the floor (remover_drill and join_prop_loss_drill: born at floor height,
// even through the gamemode's own verb). So: a line from his chest (his body has no collision) to the hand; a hit pulls
// the point back off the face; then the floor is traced at THAT spot (not under his feet) and the point kept
// kEmptyOverGroundCm over it.
ue_wrap::FVector ClearBirthPoint(const ue_wrap::FVector& hand, float& floorZ, bool& haveFloor) {
    const ue_wrap::FVector chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet - 30.f};
    ue_wrap::FVector at = hand;
    void* ctx = coop::players::Registry::Get().Local();
    if (ctx && R::IsLive(ctx)) {
        const uint8_t statDyn[] = {0, 1};
        void* ignore[coop::players::kMaxPeers + 2];
        int n = coop::players::Registry::Get().LiveBodies(ignore, coop::players::kMaxPeers);
        if (ActorLive()) ignore[n++] = g_c.actor;
        ue_wrap::trace::Hit h;
        if (ue_wrap::trace::LineHitForObjects(ctx, chest, hand, statDyn, 2, ignore, n, &h) && h.blocked &&
            std::isfinite(h.point.X) && std::isfinite(h.point.Y) && std::isfinite(h.point.Z)) {
            const float dx = h.point.X - chest.X, dy = h.point.Y - chest.Y, dz = h.point.Z - chest.Z;
            const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float keep = len > kEmptyClearCm ? (len - kEmptyClearCm) / len : 0.f;
            at = ue_wrap::FVector{chest.X + dx * keep, chest.Y + dy * keep, chest.Z + dz * keep};
        }
    }
    haveFloor = FloorUnder(at.X, at.Y, std::max(at.Z, chest.Z) + 50.f, nullptr, floorZ);
    if (!haveFloor) {
        float gz = 0.f;
        if (GroundZ(g_c.pos, gz)) { floorZ = gz; haveFloor = true; }
    }
    if (haveFloor && at.Z < floorZ + kEmptyOverGroundCm) at.Z = floorZ + kEmptyOverGroundCm;
    return at;
}

// The gamemode's own spawn of one list_props row (the spawn menu's verb; teto_visit's SpawnRow). The actor, or null.
void* SpawnRowThroughGamemode(const R::FName& row, const ue_wrap::FVector& at) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* fn = gm ? R::FindFunction(R::ClassOf(gm), L"spawnPropThroughGamemode") : nullptr;
    if (!fn) return nullptr;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return nullptr;
    const ue_wrap::FTransform xform = ue_wrap::MakeTransform(at);
    if (!f.SetRaw(L"prop", &row, sizeof(row)) || !f.SetRaw(L"InputPin", &xform, sizeof(xform)) ||
        !f.Set<int32_t>(L"Amount", 1) || !ue_wrap::Call(gm, f))
        return nullptr;
    return f.Get<void*>(L"actor ");  // the out pin's name carries a trailing space in the game's graph
}

// The safety net (HOST): each empty is watched for kEmptyWatchMs. One that ends up more than kEmptyLostCm under the
// floor at its XY (traced from above its birth) is put back kEmptyRescueCm over that floor, still, and coasted so every
// peer's copy gets the new pose. Kept outside Run: the last ones fall as he leaves, after the run is reset.
struct EmptyWatch {
    ue_wrap::CachedObjRef ref;
    int64_t until = 0;
    float topZ = 0.f;              // trace start: over his hand at the birth
    float lastFloorZ = 0.f;        // the last floor seen under it (the birth's at first)
    bool haveFloor = false;
    int rescues = 0;
};
EmptyWatch g_emptyWatch[kEmptiesMax];

void WatchEmpty(void* b, float topZ, float floorZ, bool haveFloor) {
    EmptyWatch* slot = nullptr;
    for (EmptyWatch& w : g_emptyWatch)
        if (!w.ref.Alive() || NowMs() >= w.until) { slot = &w; break; }
    if (!slot) slot = &g_emptyWatch[0];
    *slot = EmptyWatch{};
    slot->ref.Set(b);
    slot->until = NowMs() + kEmptyWatchMs;
    slot->topZ = topZ;
    slot->lastFloorZ = floorZ;
    slot->haveFloor = haveFloor;
}

void TickEmptyWatch(int64_t now) {
    static int64_t s_next = 0;
    if (now < s_next) return;
    s_next = now + 100;
    for (EmptyWatch& w : g_emptyWatch) {
        if (w.until == 0) continue;
        if (now >= w.until || !w.ref.Alive()) { w = EmptyWatch{}; continue; }
        void* b = w.ref.Get();
        ue_wrap::FVector p{};
        if (!b || !E::TryGetActorLocation(b, p) || !std::isfinite(p.X) || !std::isfinite(p.Y) || !std::isfinite(p.Z))
            continue;
        float fz = 0.f;
        if (FloorUnder(p.X, p.Y, std::max(w.topZ, p.Z + 50.f), b, fz)) {
            if (p.Z >= fz - kEmptyLostCm) {           // on (or over) the floor here
                if (p.Z >= fz - 5.f) { w.lastFloorZ = fz; w.haveFloor = true; }
                continue;
            }
        } else if (w.haveFloor && p.Z >= w.lastFloorZ - kEmptyLostCm) {
            continue;                                 // no floor read here; not under the last one
        } else if (!w.haveFloor) {
            continue;                                 // nothing to judge it by
        } else {
            fz = w.lastFloorZ;                        // under the last floor and no floor here: back over that one
        }
        const ue_wrap::FVector back{p.X, p.Y, fz + kEmptyRescueCm};
        if (void* root = E::RootComponentOf(b)) {
            E::SetComponentLinearVelocity(root, 0.f, 0.f, 0.f);
            E::SetComponentAngularVelocity(root, 0.f, 0.f, 0.f);
        }
        E::SetActorLocation(b, back);
        if (void* root = E::RootComponentOf(b)) {
            E::SetComponentLinearVelocity(root, 0.f, 0.f, 0.f);
            E::SetComponentAngularVelocity(root, 0.f, 0.f, 0.f);
        }
        coop::prop_drive_host::CoastLetGo(b, "yamcha empty put back");
        ++w.rescues;
        UE_LOGW("yamcha_visit: an empty went through the floor (z %.0f, floor %.0f) -- put back at (%.0f, %.0f, %.0f), "
                "rescue %d", p.Z, fz, back.X, back.Y, back.Z, w.rescues);
        if (w.rescues >= 3) w = EmptyWatch{};      // a floor that will not hold it: stop fighting the physics
    }
}

// HOST: one empty out of his hand, tossed ahead of him to a random side. A host birth goes out to every peer through
// host_spawn_watcher (its fall on the coast stream), so it is the same prop everywhere. The row goes through the
// gamemode's own spawn verb (as Teto's bread and Vegeta's food); the fallback (an opened beer) keeps the deferred spawn
// for its `uses`/`open` writes.
void DropEmpty(const char* why) {
    if (g_r.empties >= kEmptiesMax || !ResolveEmpty()) return;
    ue_wrap::FVector hand{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet - 30.f};
    ue_wrap::FVector bone{};
    if (ActorLive() && g_c.comp && E::GetBoneWorldLocationByName(g_c.comp, kHandBone, bone) && std::isfinite(bone.X) &&
        std::isfinite(bone.Y) && std::isfinite(bone.Z) && bone.Z > g_c.pos.z + 50.f && Dist2D({bone.X, bone.Y, 0.f}, g_c.pos) < 150.f)
        hand = bone;
    float floorZ = 0.f;
    bool haveFloor = false;
    const ue_wrap::FVector from = ClearBirthPoint(hand, floorZ, haveFloor);
    void* b = nullptr;
    const bool viaRow = g_empty.usesOff < 0 && g_empty.name.ComparisonIndex != 0;
    if (viaRow) b = SpawnRowThroughGamemode(g_empty.name, from);
    if (!b) b = E::SpawnActor(g_empty.cls, from, false, &WriteEmpty, &g_empty);
    if (!b) {
        UE_LOGW("yamcha_visit: an empty did not spawn (%s)", why);
        return;
    }
    ++g_r.empties;
    WatchEmpty(b, std::max(from.Z, hand.Z) + 50.f, floorZ, haveFloor);
    const float a = (g_c.yaw + Rand(-80.f, 80.f)) * 3.14159265f / 180.f;
    const float v = Rand(150.f, 320.f);
    bool tossed = false;
    if (void* root = E::RootComponentOf(b); root && E::IsComponentSimulatingPhysics(root)) {
        tossed = E::SetComponentLinearVelocity(root, std::cos(a) * v, std::sin(a) * v, Rand(80.f, 200.f));
        E::SetComponentAngularVelocity(root, Rand(-400.f, 400.f), Rand(-400.f, 400.f), Rand(-200.f, 200.f));
    }
    UE_LOGI("yamcha_visit: he drops an empty (%s) at (%.0f, %.0f, %.0f) hand z %.0f floor %s%.0f via %s%s -- %d of %d",
            why, from.X, from.Y, from.Z, hand.Z, haveFloor ? "" : "? ", floorZ, viaRow ? "gamemode" : "deferred",
            tossed ? ", tossed" : "", g_r.empties, kEmptiesMax);
}

void HostEnd(const char* why) {
    SetPhase(kPhEnded);
    Send(PoseNow(N::kStoryOpEnd));
    EndLocal(why);
    g_r = Run{};
}

void StartLeave(const char* why) {
    if (g_c.phase >= kPhWait && !Flying(g_c.phase))   // a few more as he goes, by the door
        for (int i = 0; i < kEmptiesAtLeave; ++i) DropEmpty("he leaves");
    g_r.queue.clear();
    g_r.upFrom = g_c.pos;
    SetPhase(kPhFloatUp);
    SetClip(kFloatUp, true);
    UE_LOGI("yamcha_visit: he flies off (%s)", why);
}

void StartGiveUp(const char* why) {
    g_r.queue.clear();
    SetPhase(kPhGiveUp);
    if (g_c.clip == kSitLoop) SetClip(kSitEnd, true);
    else SetClip(kStandSad);
    QueueOne(N::kYamSceneGiveUp, N::kStorySpeakerVisitor);
    UE_LOGI("yamcha_visit: he gives up (%s)", why);
}

void StoreState();

void StartTalk(int slot) {
    g_c.gokuSlot = static_cast<uint8_t>(slot);
    g_r.queue.clear();
    SetPhase(kPhTalk);
    if (g_c.clip == kSitLoop) SetClip(kSitEnd, true);
    else SetClip(kTalk);
    QueueScene(static_cast<uint8_t>(N::kYamSceneTalk1 + g_r.talk));
    if (g_r.persist) {
        g_nextTalk = (g_r.talk + 1) % kTalks;
        StoreState();
    }
    UE_LOGI("yamcha_visit: Goku (slot %d) came to him -- YAM_TALK_%d", slot, g_r.talk + 1);
}

// The branch at the door, by who is in the session (or the test's).
uint8_t DoorBranch(const std::vector<Target>& players) {
    if (g_testEnv >= 1 && g_testEnv <= 3) return static_cast<uint8_t>(g_testEnv);
    bool any = false, home = false;
    for (const Target& t : players) {
        if (!IsGokuSkin(SkinOf(t.slot, t.local))) continue;
        any = true;
        home |= InBase(t.at);
    }
    // A Goku whose body is not streamed (dead, loading) is still in the session: his skin says so.
    if (!any) {
        auto& reg = coop::players::Registry::Get();
        for (int slot = 0; slot < coop::players::kMaxPeers && !any; ++slot)
            if (slot != reg.LocalPeerId() && reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::None)
                any = IsGokuSkin(coop::player_handshake::SkinForSlot(slot));
    }
    return home ? N::kYamBranchGet : any ? N::kYamBranchOut : N::kYamBranchNoGoku;
}

void StartAnswer(const Target& who, uint8_t branch) {
    g_r.branch = branch;
    g_r.queue.clear();
    SetPhase(kPhAnswer);
    SetClip(kStand);
    const std::string& skin = SkinOf(who.slot, who.local);
    const bool jack = skin.rfind(kJackPrefix, 0) == 0, miku = skin.rfind(kMikuPrefix, 0) == 0;
    const uint8_t b = static_cast<uint8_t>(branch - N::kYamBranchGet);   // 0 GET, 1 OUT, 2 NONE
    if (jack) QueueOne(static_cast<uint8_t>(N::kYamSceneJackGet + b), static_cast<uint8_t>(who.slot));
    else if (miku) QueueOne(static_cast<uint8_t>(N::kYamSceneMikuGet + b), static_cast<uint8_t>(who.slot));
    QueueOne(static_cast<uint8_t>(N::kYamSceneRGet + b), N::kStorySpeakerVisitor);
    UE_LOGI("yamcha_visit: slot %d (%s) answered the door -- %s%s", who.slot, skin.c_str(),
            branch == N::kYamBranchGet ? "Goku is home" : branch == N::kYamBranchOut ? "Goku is out" : "no Goku",
            jack || miku ? "" : " (no hero line for this skin: Yamcha's answer alone)");
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    if (ms >= kVisitCapMs && g_c.phase < kPhFloatUp) { StartLeave("the visit's cap"); return; }
    // Update 7 stability: Perfect Cell's visit (radio-started, it waits for nobody) takes the front door -- he flies
    // off, as Buu and Vegeta leave when Cell comes, so two visitors never stand and talk at the door at once.
    if (coop::perfect_cell::Active() && g_c.phase >= kPhFlyIn && g_c.phase < kPhFloatUp) {
        StartLeave("Perfect Cell came");
        return;
    }
    const bool talking = TickLines(ms);
    if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
        g_r.clipBackAt = 0;
        if (g_c.clip == kSitStart) SetClip(kSitLoop);
        else if (g_c.phase == kPhDescend) SetClip(kFloat);   // FloatDown done: he hovers down the rest of the way
        else if (!Flying(g_c.phase)) SetClip(IdleClip());
    }
    const int64_t inPhase = ms - g_r.phaseAt;
    const int64_t waitLen = g_testEnv > 0 ? kTestWaitMs : kWaitMs;
    Pt goku{};
    const bool gokuHere = g_c.gokuSlot < coop::players::kMaxPeers && BodyAt(g_c.gokuSlot, goku);
    const bool waiting = g_c.phase == kPhWait || g_c.phase == kPhAnswer || g_c.phase == kPhWaitGoku;
    std::vector<Target> players;
    if (waiting || g_c.phase == kPhDescend) players = LivePlayers();
    if (waiting) {
        // whom he faces: the nearest player within kLookCm, else the door
        float want = YawTo(g_c.pos, kFrontDoor), best = kLookCm;
        for (const Target& t : players) {
            const float d = Dist2D(t.at, g_c.pos);
            if (d < best) { best = d; want = YawTo(g_c.pos, t.at); }
        }
        g_c.yaw = TurnToward(g_c.yaw, want, dtMs);
        // a Goku walks up: the talk
        if (ms >= g_r.nextScan) {
            g_r.nextScan = ms + kScanMs;
            for (const Target& t : players) {
                const bool near = Dist2D(t.at, g_c.pos) <= kMeetCm && std::fabs(t.at.z - g_c.pos.z) <= kMeetDzCm;
                if (!near) continue;
                if (IsGokuSkin(SkinOf(t.slot, t.local)) && t.slot >= 0 && t.slot < coop::players::kMaxPeers &&
                    (!talking || g_c.phase != kPhAnswer)) {
                    StartTalk(t.slot);
                    return;
                }
                if (g_c.phase == kPhWait && LineFree(ms)) {
                    const uint8_t branch = DoorBranch(players);
                    StartAnswer(t, branch);
                    return;
                }
            }
        }
        // his muttering while he waits
        if (g_c.phase != kPhAnswer && ms >= g_r.nextWaitLine && LineFree(ms)) {
            g_r.lastWait = QueueOne(N::kYamSceneWait, N::kStorySpeakerVisitor, g_r.lastWait);
            TickLines(ms);
            g_r.nextWaitLine = std::max(ms, g_r.lineFreeAt) + kWaitLineMinMs +
                               static_cast<int64_t>(g_rng() % static_cast<unsigned>(kWaitLineMaxMs - kWaitLineMinMs + 1));
        }
    }
    // Kam 12-12: the slob -- an empty every 20-40 s while he stands at the door, some kept back for his going.
    if (g_r.nextEmpty != 0 && ms >= g_r.nextEmpty && g_c.phase >= kPhWait && !Flying(g_c.phase)) {
        g_r.nextEmpty = ms + kEmptyMinMs +
                        static_cast<int64_t>(g_rng() % static_cast<unsigned>(kEmptyMaxMs - kEmptyMinMs + 1));
        if (g_r.empties < kEmptiesMax - kEmptiesAtLeave) DropEmpty("he waits");
    }
    switch (g_c.phase) {
    case kPhFlyIn: {
        const float d = Dist3D(g_c.pos, g_r.hover);
        const float step = kFlySpeed * static_cast<float>(dtMs) / 1000.f;
        if (d <= std::max(step, 5.f)) {
            g_c.pos = g_r.hover;
            SetPhase(kPhDescend);
            SetClip(kFloatDown, true);
            break;
        }
        const float k = step / d;
        if (Dist2D(g_c.pos, g_r.hover) > 30.f) g_c.yaw = YawTo(g_c.pos, g_r.hover);
        g_c.pos.x += (g_r.hover.x - g_c.pos.x) * k;
        g_c.pos.y += (g_r.hover.y - g_c.pos.y) * k;
        g_c.pos.z += (g_r.hover.z - g_c.pos.z) * k;
        break;
    }
    case kPhDescend: {
        const float t = static_cast<float>(inPhase) / static_cast<float>(kDescendMs);
        g_c.pos.z = g_r.hover.z + (g_r.land.z - g_r.hover.z) * Smooth(t);
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, kFrontDoor), dtMs);
        if (t >= 1.f) {
            g_c.pos = g_r.land;
            SetPhase(kPhWait);
            SetClip(kLand, true);
            g_r.nextCall = ms + kFirstCallMs;
            g_r.nextWaitLine = ms + kWaitLineMinMs / 2;
            g_r.waitUntil = ms + waitLen;
            g_r.nextEmpty = ms + kEmptyFirstMs;
        }
        break;
    }
    case kPhWait:
        if (ms >= g_r.nextCall && LineFree(ms)) {
            g_r.lastCall = QueueOne(N::kYamSceneCall, N::kStorySpeakerVisitor, g_r.lastCall);
            SetClip(kHand, true);
            TickLines(ms);
            g_r.nextCall = std::max(ms, g_r.lineFreeAt) + kCallMinMs +
                           static_cast<int64_t>(g_rng() % static_cast<unsigned>(kCallMaxMs - kCallMinMs + 1));
        }
        if (ms >= g_r.waitUntil && LineFree(ms)) StartGiveUp("nobody came in 10 min");
        break;
    case kPhAnswer:
        if (!talking) {
            if (g_r.branch == N::kYamBranchNoGoku) { StartLeave("no Goku in the session"); break; }
            SetPhase(kPhWaitGoku);
            SetClip(kSitStart, true);
            g_r.waitUntil = ms + waitLen;
            g_r.nextWaitLine = ms + kWaitLineMinMs;
        }
        break;
    case kPhWaitGoku:
        if (ms >= g_r.waitUntil && LineFree(ms)) StartGiveUp("no Goku came in 10 min");
        break;
    case kPhTalk:
        if (gokuHere) g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, goku), dtMs);
        if (!talking) {
            SetPhase(kPhBye);
            SetClip(kHand, true);
            QueueOne(N::kYamSceneBye, N::kStorySpeakerVisitor);
        }
        break;
    case kPhBye:
        if (gokuHere) g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, goku), dtMs);
        if (!talking) StartLeave("he said goodbye");
        break;
    case kPhGiveUp:
        if (!talking && g_r.clipBackAt == 0) StartLeave("he gave up");
        break;
    case kPhFloatUp: {
        const float t = static_cast<float>(inPhase) / static_cast<float>(kFloatUpMs);
        g_c.pos.z = g_r.upFrom.z + kFloatUpCm * Smooth(t);
        if (t >= 1.f) {
            g_r.upFrom = g_c.pos;
            g_c.yaw = YawTo(g_c.pos, Pt{g_c.pos.x + g_r.awayX, g_c.pos.y + g_r.awayY, g_c.pos.z});
            SetPhase(kPhFlyOut);
            SetClip(kFlyLoop, true);
        }
        break;
    }
    case kPhFlyOut: {
        const float t = std::min(1.f, static_cast<float>(inPhase) / static_cast<float>(kFlyOutMs));
        const float e = t * t;
        g_c.pos = Pt{g_r.upFrom.x + g_r.awayX * kFlyOutAwayCm * e, g_r.upFrom.y + g_r.awayY * kFlyOutAwayCm * e,
                     g_r.upFrom.z + kFlyOutUpCm * e};
        if (t >= 1.f) HostEnd("he flew off");
        break;
    }
    default:
        break;
    }
}

// HOST: the visit begins here and on every peer.
void HostStart(const char* why, bool persist) {
    if (g_c.active) return;
    Run r{};
    r.persist = persist;
    r.talk = ((g_nextTalk % kTalks) + kTalks) % kTalks;
    r.land = kDoorSpot;
    float z = 0.f;
    if (GroundZ(r.land, z)) r.land.z = z;
    float ax = kYard.x - kDoorSpot.x, ay = kYard.y - kDoorSpot.y;
    const float al = std::sqrt(ax * ax + ay * ay);
    if (al > 1.f) { ax /= al; ay /= al; } else { ax = 1.f; ay = 0.f; }
    r.awayX = ax;
    r.awayY = ay;
    r.from = Pt{r.land.x + ax * kFlyInFromCm, r.land.y + ay * kFlyInFromCm, r.land.z + kFlyInUpCm};
    r.hover = Pt{r.land.x, r.land.y, r.land.z + kHoverUpCm};
    BeginLocal(r.from, 0);
    g_r = r;
    g_c.yaw = YawTo(r.from, r.hover);
    SetPhase(kPhFlyIn);
    SetClip(kFlyLoop, true);
    Send(PoseNow(N::kStoryOpStart));
    UE_LOGI("yamcha_visit: Yamcha comes (%s), YAM_TALK_%d if Goku meets him; landing at the front door (%.0f, %.0f, "
            "%.0f)", why, g_r.talk + 1, r.land.x, r.land.y, r.land.z);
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

// Kam: "one visit per 9-day window (days 0-9, 10-18, 19-27...)": the first block is days 0-9, every later one nine.
int WindowOf(int day) { return day <= 9 ? 0 : 1 + (day - 10) / 9; }
void WindowNight(int day, int& night, int& nights) {
    if (day <= 9) { night = day; nights = 10; }
    else { night = (day - 10) % 9; nights = 9; }
}

// Per save: <mod data dir>/yamcha_visit.txt, "<save slot, UTF-8>\t<block>\t<next talk>" a line (teto's file shape).
std::wstring StateFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\yamcha_visit.txt";
}
std::vector<std::string> ReadStateLines() {
    std::vector<std::string> lines;
    const std::wstring path = StateFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}
void LoadState() {
    g_doneWindow = -1;
    g_nextTalk = 0;
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadStateLines()) {
        if (l.compare(0, key.size(), key) != 0) continue;
        const char* p = l.c_str() + key.size();
        g_doneWindow = std::atoi(p);
        if (const char* tab = std::strchr(p, '\t')) g_nextTalk = std::clamp(std::atoi(tab + 1), 0, kTalks - 1);
    }
}
void StoreState() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = StateFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadStateLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + std::to_string(g_doneWindow) + "\t" + std::to_string(g_nextTalk) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("yamcha_visit: his visit was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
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
    LoadState();
    g_rollDay = -1;
    g_rollHour = -1;
    g_testDone = false;
}

bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
           coop::teto_visit::Active() || coop::flight23_entity::Active() || coop::roach_entity::Active() || HV::StoryActive() ||
           coop::jack_calls::HostCallBusy();   // Kam 12-12: a Jack call rings or runs -- he comes after it
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_YAMCHA_TEST") == 0 && v && v[0] >= '1' && v[0] <= '3') ? v[0] - '0' : 0;
        std::free(v);
        if (g_testEnv)
            UE_LOGI("yamcha_visit: VOTVCOOP_YAMCHA_TEST=%d -- he comes %lld s after a world loads, the door's branch %s",
                    g_testEnv, static_cast<long long>(kTestAfterMs / 1000),
                    g_testEnv == 1 ? "GET" : g_testEnv == 2 ? "OUT" : "NONE");
    }
    if (!g_testEnv || !g_worldIn || g_testDone || now - g_worldInAt < kTestAfterMs) return;
    if (coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
        coop::teto_visit::Active() || coop::jack_calls::HostCallBusy())
        return;
    g_testDone = true;
    HostStart("VOTVCOOP_YAMCHA_TEST", false);
}

// The night roll (teto_visit's): on each night of a block he has not come in, one roll for an hour in
// [kHourFrom, kHourTo), its chance (night + 1) / nights -- certain on the block's last night.
void PollNight() {
    if (!g_worldIn) return;
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < 0 || hour < 0) return;
    const int window = WindowOf(day);
    if (window == g_doneWindow) return;
    if (day != g_rollDay) {
        g_rollDay = day;
        g_rollHour = -1;
        int night = 0, nights = 9;
        WindowNight(day, night, nights);
        const int chance = (night + 1) * 100 / nights;
        if (static_cast<int>(g_rng() % 100) < chance)
            g_rollHour = kHourFrom + static_cast<int>(g_rng() % static_cast<unsigned>(kHourTo - kHourFrom));
        UE_LOGI("yamcha_visit: day %d (block %d, %d%%) -- %s", day, window, chance,
                g_rollHour >= 0 ? "he comes tonight" : "not tonight");
        if (g_rollHour >= 0) UE_LOGI("yamcha_visit: ...at %02d:00", g_rollHour);
    }
    if (g_rollHour < 0 || hour < g_rollHour) return;
    if (OtherStoryOn()) return;
    int there = 0;
    for (const Target& t : LivePlayers())
        if (InPerimeter(t.at)) ++there;
    if (there == 0) {
        g_rollHour = hour + 1;
        if (g_rollHour >= kHourTo) {
            UE_LOGI("yamcha_visit: day %d -- nobody at the base before his hours ended, so not tonight", day);
            g_rollHour = -1;
        }
        return;
    }
    g_rollHour = -1;
    g_doneWindow = window;
    StoreState();
    char why[64];
    std::snprintf(why, sizeof(why), "the night roll, day %d %02d:00", day, hour);
    HostStart(why, true);
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("yamcha", g_c.active);
    auto* s = Sess();
    if (!s) return;
    const int64_t now = NowMs();
    const bool host = s->role() == N::Role::Host;
    static int64_t s_last = 0;
    const int64_t dt = s_last == 0 ? 0 : std::min<int64_t>(now - s_last, 200);
    s_last = now;
    TrackWorld(now);
    if (host) TickEmptyWatch(now);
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
    if (!placeOk || p.clip >= kClips || p.phase > kPhEnded) return;
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kStoryOpEnd:
        EndLocal("the host's visit ended");
        return;
    case N::kStoryOpStart:
    case N::kStoryOpPose:
    case N::kStoryOpLine:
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
    g_c.target = at;
    g_c.targetYaw = p.yaw;
    g_c.phase = p.phase;
    g_c.clip = p.clip;
    g_c.clipSeq = p.clipSeq;
    if (p.op == N::kStoryOpLine) {
        if (p.speaker != N::kStorySpeakerVisitor && p.speaker >= coop::players::kMaxPeers) return;
        if (p.speaker == N::kStorySpeakerVisitor) g_c.pos = at;
        PlayLine(p.scene, p.order, p.speaker);
        return;
    }
    g_c.gokuSlot = p.speaker < coop::players::kMaxPeers ? p.speaker : 0xFF;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("yamcha_visit: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }

}  // namespace coop::yamcha_visit
