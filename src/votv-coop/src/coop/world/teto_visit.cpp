// coop/world/teto_visit.cpp -- see coop/world/teto_visit.h.
//
// Reused (template rule): majin_buu's visitor as it stands -- the copy (a SkeletalMeshActor wearing a pak mesh,
// PlayAnimation one clip at a time with SetPlayRate, the feet offset from the bounds, collision off, the night light of
// visitor_light), the host's pose stream at ~10 Hz on StoryEvent and a client's easing toward it, the join replay, the
// world-unload end, the line player (hero_chatter's chatter.tsv rows through FindEventLine, the visitor's own lines at
// her copy with hero_voice::ChatPlayAt / ChatMoveAt, a hero's at that body with ChatPlay as a story line, the subtitle a
// transient chat_feed line within earshot), the story priority (hero_voice::SetStory), the live-player list, the base's
// boxes and perimeter ("someone is home"), the front door's place and the door path's yard points, the walk
// (MoveToward along points, the feet on a floor trace), the daily roll and the per-save file (save_transfer::HostSlot,
// atomic_file) and the VOTVCOOP_*_TEST start. vegeta_drop's: the waiting yells (ChatPlayAt with a gain over 1 and a long
// range, Kam's "loud" callouts), the meets (a non-Goku walks up: a line once per player per visit), the gamemode's own
// spawnPropThroughGamemode for a host prop that prop sync carries (her bread). client_model's skin resolve (GetSkinMesh /
// GetSkinTexture, a slot-0 'tex' MID) for her mesh, built like a hero skin (heroes/fit.py onto the anthro-kerfur
// skeleton), so the game's own kerfurOmegaV1 clips drive her with no retarget. miku_quirks' song clip (<skin>.song<N>)
// on a hero_voice world channel for the duet. engine_attach's socket snap (the Killer Wisp grab) holds her bread.
// The song's follow (Kam 12-12): hyperion_bots' Follow (engine_nav path, start/stop distances, catch-up step-in); its
// glow: skin_effects' state glow on a body and visitor_light's on a copy (scs_rig point lights); its guard:
// revive_protection's flag (mainPlayer_C.startInvinc) held by Miku's own peer.
// Her run-off (Kam 12-12 "she just fades away and runs SUPER fast"): the follow's engine_nav path again, the game's
// kerfurOmegaV1_a_run clip, a shrink of the copy's scale (her kel material, mat_object_sk, is opaque with no opacity
// parameter), visitor_light's light dimmed with it, and moonshot's eff_waWarp poof (jack_actors::Emit) as she goes.

#include "coop/world/teto_visit.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/client_model.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/revive_protection.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/majin_buu.h"
#include "coop/world/jack_actors.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/visitor_light.h"
#include "coop/world/yamcha_visit.h"
#include "coop/world/flight23_entity.h"
#include "coop/world/roach_entity.h"

#include "ue_wrap/actors/puppet.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_nav.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/scs_rig.h"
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

namespace coop::teto_visit {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;

// ---- the assets ----
// Her mesh: Kam's PSP Project DIVA Teto fit onto VotV's kerfurOmegaV1 skeleton (heroes/fit.py, heroes/cfg/teto.json,
// heroes/mk.sh -> heroes/teto/outpak/kasane_teto_npc_v01.pak), shipped beside the other visitors' paks.
constexpr const char* kSkin = "kasane_teto_npc_v01";
// The game's own clips on that skeleton (no root motion; the idle and walk loop every 1.5 s).
enum Clip : uint8_t { kIdle, kWalk, kWave, kGive, kRun, kClips };
struct ClipDef { const wchar_t* path; bool loop; float rate; float fallbackSec; };
const ClipDef kClipDefs[kClips] = {
    {L"/Game/meshes/kerfurAnthro/sk/anim/kerfurOmegaV1_a_idle.kerfurOmegaV1_a_idle", true, 1.f, 1.5f},
    {L"/Game/meshes/kerfurAnthro/sk/anim/kerfurOmegaV1_a_walk.kerfurOmegaV1_a_walk", true, 1.f, 1.5f},
    {L"/Game/meshes/kerfurAnthro/sk/anim/kerfurOmegaV1_a2_pat.kerfurOmegaV1_a2_pat", false, 1.f, 2.0f},       // her wave
    {L"/Game/meshes/kerfurAnthro/sk/anim/kerfurOmegaV1_a_givePaper.kerfurOmegaV1_a_givePaper", false, 1.f, 2.0f},
    {L"/Game/meshes/kerfurAnthro/sk/anim/kerfurOmegaV1_a_run.kerfurOmegaV1_a_run", true, 1.8f, 1.0f},   // her run-off
};
// Her bread: the game's loaf (prop "bread", prop_cookingFood_bread_C), its mesh on her right hand bone; the real prop
// is spawned by the host when she hands it over or leaves it.
constexpr const wchar_t* kBreadMesh = L"/Game/meshes/vegs/fruitbatch1_bread.fruitbatch1_bread";
constexpr const wchar_t* kBreadRow = L"bread";
constexpr const wchar_t* kHandBone = L"hand_R";

// ---- her body ----
// The fit is Kel's size (~2.03 m); Teto is 1.59 m: the copy is scaled down.
constexpr float kScale = 0.79f;
constexpr float kChestAboveFeet = 125.f;
constexpr float kYawOffset = -90.f;          // a mesh facing +Y (the kerfur body's, Cell's pipeline): the actor turns -90
constexpr float kWalkSpeed = 95.f;           // cm/s: the 1.5 s walk cycle at her scale (an estimate)
constexpr float kTurnDegS = 200.f;

// ---- the places (majin_buu's: the base's own actors, map_snapshots/actors_all_1117) ----
struct Pt { float x, y, z; };
constexpr Pt kFrontDoor = {125.f, 696.f, 6233.f};
constexpr Pt kDoorSpot = {245.f, 860.f, 6245.f};   // outside, beside the door path, facing the door
// Out to the yard (majin_buu's door path, outward), then she is gone.
const Pt kPathOut[] = {{317.f, 1068.f, 6250.f}, {700.f, 1300.f, 6300.f}, {900.f, 1500.f, 6260.f}};

// ---- the run-off (Kam 12-12: "she just fades away and runs SUPER fast so nobody can catch her and see her
// vanishing") -- every way her visit ends on its own: away from the nearest player, toward the yard or the front door,
// on the NavMesh path where there is one, shrinking to nothing as she goes; then the visit ends ----
constexpr float kRunSpeed = 1400.f;          // cm/s: past any player's sprint
constexpr float kRunAwayCm = 3000.f;         // no yard or door away from the player: this far straight away
constexpr int64_t kRunShrinkFromMs = 300;    // she is seen to bolt first...
constexpr int64_t kRunGoneMs = 2000;         // ...and is gone (the poof) by this
constexpr int64_t kRunEndMs = 2400;          // the visit ends
constexpr float kRunWalkRate = 3.f;          // the walk clip's rate when the run clip did not load
constexpr const wchar_t* kPoofFx = L"/Game/particles/eff_waWarp.eff_waWarp";   // moonshot's / arirship_c's warp
constexpr float kPoofScale = 0.6f;
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 6600.f},   // the lobby and the corridor
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 6600.f},    // the signal room
};
constexpr float kPerimeterMarginCm = 6000.f;
constexpr float kPerimeterZMin = 5600.f, kPerimeterZMax = 7600.f;

// ---- the wait ----
constexpr float kMeetCm = 400.f;             // Kam: "within about 4 m"
constexpr float kMeetDzCm = 300.f;
constexpr float kLookCm = 800.f;             // she turns to a player this near
constexpr int64_t kScanMs = 250;
constexpr int64_t kFirstCalloutMs = 2000;
constexpr int64_t kCalloutMinMs = 40000, kCalloutMaxMs = 60000;   // Kam: "repeating every 40-60 s"
constexpr float kCalloutGain = 1.3f;         // vegeta_drop's kYellMaxGain
constexpr float kCalloutRangeCm = 8000.f;    // heard base-wide (the base spans ~25 m from the door)
constexpr int64_t kWaitMs = 8 * 60 * 1000;   // Kam: "nobody comes within about 8 min"
constexpr int64_t kNoMikuMs = 90000;         // no Miku in the session this long: the note
constexpr int64_t kHelloGapMs = 10000;       // vegeta_drop's meet cooldown
constexpr int64_t kLineGapMs = 400;
constexpr float kHearCm = 3000.f;            // hero_chatter's subtitle reach

// ---- the song ----
constexpr int kSongChannel = 14;             // hero_voice's world channels: 14 is hers
constexpr const char* kSongFallback = "hatsune_miku_diva01";   // the skin whose song1.wav the mod ships
constexpr float kSongGain = 0.45f;
constexpr float kSongRangeCm = 4000.f;
constexpr int64_t kSongDefaultMs = 178800;   // miku_quirks' kSongMs
constexpr int64_t kSongMaxMs = 185000;
constexpr int64_t kSongNoClipMs = 6000;      // no song clip on the host after this long: skipped
// Kam 12-12 ("ill give you the song they sing"): the duet's own track, a world clip of a name no body wears, found like
// Miku's song beside the paks -- <LogicMods>\multivoid\teto_duet.song1.wav (16-bit PCM WAV, up to 190 s / 24 MB; the
// pak folders are listed once a session, so it is seen after a game restart). When a peer has it, that peer plays it
// instead of Miku's own song; when the host has it, its length is the song's.
constexpr const char* kDuetSong = "teto_duet";

// ---- the song's follow, glow and guard (Kam 12-12: "When they sing have Teto Follow Miku, make her invulnerable
// and Glow (Red+Blue) in a large radius") -- from the duet's lines to the song's end ----
constexpr float kFollowKeepCm = 200.f;       // she stays about 2 m from Miku
constexpr float kFollowStartCm = 300.f;      // she sets off when Miku is further than this...
constexpr float kFollowStopCm = 230.f;       // ...and stops inside this
constexpr float kFollowRunCm = 600.f;        // further than this she hurries, up to kFollowFastSpeed
constexpr float kFollowFastSpeed = 1400.f;   // cm/s: keeps up with Miku's run and her boosted sprint (Kam 12-12)
constexpr float kFollowWarpCm = 1500.f;      // left this far behind for kFollowWarpMs: she steps in beside Miku
constexpr int64_t kFollowWarpMs = 1500;
constexpr int64_t kFollowRepathMs = 700;
// The glow: Teto's red on her copy, Miku's blue on Miku's body, on every peer, pulsing against each other.
constexpr uint32_t kTetoGlowColor = 0xFFFF2020u;   // FColor packed 0xAARRGGBB (skin_effects' packing)
constexpr uint32_t kMikuGlowColor = 0xFF20B4FFu;   // a teal blue
constexpr float kGlowIntensity = 30000.f;          // goku_kit's full Kamehameha ball is 24000 at 12 m
constexpr float kGlowRadiusCm = 1800.f;            // "a large radius": ~18 m
constexpr float kGlowPulseHz = 0.5f;
constexpr float kGlowPulseLow = 0.6f;              // the dim end of a pulse, a share of kGlowIntensity

// ---- the rule ----
constexpr const char* kMikuPrefix = "hatsune_miku";
constexpr int kWindowDays = 5;               // one visit per block of game days
constexpr int kHourFrom = 21, kHourTo = 24;  // at night
constexpr int64_t kPollMs = 2000;
constexpr int64_t kTestAfterMs = 20000;
constexpr int64_t kVisitCapMs = 20 * 60 * 1000;
constexpr int64_t kPoseEveryMs = 100;

const char* const kSceneIds[] = {"TETO_ARRIVE", "TETO_VISIT", "TETO_ARGUE", "TETO_DUET", "TETO_BYE", "TETO_NOTE",
                                 "TETO_HELLO_OTHER", "TETO_CALLOUT"};
static_assert(sizeof(kSceneIds) / sizeof(kSceneIds[0]) == N::kTetoSceneLast + 1, "one chatter.tsv id per scene");

enum Phase : uint8_t { kPhNone = 0, kPhWait, kPhTalk, kPhDuet, kPhSong, kPhBye, kPhNote, kPhNoteLeft, kPhWalkOut,
                       kPhEnded };
// The bread is in her hand until she hands it to Miku (the duet) or sets it down at the door (the note's line 2).
bool BreadInHand(uint8_t ph) { return ph == kPhWait || ph == kPhTalk || ph == kPhNote; }

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

// ---- this peer's copy of her (both roles) ----
struct Copy {
    bool active = false;
    int64_t startAt = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    void* bread = nullptr;
    int32_t breadIdx = -1;
    float feetOffset = 0.f;
    uint8_t phase = kPhNone;
    uint8_t shownClip = 0xFF, shownSeq = 0;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    uint8_t clip = kIdle, clipSeq = 0;
    int64_t lastPoseAt = 0;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool placedVoice = false;
    uint8_t mikuSlot = 0xFF;
    int64_t songStartAt = 0;     // this peer's clock at the song's 0 (0: not started here)
    bool songOn = false;
    bool eventSet = false;       // setEvent(true) ran on her actor (Perfect Cell's way)
    // the run-off (every peer): when it began on the host's event clock (-1: not running), the scale share shown
    int64_t runAt = -1;
    float shownShare = 1.f;
    bool poofed = false;
    // a client's lead on the run (her speed outruns plain easing toward a 10 Hz pose)
    Pt vel{};
    int64_t cueAt = 0;
    // the song's glow (every peer): her red light, and the blue on Miku's body here
    void* redLight = nullptr;
    int32_t redIdx = -1;
    void* redFor = nullptr;      // the copy the red light was tried on (once per copy)
    void* blueLight = nullptr;
    int32_t blueIdx = -1;
    void* blueOn = nullptr;      // the Miku body it hangs on
    int32_t blueOnIdx = -1;
    void* blueFor = nullptr;     // the body it was tried on (once per body)
    // the song's guard (Miku's own peer): the game's startInvinc held on her pawn
    void* invincPawn = nullptr;
    int32_t invincIdx = -1;
    int64_t nextInvincAt = 0;
};
Copy g_c;
ue_wrap::GcPin g_meshPin, g_texPin, g_breadPin;
ue_wrap::GcPin g_animPins[kClips];
void* g_anims[kClips] = {};
int32_t g_animIdx[kClips] = {};
float g_clipSec[kClips] = {};
bool g_animsLoaded = false;

// ---- the host's run of her ----
struct Step { uint8_t scene; uint8_t order; uint8_t speaker; };
struct Run {
    int64_t phaseAt = 0;
    int pathIdx = 0;
    std::vector<Step> queue;
    int64_t lineFreeAt = 0;
    int64_t nextScan = 0, nextCallout = 0, nextHelloAt = 0, clipBackAt = 0;
    int lastCallout = -1, nextHello = 1;
    bool greeted[coop::players::kMaxPeers] = {};
    int64_t noMikuSince = 0;
    int64_t songMs = kSongDefaultMs;
    bool songKnown = false;
    // the song's follow
    bool following = false;
    int64_t farSince = 0;
    int64_t pathAt = 0;
    Pt pathGoal{};
    std::vector<ue_wrap::FVector> path;
    size_t pathIdx2 = 1;
    // the run-off
    Pt runDir{};
    std::vector<ue_wrap::FVector> runPath;
    size_t runIdx = 1;
};
Run g_r;

// HOST trigger state
int g_doneWindow = -1;          // the day block she last came in (per save on disk)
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
// majin_buu's InPerimeter without the door path: a base box grown by kPerimeterMarginCm in plan.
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
    return scene <= N::kTetoSceneLast && coop::hero_chatter::FindEventLine(kSceneIds[scene], order, row);
}
int SceneLines(uint8_t scene) {
    int n = 0;
    coop::hero_chatter::EventLine row;
    while (n < 20 && FindRow(scene, n + 1, row)) ++n;
    return n;
}
std::string RoleOf(uint8_t scene, int order) {
    coop::hero_chatter::EventLine row;
    return FindRow(scene, order, row) && !row.role.empty() ? row.role : std::string("TETO");
}
std::string SpeakerName(const std::string& role) {
    if (role == "TETO") return "Teto";
    if (role == "MIKU") return "Miku";
    if (role == "KAI") return "King Kai";
    return role;
}
bool IsMikuSkin(const std::string& skin) { return skin.rfind(kMikuPrefix, 0) == 0; }
const std::string& SkinOf(int slot, bool local) {
    return local ? coop::local_body::LocalSkinName() : coop::player_handshake::SkinForSlot(slot);
}

// ---- the players (majin_buu's) ----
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

// ---- the copy ----
bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }
bool BreadLive() { return g_c.bread && R::IsLiveByIndex(g_c.bread, g_c.breadIdx); }

void LoadAnims() {
    if (g_animsLoaded) return;
    g_animsLoaded = true;
    int ok = 0;
    for (int i = 0; i < kClips; ++i) {
        g_clipSec[i] = kClipDefs[i].fallbackSec;
        void* a = ue_wrap::asset_load::LoadObjectByPath(kClipDefs[i].path);
        if (!a || !R::IsLive(a)) { g_anims[i] = nullptr; continue; }
        g_animPins[i].Pin(a);
        g_anims[i] = a;
        g_animIdx[i] = R::InternalIndexOf(a);
        // UAnimSequenceBase::SequenceLength, read once (the one-shots go back to the idle after it).
        const int32_t off = R::FindPropertyOffset(R::ClassOf(a), L"SequenceLength");
        if (off >= 0) {
            float s = 0.f;
            std::memcpy(&s, static_cast<const uint8_t*>(a) + off, sizeof(s));
            if (std::isfinite(s) && s > 0.1f && s < 30.f) g_clipSec[i] = s;
        }
        ++ok;
    }
    UE_LOGI("teto_visit: %d of %d of the game's kerfurOmegaV1 clips loaded (wave %.2f s, give %.2f s, run %s)", ok,
            static_cast<int>(kClips), static_cast<double>(g_clipSec[kWave]), static_cast<double>(g_clipSec[kGive]),
            g_anims[kRun] ? "yes" : "NO -- the walk at a fast rate");
}

void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}

bool PlayClip(uint8_t clip) {
    if (clip >= kClips || !g_c.comp || !ActorLive()) return false;
    float rate = kClipDefs[clip].rate;
    if (clip == kRun && (!g_anims[kRun] || !R::IsLiveByIndex(g_anims[kRun], g_animIdx[kRun]))) {
        clip = kWalk;   // no run clip here: the walk, played fast
        rate = kRunWalkRate;
    }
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
    if (s_rateFn) {
        ue_wrap::ParamFrame r(s_rateFn);
        if (r.valid() && r.Set<float>(L"Rate", rate)) ue_wrap::Call(g_c.comp, r);
    }
    return true;
}

void PlaceActor(const Pt& feet, float yaw) {
    if (!ActorLive()) return;
    // the feet offset was measured at full size; her run-off shrinks it with her
    E::SetActorLocation(g_c.actor, ue_wrap::FVector{feet.x, feet.y, feet.z + g_c.feetOffset * g_c.shownShare});
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, yaw + kYawOffset, 0.f});
}

// Her loaf on her right hand (a StaticMeshActor snapped to the bone); shown while the bread is hers.
void SpawnBread() {
    if (BreadLive() || !ActorLive()) return;
    static bool s_failSaid = false;
    void* mesh = ue_wrap::asset_load::LoadObjectByPath(kBreadMesh);
    void* cls = R::FindClass(L"StaticMeshActor");
    if (!mesh || R::ClassNameOf(mesh) != L"StaticMesh" || !cls) {
        if (!s_failSaid) { s_failSaid = true; UE_LOGW("teto_visit: the bread mesh %ls did not load -- no loaf in her hand", kBreadMesh); }
        return;
    }
    g_breadPin.Pin(mesh);
    void* b = E::SpawnActor(cls, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 100.f});
    void* comp = b ? E::GetStaticMeshComponent(b) : nullptr;
    if (!b || !comp) {
        if (b) E::DestroyActor(b);
        return;
    }
    E::SetComponentMobility(comp, 2);   // a runtime StaticMeshActor is Static: it would not follow the hand
    E::SetStaticMesh(comp, mesh);
    E::SetActorEnableCollision(b, false);
    if (!E::AttachActorToComponentSocket(b, g_c.comp, kHandBone)) {
        UE_LOGW("teto_visit: the bread did not attach to %ls -- no loaf in her hand", kHandBone);
        E::DestroyActor(b);
        return;
    }
    g_c.bread = b;
    g_c.breadIdx = R::InternalIndexOf(b);
    UE_LOGI("teto_visit: her bread is in her hand (%p)", b);
}

void SpawnCopy(const Pt& feet) {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = coop::client_model::GetSkinMesh(kSkin);
    if (!mesh) {
        g_c.spawnTried = true;   // a missing pak does not come back by trying again
        UE_LOGW("teto_visit: her mesh (%s) did not load -- the %s pak is missing; the visit runs unseen", kSkin, kSkin);
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, ue_wrap::FVector{feet.x, feet.y, feet.z}) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("teto_visit: her copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    // The atlas on slot 0, as client_model paints a hero skin (the mesh ships the game's kel material).
    void* tex = coop::client_model::GetSkinTexture(kSkin);
    bool painted = false;
    if (tex) {
        g_texPin.Pin(tex);
        void* mid = E::CreateDynamicMaterialInstance(comp, 0);
        painted = mid && E::SetTextureParameterValue(mid, L"tex", tex);
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);
    E::SetActorScale3D(actor, ue_wrap::FVector{kScale, kScale, kScale});
    ue_wrap::FVector o{}, ext{};
    g_c.feetOffset = 0.f;
    const Pt at = PlaceOf(actor);
    if (E::GetActorBounds(actor, false, o, ext) && ext.Z > 5.f) g_c.feetOffset = at.z - (o.Z - ext.Z);
    LoadAnims();
    g_c.shownClip = 0xFF;
    g_c.shownShare = 1.f;   // a new copy stands at full size: the run-off's shrink is applied again
    PlaceActor(feet, g_c.yaw);
    coop::visitor_light::Attach(actor, comp, kChestAboveFeet, g_c.feetOffset, kScale, kYawOffset);
    SpawnBread();
    // Kam 12-12: the game's event state, on her actor as Perfect Cell's is; her own song plays, so the game's event
    // track is kept quiet (true), as Cell's and Buu's are.
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, true, actor);
    UE_LOGI("teto_visit: her copy stands (%p), %.0f cm tall, feet %.0f cm under its origin, atlas %s, event state set %d",
            actor, 2.f * ext.Z, g_c.feetOffset, painted ? "painted" : "MISSING (the kel material shows)",
            g_c.eventSet ? 1 : 0);
}

void StopSong() {
    if (g_c.songOn) HV::WorldStop(kSongChannel);
    g_c.songOn = false;
    g_c.songStartAt = 0;
}

// ---- the song's glow and guard (every peer) ----
bool SingPhase(uint8_t ph) { return ph == kPhDuet || ph == kPhSong; }

// The Miku she sings with, as a body on this peer (her own pawn, or her puppet), or null.
void* MikuBodyHere() {
    if (g_c.mikuSlot >= coop::players::kMaxPeers) return nullptr;
    for (const Target& t : LivePlayers())
        if (t.slot == g_c.mikuSlot) return t.body;
    return nullptr;
}

bool RedLive() { return g_c.redLight && R::IsLiveByIndex(g_c.redLight, g_c.redIdx); }
bool BlueLive() {
    return g_c.blueLight && g_c.blueOn && R::IsLiveByIndex(g_c.blueOn, g_c.blueOnIdx) &&
           R::IsLiveByIndex(g_c.blueLight, g_c.blueIdx);
}

void DropBlue() {
    if (BlueLive()) E::DestroyComponent(g_c.blueLight, g_c.blueOn);
    g_c.blueLight = nullptr;
    g_c.blueIdx = -1;
    g_c.blueOn = nullptr;
    g_c.blueOnIdx = -1;
}

void DropSongGlow() {
    const bool had = RedLive() || BlueLive();
    if (RedLive() && ActorLive()) E::DestroyComponent(g_c.redLight, g_c.actor);
    g_c.redLight = nullptr;
    g_c.redIdx = -1;
    g_c.redFor = nullptr;
    DropBlue();
    g_c.blueFor = nullptr;
    if (had) UE_LOGI("teto_visit: the song's red and blue glow is off");
}

// skin_effects' state glow and visitor_light's light on a copy (scs_rig's point light), each made once per copy / body
// while the duet and the song run, pulsing against each other.
void TickSongGlow() {
    if (!g_c.active || !SingPhase(g_c.phase)) {
        if (g_c.redLight || g_c.blueLight || g_c.redFor || g_c.blueFor) DropSongGlow();
        return;
    }
    if (ActorLive() && g_c.comp && !RedLive() && g_c.redFor != g_c.actor) {
        g_c.redFor = g_c.actor;
        const float relZ = (kChestAboveFeet - g_c.feetOffset) / kScale;   // the component carries her scale
        g_c.redLight = ue_wrap::scs_rig::AddGlowLightAt(g_c.actor, g_c.comp, kTetoGlowColor, kGlowIntensity,
                                                        kGlowRadiusCm, 0.f, 0.f, relZ);
        g_c.redIdx = g_c.redLight ? R::InternalIndexOf(g_c.redLight) : -1;
        UE_LOGI("teto_visit: Teto's red glow %s (radius %.0f cm)", g_c.redLight ? "on" : "NOT made",
                static_cast<double>(kGlowRadiusCm));
    }
    void* body = MikuBodyHere();
    if (g_c.blueOn && (body != g_c.blueOn || !BlueLive())) DropBlue();   // her body changed or went
    if (body && !g_c.blueOn && g_c.blueFor != body) {
        g_c.blueFor = body;
        void* mesh = ue_wrap::puppet::GetMeshPlayerVisibleComponent(body);
        if (!mesh) mesh = ue_wrap::puppet::GetNativeBodyMeshComponent(body);
        void* c = mesh ? ue_wrap::scs_rig::AddGlowLight(body, mesh, kMikuGlowColor, kGlowIntensity, kGlowRadiusCm, 100.f)
                       : nullptr;
        if (c) {
            g_c.blueLight = c;
            g_c.blueIdx = R::InternalIndexOf(c);
            g_c.blueOn = body;
            g_c.blueOnIdx = R::InternalIndexOf(body);
        }
        UE_LOGI("teto_visit: Miku's blue glow %s on %p", c ? "on" : "NOT made", body);
    }
    static int64_t s_nextPulse = 0;
    const int64_t now = NowMs();
    if (now < s_nextPulse) return;
    s_nextPulse = now + 50;
    const float t = static_cast<float>(now % 100000) / 1000.f;
    const float s = 0.5f + 0.5f * std::sin(t * kGlowPulseHz * 6.2831853f);
    const float span = 1.f - kGlowPulseLow;
    if (RedLive()) E::SetLightIntensity(g_c.redLight, kGlowIntensity * (kGlowPulseLow + span * s));
    if (BlueLive()) E::SetLightIntensity(g_c.blueLight, kGlowIntensity * (kGlowPulseLow + span * (1.f - s)));
}

// Miku's own peer (damage is the victim's machine's): the game's spawn invulnerability, mainPlayer_C.startInvinc
// (revive_protection's flag, which Add Player Damage and kill refuse on), held on her pawn while the host's phase is
// the duet's or the song's. Teto's copy has no health and no collision: nothing can harm her.
void ReleaseInvinc(const char* why) {
    if (!g_c.invincPawn) return;
    const bool live = R::IsLiveByIndex(g_c.invincPawn, g_c.invincIdx);
    // a revive's own window holds the same flag: left to it
    const bool cleared = live && !coop::revive_protection::Active() && E::WriteMainPlayerStartInvinc(g_c.invincPawn, false);
    UE_LOGI("teto_visit: Miku's song guard off (%s), flag cleared %d", why, cleared ? 1 : 0);
    g_c.invincPawn = nullptr;
    g_c.invincIdx = -1;
}

void TickInvinc() {
    auto& reg = coop::players::Registry::Get();
    const bool want = g_c.active && SingPhase(g_c.phase) && g_c.mikuSlot < coop::players::kMaxPeers &&
                      static_cast<int>(g_c.mikuSlot) == static_cast<int>(reg.LocalPeerId());
    void* me = reg.Local();
    if (!want || !me || !R::IsLive(me)) {
        if (g_c.invincPawn) ReleaseInvinc(want ? "her body is gone" : "the song is over");
        return;
    }
    if (g_c.invincPawn && g_c.invincPawn != me) ReleaseInvinc("a new body");
    const int64_t now = NowMs();
    if (now < g_c.nextInvincAt) return;
    g_c.nextInvincAt = now + 250;
    bool on = false;
    if (g_c.invincPawn == me && E::ReadMainPlayerStartInvinc(me, on) && on) return;
    if (E::WriteMainPlayerStartInvinc(me, true)) {
        if (g_c.invincPawn != me) UE_LOGI("teto_visit: Miku's song guard on (startInvinc held on %p)", me);
        g_c.invincPawn = me;
        g_c.invincIdx = R::InternalIndexOf(me);
    }
}

void BeginLocal(const Pt& feet, uint32_t eventMs) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    g_c.yaw = g_c.targetYaw = YawTo(kDoorSpot, kFrontDoor);
    SpawnCopy(feet);
    HV::WorldWarm(kSongFallback);
    HV::WorldWarm(kDuetSong);
    UE_LOGI("teto_visit: the visit began here at %u ms of its clock", eventMs);
}

void EndLocal(const char* why) {
    if (!g_c.active) return;
    if (g_c.placedVoice) HV::ChatStopAt();
    StopSong();
    DropSongGlow();
    ReleaseInvinc(why);
    if (BreadLive()) E::DestroyActor(g_c.bread);
    const bool eventCleared = ActorLive() && g_c.eventSet && ue_wrap::votv_lib::SetEvent(false, true, g_c.actor);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    UE_LOGI("teto_visit: the visit ended here (%s), event state cleared %d", why, eventCleared ? 1 : 0);
    g_c = Copy{};
}

// Plays line `order` of `scene` here: her line (and King Kai's aside) at her copy -- a callout louder and farther --
// a MIKU line at `speaker`'s body; the subtitle within earshot of whoever says it. Returns the line's length in ms;
// 0 when this peer has no such row.
int PlayLine(uint8_t scene, int order, uint8_t speaker) {
    coop::hero_chatter::EventLine row;
    if (scene > N::kTetoSceneLast || !FindRow(scene, order, row)) {
        UE_LOGW("teto_visit: no chatter.tsv row %s %d here -- skipped", scene <= N::kTetoSceneLast ? kSceneIds[scene] : "?",
                order);
        return 0;
    }
    const bool visitor = speaker == N::kStorySpeakerVisitor;
    const bool callout = scene == N::kTetoSceneCallout;
    const std::string role = row.role.empty() ? std::string("TETO") : row.role;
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
                played = callout ? HV::ChatPlayAt(row.file, at.x, at.y, at.z, kCalloutGain, kCalloutRangeCm)
                                 : HV::ChatPlayAt(row.file, at.x, at.y, at.z);
                g_c.placedVoice = played;
            } else {
                played = HV::ChatPlay(row.file, speaker, localSpeaker, true);   // a story line
            }
        }
    }
    if (ms <= 0) ms = std::clamp(static_cast<int>(row.text.size()) * 60 + 800, 1800, 9000);
    bool near = localSpeaker && !row.text.empty();
    if (!near && !row.text.empty()) {
        void* me = reg.Local();
        near = me && R::IsLive(me) && Dist3D(PlaceOf(me), at) <= (callout ? kCalloutRangeCm : kHearCm);
    }
    if (near) coop::chat_feed::Push(SpeakerName(role) + ": " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("teto_visit: %s line %d by %s (speaker %u)%s, %d ms", kSceneIds[scene], order, role.c_str(),
            static_cast<unsigned>(speaker), played ? " (voiced)" : " (subtitle only)", ms);
    return ms;
}

// Every peer: Miku's song while the phase is the song's, from where it stands on the host's clock.
void TickSong() {
    if (!g_c.active || g_c.phase != kPhSong) {
        if (g_c.songOn) StopSong();
        return;
    }
    if (g_c.songOn || g_c.songStartAt == 0) return;
    std::string name;
    if (g_c.mikuSlot < coop::players::kMaxPeers) {
        const bool local = g_c.mikuSlot == coop::players::Registry::Get().LocalPeerId();
        name = SkinOf(g_c.mikuSlot, local);
    }
    if (!name.empty()) HV::WorldWarm(name.c_str());
    HV::WorldWarm(kSongFallback);
    HV::WorldWarm(kDuetSong);
    const char* use = HV::WorldClipCount(kDuetSong, HV::Event::Song) > 0                      ? kDuetSong
                      : !name.empty() && HV::WorldClipCount(name.c_str(), HV::Event::Song) > 0 ? name.c_str()
                      : HV::WorldClipCount(kSongFallback, HV::Event::Song) > 0                ? kSongFallback
                                                                                              : nullptr;
    if (!use) return;   // warming: tried again next tick
    const int64_t from = std::max<int64_t>(0, NowMs() - g_c.songStartAt);
    const int take = HV::WorldPlay(kSongChannel, use, HV::Event::Song, 0, false, g_c.pos.x, g_c.pos.y,
                                   g_c.pos.z + kChestAboveFeet, kSongGain, static_cast<uint32_t>(from));
    if (take < 0) return;
    HV::WorldRange(kSongChannel, kSongRangeCm);
    g_c.songOn = true;
    UE_LOGI("teto_visit: Miku's song (%s) plays from %lld ms", use, static_cast<long long>(from));
}

// Every peer, her run-off: the copy shrinks from kRunShrinkFromMs to nothing at kRunGoneMs on the host's event clock
// (her material has no opacity to fade), her night light dims with her, and at nothing she is hidden in a warp poof.
void TickRunFade() {
    if (g_c.phase != kPhWalkOut || g_c.runAt < 0) return;
    const int64_t in = EventMs() - g_c.runAt;
    float share = 1.f;
    if (in >= kRunGoneMs) share = 0.f;
    else if (in > kRunShrinkFromMs) {
        const float t = static_cast<float>(in - kRunShrinkFromMs) / static_cast<float>(kRunGoneMs - kRunShrinkFromMs);
        share = 1.f - t * t * (3.f - 2.f * t);   // smoothstep down
    }
    if (!ActorLive()) return;
    if (std::fabs(share - g_c.shownShare) > 0.01f || (share <= 0.f && g_c.shownShare > 0.f)) {
        const float s = kScale * std::max(share, 0.02f);
        E::SetActorScale3D(g_c.actor, ue_wrap::FVector{s, s, s});
        coop::visitor_light::SetShare(g_c.actor, share);
        g_c.shownShare = share;
    }
    if (share <= 0.f && !g_c.poofed) {
        g_c.poofed = true;
        E::SetActorHiddenInGame(g_c.actor, true);
        const bool fx = coop::jack_actors::Emit(kPoofFx, ue_wrap::FVector{g_c.pos.x, g_c.pos.y, g_c.pos.z + 90.f},
                                                kPoofScale);
        UE_LOGI("teto_visit: she is gone in her run (%lld ms), poof %d", static_cast<long long>(in), fx ? 1 : 0);
    }
}

void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    coop::visitor_light::Tick();
    if (!ActorLive() && g_c.actor) {
        UE_LOGW("teto_visit: her copy is gone from the world -- made again once a player stands in one");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.eventSet = false;   // the event state went with the world; the new copy sets it again
        g_c.redLight = nullptr; // her red glow went with the copy; the new copy gets its own
        g_c.redIdx = -1;
        g_c.bread = nullptr;
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!host) {
        // On her run-off the target is led by her speed (up to 200 ms past the last pose) and eased harder, so the
        // copy keeps up at 14 m/s instead of trailing a pose behind.
        const bool run = g_c.phase == kPhWalkOut && g_c.cueAt != 0;
        const float lead = run ? static_cast<float>(std::min<int64_t>(NowMs() - g_c.cueAt, 200)) / 1000.f : 0.f;
        const Pt aim{g_c.target.x + g_c.vel.x * lead, g_c.target.y + g_c.vel.y * lead, g_c.target.z + g_c.vel.z * lead};
        const float d = Dist3D(g_c.pos, aim);
        const float k = d > 1500.f ? 1.f : std::min(1.f, static_cast<float>(dtMs) / 1000.f * (run ? 18.f : 10.f));
        g_c.pos.x += (aim.x - g_c.pos.x) * k;
        g_c.pos.y += (aim.y - g_c.pos.y) * k;
        g_c.pos.z += (aim.z - g_c.pos.z) * k;
        const float dy = std::fmod(g_c.targetYaw - g_c.yaw + 540.f, 360.f) - 180.f;
        g_c.yaw += dy * k;
    }
    TickRunFade();
    PlaceActor(g_c.pos, g_c.yaw);
    if (ActorLive() && !BreadLive() && BreadInHand(g_c.phase)) SpawnBread();
    if (BreadLive()) E::SetActorHiddenInGame(g_c.bread, !BreadInHand(g_c.phase));
    if (g_c.clip != g_c.shownClip || g_c.clipSeq != g_c.shownSeq) {
        if (PlayClip(g_c.clip) || !ActorLive()) {
            g_c.shownClip = g_c.clip;
            g_c.shownSeq = g_c.clipSeq;
        }
    }
    if (g_c.placedVoice) HV::ChatMoveAt(g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet);
    if (g_c.songOn) HV::WorldMove(kSongChannel, g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestAboveFeet);
    TickSong();
    TickSongGlow();
    TickInvinc();
}

// ---- the wire ----
N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventTeto;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = g_c.clip;
    p.clipSeq = g_c.clipSeq;
    p.speaker = g_c.mikuSlot;
    if (g_c.phase == kPhSong && g_c.songStartAt != 0)
        p.order = static_cast<uint8_t>(std::clamp<int64_t>((NowMs() - g_c.songStartAt) / 1000, 0, 255));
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

void SetClip(uint8_t clip, bool restart = false) {
    if (clip == g_c.clip && !restart) return;
    g_c.clip = clip;
    ++g_c.clipSeq;
    g_c.lastPoseAt = 0;
    g_r.clipBackAt = kClipDefs[clip].loop ? 0 : EventMs() + static_cast<int64_t>(g_clipSec[clip] * 1000.f);
}

void SetPhase(uint8_t ph) {
    g_c.phase = ph;
    g_r.phaseAt = EventMs();
    g_r.pathIdx = 0;
    g_c.lastPoseAt = 0;
    UE_LOGI("teto_visit: phase %u at %lld ms", static_cast<unsigned>(ph), static_cast<long long>(g_r.phaseAt));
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

// HOST: every line of `scene` queued, a MIKU row at `mikuSlot`'s body, the rest at her copy.
void QueueScene(uint8_t scene, int from = 1, int to = 99) {
    const int n = std::min(SceneLines(scene), to);
    for (int i = from; i <= n; ++i) {
        const uint8_t sp = RoleOf(scene, i) == "MIKU" && g_c.mikuSlot < coop::players::kMaxPeers
                               ? g_c.mikuSlot
                               : N::kStorySpeakerVisitor;
        g_r.queue.push_back(Step{scene, static_cast<uint8_t>(i), sp});
    }
    if (n <= 0) UE_LOGW("teto_visit: no %s rows in chatter.tsv -- that scene is skipped", kSceneIds[scene]);
}

// ---- the host's run ----

float TurnToward(float yaw, float want, int64_t dtMs) {
    const float d = std::fmod(want - yaw + 540.f, 360.f) - 180.f;
    const float step = kTurnDegS * static_cast<float>(dtMs) / 1000.f;
    return std::fabs(d) <= step ? want : yaw + (d > 0 ? step : -step);
}

// The ground under `p` (static + dynamic, the players ignored, a walkable face), from a little over her feet.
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

// The gamemode's own spawn of one item of its list at `at` (vegeta_drop's SpawnRow). The actor, or null.
void* SpawnRow(const wchar_t* name, const ue_wrap::FVector& at) {
    void* gamemode = ue_wrap::world_singleton::Gamemode();
    void* fn = gamemode ? R::FindFunction(R::ClassOf(gamemode), L"spawnPropThroughGamemode") : nullptr;
    if (!fn) return nullptr;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return nullptr;
    const R::FName row = ue_wrap::fname_utils::StringToFName(name);
    const ue_wrap::FTransform xform = ue_wrap::MakeTransform(at);
    if (!f.SetRaw(L"prop", &row, sizeof(row)) || !f.SetRaw(L"InputPin", &xform, sizeof(xform)) ||
        !f.Set<int32_t>(L"Amount", 1) || !ue_wrap::Call(gamemode, f))
        return nullptr;
    return f.Get<void*>(L"actor ");  // the out pin's name carries a trailing space in the game's graph
}

// HOST: her bread becomes a real prop at `at` (prop sync carries it to every peer).
void HostLeaveBread(const Pt& at, const char* where) {
    void* b = SpawnRow(kBreadRow, ue_wrap::FVector{at.x, at.y, at.z + 40.f});
    if (b) UE_LOGI("teto_visit: her bread is left %s (%p)", where, b);
    else UE_LOGW("teto_visit: the gamemode made no '%ls' -- no bread left %s", kBreadRow, where);
}

// HOST, the duet and the song: she walks after Miku and keeps about 2 m off (hyperion_bots' Follow, cut down: the
// NavMesh path from engine_nav, straight at her when there is none, feet on a floor trace; left far behind, she steps
// in beside her). Her copy has no collision, so no doors. A one-shot (the give, a wave) finishes first.
void FollowMiku(int64_t ms, int64_t dtMs, const Pt& miku) {
    Pt feet = miku;   // a player's place is the capsule's middle: her feet are on the floor under it
    float fz = 0.f;
    if (GroundZ(miku, fz)) feet.z = fz;
    const float d = Dist2D(g_c.pos, feet);
    if (d > kFollowWarpCm) {
        if (g_r.farSince == 0) g_r.farSince = ms;
        if (ms - g_r.farSince >= kFollowWarpMs) {
            g_r.farSince = 0;
            const float k = kFollowKeepCm / d;
            g_c.pos = {feet.x + (g_c.pos.x - feet.x) * k, feet.y + (g_c.pos.y - feet.y) * k, feet.z};
            float z = 0.f;
            Pt probe = g_c.pos;
            probe.z = feet.z;
            if (GroundZ(probe, z)) g_c.pos.z = z;
            g_c.yaw = YawTo(g_c.pos, feet);
            g_r.pathAt = 0;
            UE_LOGI("teto_visit: left %.0f m behind -- she steps in beside Miku", static_cast<double>(d / 100.f));
            return;
        }
    } else {
        g_r.farSince = 0;
    }
    if (g_c.clip != kWalk && g_c.clip != kIdle) return;   // a one-shot finishes first
    if (!g_r.following && d > kFollowStartCm) g_r.following = true;
    if (g_r.following && d < kFollowStopCm) g_r.following = false;
    if (!g_r.following) {
        if (g_c.clip == kWalk) SetClip(kIdle);
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, feet), dtMs);
        return;
    }
    if (g_c.clip != kWalk) SetClip(kWalk);
    const Pt goal{feet.x + (g_c.pos.x - feet.x) * (kFollowKeepCm / d), feet.y + (g_c.pos.y - feet.y) * (kFollowKeepCm / d),
                  feet.z};
    void* ctx = coop::players::Registry::Get().Local();
    if (ctx && R::IsLive(ctx) && (g_r.pathAt == 0 || ms - g_r.pathAt > kFollowRepathMs || Dist2D(goal, g_r.pathGoal) > 150.f)) {
        g_r.pathAt = ms;
        g_r.pathGoal = goal;
        g_r.pathIdx2 = 1;
        g_r.path.clear();
        std::vector<ue_wrap::FVector> pts;
        const ue_wrap::FVector a{g_c.pos.x, g_c.pos.y, g_c.pos.z}, b{goal.x, goal.y, goal.z};
        bool ok = E::FindNavPath(ctx, a, b, pts);
        if (!ok) {
            const ue_wrap::FVector ext{150.f, 150.f, 300.f};
            ue_wrap::FVector a2 = a, b2 = b;
            const bool pa = E::ProjectToNav(ctx, a, ext, &a2), pb = E::ProjectToNav(ctx, b, ext, &b2);
            if (pa || pb) ok = E::FindNavPath(ctx, a2, b2, pts);
        }
        if (ok && pts.size() >= 2) g_r.path = std::move(pts);
    }
    Pt next = goal;
    while (g_r.pathIdx2 < g_r.path.size() &&
           Dist2D(g_c.pos, Pt{g_r.path[g_r.pathIdx2].X, g_r.path[g_r.pathIdx2].Y, 0.f}) < 40.f)
        ++g_r.pathIdx2;
    if (g_r.pathIdx2 < g_r.path.size()) next = {g_r.path[g_r.pathIdx2].X, g_r.path[g_r.pathIdx2].Y, g_r.path[g_r.pathIdx2].Z};
    const float speed = d <= kFollowRunCm ? kWalkSpeed
                                          : std::min(kFollowFastSpeed, kWalkSpeed + (d - kFollowRunCm) * 2.5f);
    const float step = speed * static_cast<float>(dtMs) / 1000.f;
    const float dn = Dist2D(g_c.pos, next);
    if (dn > 0.1f) {
        const float m = std::min(dn, step);
        g_c.pos.x += (next.x - g_c.pos.x) * m / dn;
        g_c.pos.y += (next.y - g_c.pos.y) * m / dn;
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, next), dtMs * 3);
    }
    // the floor under her, traced from the higher of her feet and Miku's (stairs up)
    Pt probe = g_c.pos;
    probe.z = std::max(g_c.pos.z, feet.z);
    float z = 0.f;
    if (GroundZ(probe, z)) g_c.pos.z = z;
    else g_c.pos.z += (feet.z - g_c.pos.z) * 0.1f;
}

// HOST: the NavMesh path from her to `goal` (FollowMiku's query, with its ProjectToNav retry). False: none.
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

// Kam 12-12 ("Teto kinda just... dont GAF when her times up.. walked straight thru the whole base"): her time is up --
// she bolts away from the nearest player at kRunSpeed, toward the yard or the front door (whichever lies away from
// him), else straight away, on the NavMesh path where there is one, and shrinks to nothing (TickRunFade) in ~2 s.
void StartWalkOut(const char* why) {
    SetPhase(kPhWalkOut);
    g_r.following = false;
    g_c.runAt = g_r.phaseAt;
    g_c.poofed = false;
    SetClip(kRun, true);
    // away from the nearest player (none: toward the yard)
    const int nOut = static_cast<int>(sizeof(kPathOut) / sizeof(kPathOut[0]));
    const Pt yard = kPathOut[nOut - 1];
    float best = 1e30f;
    Pt from = g_c.pos;
    bool anyone = false;
    for (const Target& t : LivePlayers()) {
        const float d = Dist2D(t.at, g_c.pos);
        if (d < best) { best = d; from = t.at; anyone = true; }
    }
    Pt away{g_c.pos.x - from.x, g_c.pos.y - from.y, 0.f};
    if (!anyone || std::sqrt(away.x * away.x + away.y * away.y) < 1.f) away = {yard.x - g_c.pos.x, yard.y - g_c.pos.y, 0.f};
    float al = std::sqrt(away.x * away.x + away.y * away.y);
    if (al < 1.f) { away = {1.f, 0.f, 0.f}; al = 1.f; }
    away.x /= al;
    away.y /= al;
    // the yard or the door spot, whichever heads most away from him (and at all away); else straight away
    const Pt cands[] = {yard, kDoorSpot};
    Pt goal{g_c.pos.x + away.x * kRunAwayCm, g_c.pos.y + away.y * kRunAwayCm, g_c.pos.z};
    float bestDot = 0.2f;
    const char* to = "straight away";
    for (int i = 0; i < 2; ++i) {
        const float dx = cands[i].x - g_c.pos.x, dy = cands[i].y - g_c.pos.y, dl = std::sqrt(dx * dx + dy * dy);
        if (dl < 400.f) continue;
        const float dot = (dx * away.x + dy * away.y) / dl;
        if (dot > bestDot) { bestDot = dot; goal = cands[i]; to = i == 0 ? "the yard" : "the front door"; }
    }
    const bool nav = NavPathTo(goal, g_r.runPath);
    g_r.runIdx = 1;
    const float gx = goal.x - g_c.pos.x, gy = goal.y - g_c.pos.y, gl = std::sqrt(gx * gx + gy * gy);
    g_r.runDir = gl > 1.f ? Pt{gx / gl, gy / gl, 0.f} : away;
    UE_LOGI("teto_visit: she runs off (%s) toward %s, %s", why, to,
            nav ? "on the NavMesh path" : "straight (no NavMesh path)");
}

void StartNote(const char* why) {
    SetPhase(kPhNote);
    g_r.queue.clear();
    QueueScene(N::kTetoSceneNote, 1, 1);
    SetClip(kIdle);
    UE_LOGI("teto_visit: no Miku (%s) -- the note", why);
}

void StartTalk(int slot) {
    g_c.mikuSlot = static_cast<uint8_t>(slot);
    SetPhase(kPhTalk);
    g_r.queue.clear();
    QueueScene(N::kTetoSceneArrive);
    QueueScene(N::kTetoSceneVisit);
    QueueScene(N::kTetoSceneArgue);
    SetClip(kWave, true);
    UE_LOGI("teto_visit: Miku (slot %d) came to her", slot);
}

void HostEnd(const char* why) {
    SetPhase(kPhEnded);
    Send(PoseNow(N::kStoryOpEnd));
    EndLocal(why);
    g_r = Run{};
}

void HostRun(int64_t dtMs) {
    const int64_t ms = EventMs();
    if (ms >= kVisitCapMs) { HostEnd("the visit's cap"); return; }
    // Update 7 stability: Perfect Cell's visit (radio-started, it waits for nobody) takes the front door -- she walks
    // off, as Buu and Vegeta leave when he comes, so two visitors never stand and talk at the door at once.
    if (coop::perfect_cell::Active() && g_c.phase >= kPhWait && g_c.phase < kPhWalkOut) {
        g_r.queue.clear();
        StartWalkOut("Perfect Cell came");
    }
    const bool talking = TickLines(ms);
    if (g_r.clipBackAt != 0 && ms >= g_r.clipBackAt) {
        g_r.clipBackAt = 0;
        SetClip(g_c.phase == kPhWalkOut ? kRun : kIdle);
    }
    Pt miku{};
    const bool mikuHere = g_c.mikuSlot < coop::players::kMaxPeers && BodyAt(g_c.mikuSlot, miku);
    switch (g_c.phase) {
    case kPhWait: {
        // whom she faces: the nearest player within kLookCm, else the door
        const std::vector<Target> players = LivePlayers();
        float want = YawTo(g_c.pos, kFrontDoor), best = kLookCm;
        for (const Target& t : players) {
            const float d = Dist2D(t.at, g_c.pos);
            if (d < best) { best = d; want = YawTo(g_c.pos, t.at); }
        }
        g_c.yaw = TurnToward(g_c.yaw, want, dtMs);
        if (ms >= g_r.nextScan) {
            g_r.nextScan = ms + kScanMs;
            bool anyMiku = false;
            for (const Target& t : players) {
                const bool isMiku = IsMikuSkin(SkinOf(t.slot, t.local));
                anyMiku |= isMiku;
                const bool near = Dist2D(t.at, g_c.pos) <= kMeetCm && std::fabs(t.at.z - g_c.pos.z) <= kMeetDzCm;
                if (!near) continue;
                if (isMiku && !talking) { StartTalk(t.slot); return; }
                if (!isMiku && t.slot >= 0 && t.slot < coop::players::kMaxPeers && !g_r.greeted[t.slot] &&
                    LineFree(ms) && ms >= g_r.nextHelloAt && SceneLines(N::kTetoSceneHello) > 0) {
                    g_r.greeted[t.slot] = true;
                    const int n = SceneLines(N::kTetoSceneHello);
                    g_r.queue.push_back(Step{N::kTetoSceneHello, static_cast<uint8_t>((g_r.nextHello - 1) % n + 1),
                                             N::kStorySpeakerVisitor});
                    ++g_r.nextHello;
                    g_r.nextHelloAt = ms + kHelloGapMs;
                    SetClip(kWave, true);
                    TickLines(ms);
                    UE_LOGI("teto_visit: slot %d (not Miku) walked up -- hello", t.slot);
                }
            }
            if (anyMiku) g_r.noMikuSince = 0;
            else if (g_r.noMikuSince == 0) g_r.noMikuSince = ms;
            const int64_t grace = g_testEnv == 2 ? 0 : kNoMikuMs;
            if (!anyMiku && ms - g_r.noMikuSince >= grace && LineFree(ms)) { StartNote("no Miku in the session"); return; }
            if (ms >= kWaitMs && LineFree(ms)) { StartNote("nobody Miku came in 8 min"); return; }
        }
        if (ms >= g_r.nextCallout && LineFree(ms)) {
            const int n = SceneLines(N::kTetoSceneCallout);
            if (n > 0) {
                int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n)) + 1;
                if (n > 1 && pick == g_r.lastCallout) pick = pick % n + 1;
                g_r.lastCallout = pick;
                g_r.queue.push_back(Step{N::kTetoSceneCallout, static_cast<uint8_t>(pick), N::kStorySpeakerVisitor});
                SetClip(kWave, true);
                TickLines(ms);
            }
            g_r.nextCallout = std::max(ms, g_r.lineFreeAt) + kCalloutMinMs +
                              static_cast<int64_t>(g_rng() % static_cast<unsigned>(kCalloutMaxMs - kCalloutMinMs + 1));
        }
        break;
    }
    case kPhTalk:
        if (mikuHere) g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, miku), dtMs);
        if (!talking) {
            // The trade (TETO_ARGUE 3-4): the bread to Miku, then the duet.
            const Pt at = mikuHere ? Pt{(g_c.pos.x + miku.x) * 0.5f, (g_c.pos.y + miku.y) * 0.5f, g_c.pos.z} : g_c.pos;
            HostLeaveBread(at, "for Miku");
            SetPhase(kPhDuet);
            SetClip(kGive, true);
            HV::WorldWarm(kSongFallback);
            HV::WorldWarm(kDuetSong);
            QueueScene(N::kTetoSceneDuet);
        }
        break;
    case kPhDuet:
        if (mikuHere) FollowMiku(ms, dtMs, miku);   // Kam 12-12: she follows Miku while they sing
        if (!talking) {
            SetPhase(kPhSong);
            g_c.songStartAt = NowMs();
            g_r.songKnown = false;
            g_r.songMs = kSongDefaultMs;
        }
        break;
    case kPhSong: {
        if (mikuHere) FollowMiku(ms, dtMs, miku);
        const int64_t in = ms - g_r.phaseAt;
        if (!g_r.songKnown) {
            std::string name;
            if (g_c.mikuSlot < coop::players::kMaxPeers)
                name = SkinOf(g_c.mikuSlot, g_c.mikuSlot == coop::players::Registry::Get().LocalPeerId());
            int len = HV::WorldClipMs(kDuetSong, HV::Event::Song, 0);   // the duet's own track first
            if (len <= 0 && !name.empty()) len = HV::WorldClipMs(name.c_str(), HV::Event::Song, 0);
            if (len <= 0) len = HV::WorldClipMs(kSongFallback, HV::Event::Song, 0);
            if (len > 0) {
                g_r.songKnown = true;
                g_r.songMs = std::min<int64_t>(len, kSongMaxMs);
                UE_LOGI("teto_visit: the song runs %lld ms", static_cast<long long>(g_r.songMs));
            } else if (in >= kSongNoClipMs) {
                UE_LOGW("teto_visit: no Miku song clip on the host (hero voices off, or no %s.song1.wav) -- skipped",
                        kSongFallback);
                g_r.songMs = 0;
                g_r.songKnown = true;
            }
        }
        if (g_r.songKnown && in >= g_r.songMs + 1000) {
            g_r.following = false;   // the song is over: she stops where she is to say goodbye
            SetPhase(kPhBye);
            QueueScene(N::kTetoSceneBye);
            SetClip(kWave, true);
        }
        break;
    }
    case kPhBye:
        if (mikuHere) g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, miku), dtMs);
        if (!talking) StartWalkOut("she said goodbye");
        break;
    case kPhNote:
        g_c.yaw = TurnToward(g_c.yaw, YawTo(g_c.pos, kFrontDoor), dtMs);
        if (!talking) {
            Pt at{(g_c.pos.x + kFrontDoor.x) * 0.5f, (g_c.pos.y + kFrontDoor.y) * 0.5f, g_c.pos.z};
            HostLeaveBread(at, "at the front door");
            SetPhase(kPhNoteLeft);
            SetClip(kGive, true);
            QueueScene(N::kTetoSceneNote, 2);
        }
        break;
    case kPhNoteLeft:
        if (!talking) StartWalkOut("she left the bread");
        break;
    case kPhWalkOut: {
        // her run-off: along the NavMesh path, then straight on; gone (TickRunFade) by kRunGoneMs, ended at kRunEndMs
        if (ms - g_r.phaseAt >= kRunEndMs) { HostEnd("she ran off and faded away"); return; }
        if (g_c.clip != kRun) SetClip(kRun);
        float left = kRunSpeed * static_cast<float>(dtMs) / 1000.f;
        float toZ = g_c.pos.z;
        for (int guard = 0; left > 0.01f && guard < 8; ++guard) {
            Pt next{g_c.pos.x + g_r.runDir.x * 1000.f, g_c.pos.y + g_r.runDir.y * 1000.f, g_c.pos.z};
            const bool onPath = g_r.runIdx < g_r.runPath.size();
            if (onPath) next = {g_r.runPath[g_r.runIdx].X, g_r.runPath[g_r.runIdx].Y, g_r.runPath[g_r.runIdx].Z};
            toZ = next.z;
            const float d = Dist2D(g_c.pos, next);
            if (d < 0.1f) {
                if (onPath) ++g_r.runIdx;
                else break;
                continue;
            }
            const float m = std::min(d, left);
            const float dx = (next.x - g_c.pos.x) / d, dy = (next.y - g_c.pos.y) / d;
            g_c.pos.x += dx * m;
            g_c.pos.y += dy * m;
            g_c.yaw = YawTo(Pt{0.f, 0.f, 0.f}, Pt{dx, dy, 0.f});
            left -= m;
            if (onPath && m >= d) {
                g_r.runDir = {dx, dy, 0.f};   // past the path's end she keeps this heading
                ++g_r.runIdx;
            }
        }
        float z = 0.f;
        if (GroundZ(g_c.pos, z)) g_c.pos.z = z;
        else g_c.pos.z += (toZ - g_c.pos.z) * 0.2f;
        break;
    }
    default:
        break;
    }
}

// HOST: the visit begins here and on every peer.
void HostStart(const char* why) {
    if (g_c.active) return;
    Pt spot = kDoorSpot;
    float z = 0.f;
    if (GroundZ(spot, z)) spot.z = z;
    BeginLocal(spot, 0);
    g_r = Run{};
    g_r.nextCallout = kFirstCalloutMs;
    SetPhase(kPhWait);
    SetClip(kIdle, true);
    Send(PoseNow(N::kStoryOpStart));
    UE_LOGI("teto_visit: Kasane Teto's visit begins (%s) at the front door (%.0f, %.0f, %.0f)", why, spot.x, spot.y,
            spot.z);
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

// The block she last came in, per save: <mod data dir>/teto_visit.txt, "<save slot, UTF-8>\t<block>" a line
// (majin_buu's days file shape).
std::wstring WindowFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\teto_visit.txt";
}
std::vector<std::string> ReadWindowLines() {
    std::vector<std::string> lines;
    const std::wstring path = WindowFile();
    if (path.empty()) return lines;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}
int LoadWindow() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return -1;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadWindowLines())
        if (l.compare(0, key.size(), key) == 0) return std::atoi(l.c_str() + key.size());
    return -1;
}
void StoreWindow(int window) {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = WindowFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadWindowLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    bytes += key + std::to_string(window) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("teto_visit: her visit was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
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
    g_doneWindow = LoadWindow();
    g_rollDay = -1;
    g_rollHour = -1;
    g_testDone = false;
}

bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
           coop::yamcha_visit::Active() || coop::flight23_entity::Active() || coop::roach_entity::Active() || HV::StoryActive() ||
           coop::jack_calls::HostCallBusy();   // Kam 12-12: a Jack call rings or runs -- she comes after it
}

void PollTest(int64_t now) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_TETO_TEST") == 0 && v && (v[0] == '1' || v[0] == '2')) ? v[0] - '0' : 0;
        std::free(v);
        if (g_testEnv) UE_LOGI("teto_visit: VOTVCOOP_TETO_TEST=%d -- she comes %lld s after a world loads", g_testEnv,
                               static_cast<long long>(kTestAfterMs / 1000));
    }
    if (!g_testEnv || !g_worldIn || g_testDone || now - g_worldInAt < kTestAfterMs) return;
    if (coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
        coop::jack_calls::HostCallBusy())
        return;
    g_testDone = true;
    HostStart("VOTVCOOP_TETO_TEST");
}

// The night roll: game days in blocks of kWindowDays; on each night of a block she has not come in, one roll for an
// hour in [kHourFrom, kHourTo), its chance (night + 1) / kWindowDays -- certain on the block's last night. At that hour
// she comes when a player is at the base and no other story event runs (else asked again each poll, and the next hour
// when nobody is home, until the night's hours end).
void PollNight() {
    if (!g_worldIn) return;
    int hour = -1;
    const int day = ReadDay(&hour);
    if (day < 0 || hour < 0) return;
    const int window = day / kWindowDays;
    if (window == g_doneWindow) return;
    if (day != g_rollDay) {
        g_rollDay = day;
        g_rollHour = -1;
        const int chance = ((day % kWindowDays) + 1) * 100 / kWindowDays;
        if (static_cast<int>(g_rng() % 100) < chance)
            g_rollHour = kHourFrom + static_cast<int>(g_rng() % static_cast<unsigned>(kHourTo - kHourFrom));
        UE_LOGI("teto_visit: day %d (block %d, %d%%) -- %s", day, window, chance,
                g_rollHour >= 0 ? "she comes tonight" : "not tonight");
        if (g_rollHour >= 0) UE_LOGI("teto_visit: ...at %02d:00", g_rollHour);
    }
    if (g_rollHour < 0 || hour < g_rollHour) return;
    if (OtherStoryOn()) return;
    int there = 0;
    for (const Target& t : LivePlayers())
        if (InPerimeter(t.at)) ++there;
    if (there == 0) {
        g_rollHour = hour + 1;
        if (g_rollHour >= kHourTo) {
            UE_LOGI("teto_visit: day %d -- nobody at the base before her hours ended, so not tonight", day);
            g_rollHour = -1;
        }
        return;
    }
    g_rollHour = -1;
    g_doneWindow = window;
    StoreWindow(window);
    char why[64];
    std::snprintf(why, sizeof(why), "the night roll, day %d %02d:00", day, hour);
    HostStart(why);
}

}  // namespace

void Install(coop::net::Session* session) { g_session.store(session, std::memory_order_release); }

void Tick() {
    HV::SetStory("teto", g_c.active);   // hero_voice's story priority while she is there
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
    // her run-off: its start on the host's event clock (the first cue of it), and her speed for the client's lead
    if (p.phase == kPhWalkOut) {
        if (g_c.runAt < 0) g_c.runAt = static_cast<int64_t>(p.eventMs);
        const int64_t now = NowMs();
        const float sec = static_cast<float>(now - g_c.cueAt) / 1000.f;
        if (g_c.cueAt != 0 && g_c.phase == kPhWalkOut && sec > 0.02f && sec < 0.5f)
            g_c.vel = {(at.x - g_c.target.x) / sec, (at.y - g_c.target.y) / sec, (at.z - g_c.target.z) / sec};
        else
            g_c.vel = {};
        g_c.cueAt = now;
    }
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
    // A start or pose cue: the Miku she talks to, and the song's place on the host's clock.
    g_c.mikuSlot = p.speaker < coop::players::kMaxPeers ? p.speaker : 0xFF;
    if (p.phase == kPhSong && !g_c.songOn && g_c.songStartAt == 0)
        g_c.songStartAt = NowMs() - static_cast<int64_t>(p.order) * 1000;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active || g_c.phase == kPhEnded) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("teto_visit: joiner slot %d told of the visit in progress (phase %u, %u ms in)", slot,
            static_cast<unsigned>(g_c.phase), static_cast<unsigned>(EventMs()));
}

void OnDisconnect() {
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    g_r = Run{};
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }
bool Singing() { return g_c.active && (g_c.phase == kPhDuet || g_c.phase == kPhSong || g_c.songOn); }

}  // namespace coop::teto_visit
