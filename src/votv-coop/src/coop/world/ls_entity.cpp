// coop/world/ls_entity.cpp -- see coop/world/ls_entity.h.
//
// Reused (template rule): roach_entity end to end -- the copy (a SkeletalMeshActor wearing a pak mesh with its own
// skeleton and clips, PlayAnimation, collision off, the -90 yaw of the Blender pipeline), the game's event state on the
// copy (votv_lib::SetEvent), the host's ~10 Hz pose stream on StoryEvent with a client's led easing, the per-save file
// (atomic_file, save_transfer::HostSlot), the world-unload end, the VOTVCOOP_*_TEST start, the players list, the
// hero_voice world channels. starter_suitcase: the container spawned by the host and filled through the game's own
// spawnPropThroughGamemode + addItemAsObject (the prop and container lanes carry both). hyperion_bots: a base light
// switch pressed through its own use() (the switch lane sends it), sanity through hero_passives. blackout_drill /
// power_panel: the panel's own solar() blackout (the panel lane's seam broadcasts the canonical). miku_beam: the
// RadialForceActor push. flight23/roach: door doorOpen on the host (the door lane). laptop_sync: the base PC's power
// toggle (its 4 Hz edge poll sends it). wisp_tear_mirror: mainPlayer ragdollMode on the victim's own machine (here
// passOut, not death). coingun_arbiter: lib_C::sellObject, the game's own sale verb, watched at the script gate.
// clapfold/radio items: the list_props table read by column. notebook_sync: a sheet's pages (notebook::WritePages).

#include "coop/world/ls_entity.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_passives.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/save/save_transfer.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/flight23_entity.h"
#include "coop/world/majin_buu.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/roach_entity.h"
#include "coop/world/teto_visit.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/yamcha_visit.h"

#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/inventory.h"
#include "ue_wrap/actors/inventory_item.h"
#include "ue_wrap/actors/notebook.h"
#include "ue_wrap/actors/player_record.h"
#include "ue_wrap/actors/prop_flags.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/desk/comp_pane.h"
#include "ue_wrap/desk/console_desk.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/devices/laptop.h"
#include "ue_wrap/devices/lightswitch.h"
#include "ue_wrap/devices/power_control.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_audio.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_nav.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_widget.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/daynightcycle.h"
#include "ue_wrap/world/votv_lib.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <cwchar>
#include <map>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "ue_wrap/actors/vitals.h"
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace coop::ls_entity {
namespace {

namespace E  = ue_wrap::engine;
namespace R  = ue_wrap::reflection;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace CI = ue_wrap::container_inventory;
namespace LS = ue_wrap::lightswitch;
namespace PC = ue_wrap::power_control;
namespace SG = ue_wrap::script_gate;

// ---- the assets (ls.pak, mounted at /Game/Mods/VOTVCoop/ls/; Votv_mp\lightswitch\build_all.ps1) ----
constexpr const wchar_t* kMeshPath = L"/Game/Mods/VOTVCoop/ls/SK_LS.SK_LS";
constexpr const wchar_t* kClipPaths[] = {
    L"/Game/Mods/VOTVCoop/ls/A_LS_Idle.A_LS_Idle",   L"/Game/Mods/VOTVCoop/ls/A_LS_Stare.A_LS_Stare",
    L"/Game/Mods/VOTVCoop/ls/A_LS_Walk.A_LS_Walk",   L"/Game/Mods/VOTVCoop/ls/A_LS_Run.A_LS_Run",
    L"/Game/Mods/VOTVCoop/ls/A_LS_Scream.A_LS_Scream",
    L"/Game/Mods/VOTVCoop/ls/A_LS_Crawl.A_LS_Crawl",          // the crawler's (SK_LS_Crawl's skeleton): the chase
    L"/Game/Mods/VOTVCoop/ls/A_LS_CrawlIdle.A_LS_CrawlIdle"}; // the crawler still: twitching at a door
enum Clip : uint8_t { kClipIdle = 0, kClipStare, kClipWalk, kClipRun, kClipScream, kClipCrawl, kClipCrawlIdle, kClipCount };
// Kam 12-13: on her night-7 attack she is the crawling Slendrina (his model, scripts\build_crawl.py), every other
// appearance the stand-up one. Each copy plays only its own skeleton's clips (PlayClip maps one set onto the other).
constexpr const wchar_t* kCrawlMeshPath = L"/Game/Mods/VOTVCoop/ls/SK_LS_Crawl.SK_LS_Crawl";
constexpr int kCrawlMatSlots = 5;             // body, limbs, face, hair, eyes
constexpr float kYawOffset = -90.f;           // the Blender pipeline's mesh faces +Y in UE
constexpr float kChestCm = 140.f;             // her chest over her feet (she is 190 cm)
constexpr int kMatSlots = 2;                  // body, hair
constexpr const wchar_t* kHeartbeatPath = L"/Game/audio/effects/heartbeat1.heartbeat1";
// Her box: a container the game neither locks nor breaks (not in list_breakableProps; the old crate is nailed shut and
// both crates break -- Kam's first test broke it). The suitcase is the starter suitcase's class, proven openable.
// Kam 12-13 "an actual wood box that's immovable and unbreakable yet still lootable": the game's wooden crate
// (prop_container_crate_C, no lock), frozen with its physics off and her gate cancelling its damage and grabs.
constexpr const wchar_t* kBoxClassPaths[] = {
    L"/Game/objects/prop_container_crate.prop_container_crate_C",
    L"/Game/objects/prop_container_suitcase.prop_container_suitcase_C",
    L"/Game/objects/prop_treasureChest.prop_treasureChest_C"};
constexpr const wchar_t* kBoxClassNames[] = {L"prop_container_suitcase_C", L"prop_treasureChest_C",
                                             L"prop_container_oldCrate_C", L"prop_container_crate_C"};
constexpr const wchar_t* kPaperClassPath = L"/Game/objects/prop_notebook_paper.prop_notebook_paper_C";
constexpr const wchar_t* kNoteClasses[] = {L"prop_notebook_paper_C", L"prop_notebook_paperSheet_C", L"prop_paper_C",
                                           L"prop_notebook_uneditable_C", L"prop_notebook_paper_u_C",
                                           L"prop_notebook_paper_INFO_C", L"prop_notebook_C"};

// ---- her sounds: hero_voice world clips ls.<kind><N>.wav beside the paks ----
constexpr const char* kClipName = "ls";
constexpr int kChLoop = 23, kChShot = 24, kChWide = 25, kChCrawl = 26;   // hero_voice's world channels (kWorldChannels 26)
constexpr float kShotRangeCm = 4500.f, kChaseRangeCm = 7000.f;

// ---- the rules (Kam 12-13; numbers to confirm) ----
constexpr int kBoxDay = 10;                   // the crate comes from this game day
constexpr int kNightFrom = 20, kNightTo = 6;  // she acts 20:00-06:00
constexpr int kNights = 7;
constexpr float kVanishNearCm = 400.f;        // a player this near and she goes (night 1; nearer each night)
// Kam 12-13 "the later nights she gets closer and closer to you": her vanish distance and how close she shows up
// shrink with the night she is on.
int g_curNight = 1;
int64_t g_getUpAt = 0;   // a shove: this player is put back on their feet then
float VanishCm() { return std::max(150.f, kVanishNearCm - 45.f * static_cast<float>(std::clamp(g_curNight, 1, 7) - 1)); }
constexpr int64_t kLightVanishMs = 5000;      // light on her this long running and she goes
constexpr float kFlashDrainPerS = 1.f;        // a flashlight's battery (0..100) lost per second on her
constexpr float kFlashReachCm = 2500.f;
constexpr float kFlashCos = 0.966f;           // inside ~15 degrees of the view's middle
constexpr int64_t kLitReportMs = 250, kLitHoldMs = 450;
constexpr int64_t kPollBoxMs = 2000, kPollStateMs = 5000;
constexpr int64_t kTestAfterMs = 20000;
constexpr int64_t kPoseEveryMs = 100;
constexpr int64_t kFadeMs = 700;
constexpr int64_t kRevealCapMs = 240000;      // she stops waiting by her crate after this long
constexpr int64_t kApparitionMinMs = 25000, kApparitionMaxMs = 60000;
constexpr float kChaseSpeed = 340.f, kCatchCm = 130.f;   // Kam 12-13: slightly slower than a walk (~396)
constexpr int64_t kChaseCapMs = 180000;
constexpr int64_t kChaseScreamMs = 3000;      // she screams this long before the chase starts
// The nightly acts: one every kActEveryMs (night 1) .. kActEvery7Ms (night 7), +-35%.
constexpr int64_t kActEveryMs = 120000, kActEvery7Ms = 15000;   // between bursts: night 1 .. night 7 (geometric)
// The base (roach_entity's boxes, widened down for the basement).
struct Pt { float x, y, z; };
constexpr Pt kBaseCentre = {-460.f, 1360.f, 6250.f};
constexpr float kBaseReachCm = 3500.f, kBaseZMin = 5200.f, kBaseZMax = 7300.f;

// Her note (own words; Kam: "don't take anything, an ancient hungry evil wakes that craves power, the only way to
// stop her is to give her your power and energy" -- the battery hinted, never named).
const wchar_t* const kNotePages[] = {
    L"To whoever breaks this wall next:\n\n"
    L"PUT IT BACK. All of it.\n\n"
    L"This crate is not treasure. It is bait,\nand it is hers.\n\n"
    L"Something old sleeps below this floor.\n"
    L"The moment anything leaves this crate\nshe wakes, and she wakes HUNGRY.\n\n"
    L"She does not want the gold.\n"
    L"She wants what makes the lights burn.",
    L"She drinks the current out of the walls.\n"
    L"She will take your rooms one switch at a time,\n"
    L"and every night she will want more.\n\n"
    L"Light hurts her. Not for long.\n\n"
    L"There is one mercy. Feed her.\n"
    L"Give her your power, your stored energy,\n"
    L"a full cell of it, laid in this crate.\n"
    L"Then she sleeps, and she never comes back.\n\n"
    L"Do not sell what is hers.\n- R."};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};
float Rand(float a, float b) { return a + (b - a) * static_cast<float>(g_rng() % 10000u) / 10000.f; }
int RandInt(int n) { return n <= 0 ? 0 : static_cast<int>(g_rng() % static_cast<unsigned>(n)); }
N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    auto* s = Sess();
    return s && s->role() == N::Role::Host;
}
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
ue_wrap::FVector V(const Pt& p) { return ue_wrap::FVector{p.x, p.y, p.z}; }
bool NearBase(const Pt& p) { return Dist2D(p, kBaseCentre) < kBaseReachCm && p.z > kBaseZMin && p.z < kBaseZMax; }
std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// ---- the players (roach_entity's) ----
struct Target { int slot = -1; bool local = false; void* body = nullptr; Pt at{}; };
std::vector<Target> LivePlayers() {
    std::vector<Target> out;
    auto& reg = coop::players::Registry::Get();
    if (void* me = reg.Local(); me && R::IsLive(me)) out.push_back(Target{reg.LocalPeerId(), true, me, PlaceOf(me)});
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        if (!a || !R::IsLive(a) || !(rp->GetHealth() > 0.f)) continue;
        out.push_back(Target{slot, false, a, PlaceOf(a)});
    }
    return out;
}
bool Nearest(const Pt& from, Target& out, float* dist = nullptr) {
    float best = 1e30f;
    bool any = false;
    for (const Target& t : LivePlayers()) {
        const float d = Dist3D(from, t.at);
        if (d < best) { best = d; out = t; any = true; }
    }
    if (dist) *dist = best;
    return any;
}
void* Ctx() {
    void* me = coop::players::Registry::Get().Local();
    return me && R::IsLive(me) ? me : nullptr;
}
bool Clear(const Pt& a, const Pt& b) {
    void* ctx = Ctx();
    return ctx && ue_wrap::trace::LineBlockedStatDyn(ctx, V(a), V(b)) == 0;
}
bool OnNav(const Pt& p, Pt& out, float ext = 300.f) {
    void* ctx = Ctx();
    ue_wrap::FVector q{};
    if (!ctx || !E::ProjectToNav(ctx, V(p), ue_wrap::FVector{ext, ext, 400.f}, &q)) return false;
    out = {q.X, q.Y, q.Z};
    return true;
}
int ReadDay(int* hourOut) {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d) || ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) {
        if (hourOut) *hourOut = h;
        return d;
    }
    return -1;
}

// ===================================================================================================================
// ---- this peer's copy of her (both roles) ----
struct San {
    bool cut = false;            // her blackout holds it at 0
    bool attack = false;         // her night-7 attack holds it at 0 (Kam 12-13: lights off, no breakers)
    bool held = false;           // her appearance dropped it
    bool dropped = false;        // this manifestation's drop was given
    float before = -1.f;         // what it was before she touched it
    bool recovering = false;
    float rate = 0.f;            // per second
    int64_t recoverUntil = 0, nextCheck = 0, nextBeat = 0;
    int beats = 0;
};
San g_san;
// VOTVCOOP_LS_TEST's on-screen readout (Kam 12-13): the host's view of her, every peer drawing it.
struct Dbg {
    uint8_t state = 0, night = 0, last = 0;
    uint32_t nextActMs = 0;
    int64_t lastAt = 0, gotAt = 0, sentAt = 0, drawnAt = 0;
};
Dbg g_dbg;
struct Copy {
    bool active = false;
    int64_t startAt = 0;
    void* actor = nullptr;
    int32_t actorIdx = -1;
    void* comp = nullptr;
    void* mids[kCrawlMatSlots] = {};
    bool crawler = false;       // this copy wears SK_LS_Crawl
    uint8_t phase = 0;                // the manifestation kind (kMf*)
    uint8_t clip = kClipIdle, shownClip = 0xFF;
    float opacity = 0.f, shownOpacity = -1.f, wantOpacity = 0.f;
    Pt pos{}, target{};
    float yaw = 0.f, targetYaw = 0.f;
    bool spawnTried = false;
    int64_t nextSpawnAt = 0;
    bool eventSet = false;
    Pt vel{};
    int64_t cueAt = 0;
};
Copy g_c;
ue_wrap::GcPin g_meshPin, g_clipPins[kClipCount];
void* g_clips[kClipCount] = {};
int32_t g_clipIdx[kClipCount] = {-1, -1, -1, -1, -1, -1, -1};
bool g_clipsLoaded = false;
enum Manifest : uint8_t { kMfNone = 0, kMfReveal = 1, kMfApparition = 2, kMfAttack = 3 };

bool ActorLive() { return g_c.actor && R::IsLiveByIndex(g_c.actor, g_c.actorIdx); }
void* SkelComp(void* actor) {
    const int32_t off = actor ? R::FindPropertyOffset(R::ClassOf(actor), L"SkeletalMeshComponent") : -1;
    if (off < 0) return nullptr;
    void* c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(actor) + off);
    return c && R::IsLive(c) ? c : nullptr;
}
void LoadClips() {
    if (g_clipsLoaded) return;
    g_clipsLoaded = true;
    for (int i = 0; i < kClipCount; ++i) {
        void* a = ue_wrap::asset_load::LoadObjectByPath(kClipPaths[i]);
        if (!a || !R::IsLive(a)) {
            if (i >= kClipCrawl) UE_LOGI("ls_entity: no crawler clip %ls in ls.pak -- her day-7 chase runs", kClipPaths[i]);
            else UE_LOGW("ls_entity: her clip %ls did not load", kClipPaths[i]);
            continue;
        }
        g_clipPins[i].Pin(a);
        g_clips[i] = a;
        g_clipIdx[i] = R::InternalIndexOf(a);
    }
}
bool PlayClip(uint8_t clip) {
    if (g_c.crawler) clip = (clip == kClipRun || clip == kClipWalk || clip == kClipCrawl) ? kClipCrawl : kClipCrawlIdle;
    else if (clip == kClipCrawl || clip == kClipCrawlIdle) clip = kClipRun;   // the stand-up copy: she runs
    if (clip >= kClipCount || !g_c.comp || !ActorLive() || !g_clips[clip] || !R::IsLiveByIndex(g_clips[clip], g_clipIdx[clip]))
        return false;
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* cls = R::FindClass(L"SkeletalMeshComponent")) s_fn = R::FindFunction(cls, L"PlayAnimation");
    }
    if (!s_fn) return false;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid() || !f.Set<void*>(L"NewAnimToPlay", g_clips[clip])) return false;
    f.Set<bool>(L"bLooping", true);
    return ue_wrap::Call(g_c.comp, f);
}
void ApplyOpacity(float v) {
    if (!ActorLive()) return;
    for (void* mid : g_c.mids)
        if (mid && R::IsLive(mid)) E::SetScalarParameterValue(mid, L"opacity", v);
    E::SetActorHiddenInGame(g_c.actor, v < 0.03f);
    g_c.shownOpacity = v;
}
void PlaceActor() {
    if (!ActorLive()) return;
    E::SetActorLocation(g_c.actor, V(g_c.pos));
    E::SetActorRotation(g_c.actor, ue_wrap::FRotator{0.f, g_c.yaw + kYawOffset, 0.f});
}
void SpawnCopy() {
    if (ActorLive() || g_c.spawnTried) return;
    const int64_t now = NowMs();
    if (now < g_c.nextSpawnAt) return;
    g_c.nextSpawnAt = now + 2000;
    void* mesh = nullptr;
    g_c.crawler = false;
    LoadClips();
    if (g_c.phase == kMfAttack && g_clips[kClipCrawl] && g_clips[kClipCrawlIdle]) {   // night 7: the crawler
        static ue_wrap::GcPin s_crawlPin;
        mesh = ue_wrap::asset_load::LoadObjectByPath(kCrawlMeshPath);
        if (mesh && R::ClassNameOf(mesh) == L"SkeletalMesh") { s_crawlPin.Pin(mesh); g_c.crawler = true; }
        else mesh = nullptr;
    }
    if (!mesh) mesh = ue_wrap::asset_load::LoadObjectByPath(kMeshPath);
    if (!mesh || R::ClassNameOf(mesh) != L"SkeletalMesh") {
        g_c.spawnTried = true;
        UE_LOGW("ls_entity: her mesh %ls did not load -- ls.pak is missing; she acts unseen", kMeshPath);
        return;
    }
    g_meshPin.Pin(mesh);
    void* cls = R::FindClass(L"SkeletalMeshActor");
    void* actor = cls ? E::SpawnActor(cls, V(g_c.pos)) : nullptr;
    void* comp = actor ? SkelComp(actor) : nullptr;
    if (!actor || !comp || !E::SetSkeletalMesh(comp, mesh)) {
        UE_LOGW("ls_entity: her copy was not made (class %p actor %p component %p)", cls, actor, comp);
        if (actor) E::DestroyActor(actor);
        return;
    }
    g_c.actor = actor;
    g_c.actorIdx = R::InternalIndexOf(actor);
    g_c.comp = comp;
    E::SetActorEnableCollision(actor, false);   // a ghost: nothing bumps her
    for (int i = 0; i < (g_c.crawler ? kCrawlMatSlots : kMatSlots); ++i) {
        g_c.mids[i] = E::CreateDynamicMaterialInstance(comp, i);
        if (g_c.mids[i]) E::SetScalarParameterValue(g_c.mids[i], L"glow", 0.f);   // Kam 12-13: she must NOT glow
    }
    LoadClips();
    g_c.shownClip = 0xFF;
    g_c.shownOpacity = -1.f;
    PlaceActor();
    ApplyOpacity(g_c.opacity);
    // The game's event state while she stands (Kam: "so the stuck-scare recovery is never needed"): her own sounds,
    // so the game's event music stays off (trackOff true).
    g_c.eventSet = ue_wrap::votv_lib::SetEvent(true, true, actor);
    UE_LOGI("ls_entity: her copy stands (%p, %ls, mids %p %p), event state set %d", actor,
            g_c.crawler ? L"the crawler" : L"stand-up", g_c.mids[0], g_c.mids[1], g_c.eventSet ? 1 : 0);
}
void BeginLocal(const Pt& feet, float yaw, uint32_t eventMs, uint8_t phase) {
    if (g_c.active) return;
    g_c = Copy{};
    g_c.active = true;
    g_c.startAt = NowMs() - static_cast<int64_t>(eventMs);
    g_c.pos = g_c.target = feet;
    g_c.yaw = g_c.targetYaw = yaw;
    g_c.phase = phase;
    g_san.dropped = false;
    SpawnCopy();
    HV::WorldWarm(kClipName);
}
// The game's event state she set, ended whatever became of her copy (the Krampus lesson: a sender that died without
// its setEvent(false) left saving and sleep off for good). On her live copy when it stands, else on the gamemode, a
// live context that takes the count down without removing a sender. A world that unloaded took its count with it.
void EndEvent(const char* why) {
    if (!g_c.eventSet) return;
    g_c.eventSet = false;
    if (!ActorLive() && IsHost()) {
        // The host's watch sees her dead copy still counted; scare_fights' stuck step (it takes dead SkeletalMeshActor
        // senders) ends it once -- ending it here as well would take the count down twice.
        UE_LOGI("ls_entity: her copy died with the event on (%s) -- scare_fights' stuck step ends it", why);
        return;
    }
    void* ctx = ActorLive() ? g_c.actor : ue_wrap::world_singleton::Gamemode();
    const bool ok = ctx && ue_wrap::votv_lib::SetEvent(false, true, ctx);
    UE_LOGI("ls_entity: the event state she set is ended (%s) on %s: %d", why, ActorLive() ? "her copy" : "the gamemode",
            ok ? 1 : 0);
}
void LockDoors(bool lock, const char* why);
void EndLocal(const char* why) {
    if (!g_c.active) return;
    HV::WorldStop(kChLoop);
    HV::WorldStop(kChCrawl);
    LockDoors(false, why);   // never left locked past her
    EndEvent(why);
    if (ActorLive()) E::DestroyActor(g_c.actor);
    UE_LOGI("ls_entity: her copy went here (%s)", why);
    g_c = Copy{};
}
void TickCopy(int64_t dtMs, bool host) {
    if (!g_c.active) return;
    if (!ActorLive() && g_c.actor) {
        EndEvent("her copy left the world");
        g_c.actor = nullptr;
        g_c.comp = nullptr;
        g_c.spawnTried = false;
        g_c.nextSpawnAt = 0;
    }
    if (!ActorLive() && !g_c.spawnTried) SpawnCopy();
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
        g_c.opacity += (g_c.wantOpacity - g_c.opacity) * std::min(1.f, static_cast<float>(dtMs) / 150.f);
    }
    PlaceActor();
    if (ActorLive() && g_c.clip != g_c.shownClip && PlayClip(g_c.clip)) g_c.shownClip = g_c.clip;
    if (ActorLive() && std::fabs(g_c.opacity - g_c.shownOpacity) > 0.01f) ApplyOpacity(g_c.opacity);
    if (HV::WorldPlaying(kChLoop)) HV::WorldMove(kChLoop, g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm);
    // Kam 12-13: the crawl sound (ls.crawl1) is a constant bed the whole time she attacks in her crawl form
    if (g_c.active && g_c.crawler && g_c.phase == kMfAttack && g_c.wantOpacity > 0.95f && !HV::WorldPlaying(kChCrawl) &&
        HV::WorldClipCount(kClipName, HV::Event::Crawl) > 0 &&
        HV::WorldPlay(kChCrawl, kClipName, HV::Event::Crawl, 0, false, g_c.pos.x, g_c.pos.y, g_c.pos.z + 30.f, 0.9f, 0) >= 0)
        HV::WorldRange(kChCrawl, kChaseRangeCm);
    if (HV::WorldPlaying(kChCrawl)) HV::WorldMove(kChCrawl, g_c.pos.x, g_c.pos.y, g_c.pos.z + 30.f);
}

// ===================================================================================================================
// ---- the effects every peer plays (the host's own and a client's from the wire) ----
enum Fx : uint8_t {
    kFxLament = 1,      // ls.lament1, base-wide
    kFxLullaby = 2,     // ls.lullaby1, base-wide
    kFxCut = 3,         // a power cut: this player's sanity to 0 and the game's heartbeat
    kFxScream = 4,      // ls.scream<order+1> at x,y,z, gain speaker/100
    kFxPc = 5,          // ls.pc<order+1> at x,y,z
    kFxDay7Start = 6,   // ls.day7_start base-wide
    kFxChase = 7,       // the chase loop's next take (order; speaker 1 = a scream stands in) at her
    kFxChaseStop = 8,
    kFxPassOut = 9,     // the player in slot `speaker` passes out
    kFxWhisper = 10,    // ls.whisper<order+1> at x,y,z, gain speaker/100
    kFxBreath = 11,     // ls.breath<order+1> at x,y,z, gain speaker/100 (a low scream when there is none)
    kFxPhantom = 12,    // a game sound with nothing behind it: kPhantoms[order] at x,y,z, gain speaker/100
    kFxSteps = 13,      // phantom footsteps: `order` steps walking up to x,y,z from the side `speaker` x2 degrees
    kFxSwitch = 14,     // she flipped the light switch at x,y,z: its lights now `order` (1 on, 0 off) on every peer
    kFxDoors = 15,      // her night-7 attack: the base's outside doors locked (`order` 1) or let go (0) on every peer
    kFxFog = 16,        // her night-7 fog level `order` (0 none, 1 rolling in, 2 her attack), resent every 5 s while up
    kFxBoxAt = 17,      // her box stands at x,y,z: every peer pins its own copy (frozen, no physics, no damage, no grab)
};
void PinBoxAt(const Pt& at);
void FogWant(uint8_t level);
void ApplySwitch(const Pt& at, bool on);
void LockDoors(bool lock, const char* why);
// Her phantom sounds (Kam 12-13: "player footstep sounds, door opening sounds, light switch sounds, pretty much anything
// to make the player paranoid"): the game's own assets, played where nothing happens.
constexpr const wchar_t* kPhantoms[] = {
    L"/Game/audio/effects/door0_open.door0_open",           // 0 doors
    L"/Game/audio/effects/door0_closed.door0_closed",
    L"/Game/audio/effects/door1_open.door1_open",
    L"/Game/audio/effects/door1_close.door1_close",
    L"/Game/audio/effects/door1_handle.door1_handle",
    L"/Game/audio/effects/door0_sqeak.door0_sqeak",
    L"/Game/audio/effects/lightswitch.lightswitch",         // 6 a light switch
    L"/Game/audio/effects/metalDoorKnock_Cue.metalDoorKnock_Cue",   // 7 knocks
    L"/Game/audio/effects/fridge_open.fridge_open",         // 8 the fridge
    L"/Game/audio/effects/fridge_close.fridge_close",
    L"/Game/audio/effects/physics/impact/impact_can_Cue.impact_can_Cue",         // 10 something dropped
    L"/Game/audio/effects/physics/impact/impact_bottle_Cue.impact_bottle_Cue",
    L"/Game/audio/effects/physics/impact/impact_cardboard_Cue.impact_cardboard_Cue",
    L"/Game/audio/effects/physics/impact/impact_metal_Cue.impact_metal_Cue",
    L"/Game/audio/effects/physics/impact/impact_cup_Cue.impact_cup_Cue",
    L"/Game/audio/effects/insanityAudioEvents/insanitySfx_snapping_Cue.insanitySfx_snapping_Cue",       // 15 odd noises
    L"/Game/audio/effects/insanityAudioEvents/insanitySfx_metalClings_Cue.insanitySfx_metalClings_Cue",
    L"/Game/audio/effects/insanityAudioEvents/insanityFootstepsSlow_Cue.insanityFootstepsSlow_Cue",     // 17 a walk
    L"/Game/audio/effects/insanityAudioEvents/insanityFootstepsMedium_Cue.insanityFootstepsMedium_Cue",
    L"/Game/audio/effects/physics/footsteps/foot_def_Cue.foot_def_Cue",     // 19 one step (the steps run)
};
constexpr int kPhantomCount = static_cast<int>(sizeof(kPhantoms) / sizeof(kPhantoms[0]));
constexpr int kPhStep = 19;
void* g_phantom[kPhantomCount] = {};
bool g_phantomTried[kPhantomCount] = {};
ue_wrap::GcPin g_phantomPins[kPhantomCount];
void* g_phantomAtt = nullptr;
void* PhantomSound(int i) {
    if (i < 0 || i >= kPhantomCount) return nullptr;
    if (!g_phantomTried[i]) {
        g_phantomTried[i] = true;
        g_phantom[i] = ue_wrap::asset_load::LoadObjectByPath(kPhantoms[i]);
        if (g_phantom[i]) g_phantomPins[i].Pin(g_phantom[i]);
        else UE_LOGW("ls_entity: the game's sound %ls did not load", kPhantoms[i]);
    }
    return g_phantom[i];
}
void PlayPhantom(int i, const Pt& at, float gain) {
    void* snd = PhantomSound(i);
    void* ctx = Ctx();
    if (!snd || !ctx) return;
    if (!g_phantomAtt) {
        E::SoundAttenuationConfig cfg{};
        cfg.extents[0] = 300.f;          // a room's sound: full within 3 m, gone by ~25 m
        cfg.falloffDistance = 2200.f;
        g_phantomAtt = E::SpawnSoundAttenuation(cfg);
    }
    E::PlaySoundAtLocation(ctx, snd, V(at), g_phantomAtt, std::clamp(gain, 0.05f, 2.f), Rand(0.94f, 1.06f));
}
// Phantom footsteps in progress on this peer: one step every stepMs from `from` towards `to`.
struct Steps { int left = 0; Pt from{}, to{}; int total = 0; int64_t nextAt = 0, stepMs = 520; float gain = 1.f; };
Steps g_steps;
void TickSteps(int64_t now) {
    if (g_steps.left <= 0 || now < g_steps.nextAt) return;
    const float t = g_steps.total > 1 ? static_cast<float>(g_steps.total - g_steps.left) / (g_steps.total - 1) : 1.f;
    const Pt p{g_steps.from.x + (g_steps.to.x - g_steps.from.x) * t, g_steps.from.y + (g_steps.to.y - g_steps.from.y) * t,
               g_steps.from.z + (g_steps.to.z - g_steps.from.z) * t};
    PlayPhantom(kPhStep, p, g_steps.gain * (0.6f + 0.4f * t));   // louder as they come closer
    --g_steps.left;
    g_steps.nextAt = now + g_steps.stepMs + static_cast<int64_t>(Rand(-40.f, 40.f));
}
void* g_heartbeat = nullptr;
ue_wrap::GcPin g_heartPin;
void PlayHeartbeat() {
    if (!g_heartbeat) {
        g_heartbeat = ue_wrap::asset_load::LoadObjectByPath(kHeartbeatPath);
        if (g_heartbeat) g_heartPin.Pin(g_heartbeat);
        else UE_LOGW("ls_entity: the game's heartbeat %ls did not load", kHeartbeatPath);
    }
    void* ctx = Ctx();
    if (g_heartbeat && ctx) E::PlaySound2D(ctx, g_heartbeat, 1.f, 1.f, 0.f, false);
}
int WidePlay(HV::Event e, int pick) {
    HV::WorldWarm(kClipName);
    return HV::WorldPlay(kChWide, kClipName, e, pick, true, 0.f, 0.f, 0.f, 1.f, 0);
}
// A held wish for a base-wide clip whose takes were still warming (the lament, the lullaby, the attack's start).
struct WideWish { HV::Event e = HV::Event::Lament; int pick = -1; int64_t until = 0; };
WideWish g_wideWish;
void Wide(HV::Event e, int pick) {
    if (WidePlay(e, pick) >= 0) { g_wideWish.until = 0; return; }
    g_wideWish = {e, pick, NowMs() + 6000};
}
void TickWideWish() {
    if (g_wideWish.until == 0) return;
    if (NowMs() > g_wideWish.until) { g_wideWish.until = 0; return; }
    if (WidePlay(g_wideWish.e, g_wideWish.pick) >= 0) g_wideWish.until = 0;
}
// ---- this player's sanity under her (Kam 12-13): to 0 while the power she cut is off, back when the breakers come
// on; a sharp drop when she appears near or in sight, and a slow return over ~45 s once she leaves. Each peer its own
// player's, the value it had before kept and gone back to: never lowered for good.
void PlayHeartbeat();
bool PowerIsOn() {
    void* panel = PC::EnsureResolved() ? PC::Panel() : nullptr;
    uint8_t mask = 0;
    return panel && PC::ReadPress(panel, mask) && mask != 0;
}
void SanRemember() {
    if (g_san.before >= 0.f) return;   // the first value she found is the one gone back to
    float v = 1.f;
    if (coop::hero_passives::ReadSanity(v)) g_san.before = v;
}
void SanCut() {
    SanRemember();
    g_san.cut = true;
    g_san.recovering = false;
    float v = 0.f;
    if (coop::hero_passives::ReadSanity(v) && v > 0.f) coop::hero_passives::AddSanity(-v);
    PlayHeartbeat();
    g_san.beats = 1;
    g_san.nextBeat = NowMs() + 9000;
    UE_LOGI("ls_entity: the power is cut -- this player's sanity to 0 (was %.2f), back when the breakers come on",
            static_cast<double>(g_san.before));
}
void SanRecover(float seconds, const char* why) {
    float v = 0.f;
    if (g_san.before < 0.f || !coop::hero_passives::ReadSanity(v)) { g_san = San{}; return; }
    g_san.recovering = true;
    g_san.rate = std::max(0.01f, (g_san.before - v) / seconds);
    g_san.recoverUntil = NowMs() + static_cast<int64_t>(seconds * 1000.f) + 15000;
    UE_LOGI("ls_entity: sanity recovers (%s) %.2f -> %.2f over %.0f s", why, static_cast<double>(v),
            static_cast<double>(g_san.before), static_cast<double>(seconds));
}
// Her appearance on this machine: a sharp drop for a player near her or with her in sight.
void SanSeeHer(const Pt& her) {
    if (g_san.dropped) return;
    void* me = Ctx();
    if (!me) return;
    const Pt at = PlaceOf(me);
    const Pt head{at.x, at.y, at.z + 60.f}, chest{her.x, her.y, her.z + kChestCm};
    const float d = Dist3D(head, chest);
    if (!(d < 1500.f || (d < 4000.f && Clear(head, chest)))) return;
    g_san.dropped = true;
    SanRemember();
    g_san.held = true;
    g_san.recovering = false;
    coop::hero_passives::AddSanity(-0.6f);
    UE_LOGI("ls_entity: this player saw her (%.0f cm) -- sanity drops", static_cast<double>(d));
}
void TickSanity(int64_t now, int64_t dtMs) {
    if (g_c.active) SanSeeHer(g_c.pos);
    if (g_c.active && g_c.phase == kMfAttack) {   // the whole attack: sanity 0 and her heartbeat
        if (!g_san.attack) { g_san.attack = true; SanCut(); g_san.cut = false; }
        if (now >= g_san.nextCheck) {
            g_san.nextCheck = now + 1000;
            float v = 0.f;
            if (coop::hero_passives::ReadSanity(v) && v > 0.02f) coop::hero_passives::AddSanity(-v);
            if (now >= g_san.nextBeat) { PlayHeartbeat(); g_san.nextBeat = now + 9000; }
        }
        return;
    }
    if (g_san.attack) {
        g_san.attack = false;
        SanRecover(20.f, "her attack is over");
        return;
    }
    if (g_san.cut) {
        if (now >= g_san.nextCheck) {
            g_san.nextCheck = now + 1000;
            if (PowerIsOn()) {
                g_san.cut = false;
                if (g_c.active) g_san.held = true;   // she still stands: back when she goes
                else SanRecover(15.f, "the breakers are back on");
            } else {
                float v = 0.f;
                if (coop::hero_passives::ReadSanity(v) && v > 0.02f) coop::hero_passives::AddSanity(-v);
                if (g_san.beats < 4 && now >= g_san.nextBeat) { PlayHeartbeat(); ++g_san.beats; g_san.nextBeat = now + 9000; }
            }
        }
        return;
    }
    if (g_san.held && !g_c.active) {
        g_san.held = false;
        SanRecover(45.f, "she left");
    }
    if (!g_san.recovering) return;
    float v = 0.f;
    if (!coop::hero_passives::ReadSanity(v) || now > g_san.recoverUntil || v >= g_san.before - 0.005f) {
        g_san = San{};   // back where it was (or the game's own sanity took over)
        return;
    }
    const float step = std::min(g_san.rate * static_cast<float>(dtMs) / 1000.f, g_san.before - v);
    if (step > 0.f) coop::hero_passives::AddSanity(step);
}

// ---- her face on the computer (Kam 12-13): when she turns the PC off, a player within 4 m of the laptop and facing it
// gets ~0.8 s of her face FULL SCREEN (T_LS_Scare_0..2 from ls.pak: Kam's image, a zoom + shake, a harder zoom with a
// flicker; swap by name). The in-world quad over the screen widget never placed: laptop_C.screen did not resolve as a
// widget, and the game's own boot-off screen drew over it. Each peer its own.
constexpr int kScareFrames = 3;
constexpr int64_t kScareFrameMs = 260;
struct Scare {
    ue_wrap::CachedObjRef root;
    void* img = nullptr;
    void* tex[kScareFrames] = {};
    bool tried = false;
    int64_t startAt = 0;
    int shown = -1;
};
Scare g_scare;
// One-time: what laptop_C.screen really is (Kam's "never resolved" -- for the next look).
void DiagScreen(void* lap) {
    static bool s_said = false;
    if (s_said || !lap) return;
    s_said = true;
    void* cls = R::ClassOf(lap);
    for (const wchar_t* nm : {L"screen", L"screenUI", L"widget", L"boxScreen"}) {
        const int32_t off = cls ? R::FindPropertyOffset(cls, nm) : -1;
        void* o = off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(lap) + off) : nullptr;
        const bool live = o && R::IsLive(o);
        const int32_t ds = live ? R::FindPropertyOffset(R::ClassOf(o), L"DrawSize") : -1;
        UE_LOGI("ls_entity: laptop %ls.%ls: offset %d, object %p (%ls)%s", cls ? R::ClassNameOf(lap).c_str() : L"?", nm, off,
                o, live ? R::ClassNameOf(o).c_str() : L"-", ds >= 0 ? " -- a widget component (DrawSize)" : "");
    }
}
bool ScareReady() {
    if (g_scare.root.Raw() && g_scare.root.Alive() && g_scare.img) {
        // a level load drops a widget's Slate tree while the object lives on: put it back on the viewport each time
        E::RemoveWidgetFromViewport(g_scare.root.Raw());
        E::AddWidgetToViewport(g_scare.root.Raw(), 120);
        return true;
    }
    g_scare.root.Reset();
    g_scare.img = nullptr;
    static ue_wrap::GcPin s_pins[kScareFrames];
    int n = 0;
    for (int i = 0; i < kScareFrames; ++i) {
        if (!g_scare.tex[i]) {
            wchar_t path[96];
            std::swprintf(path, 96, L"/Game/Mods/VOTVCoop/ls/T_LS_Scare_%d.T_LS_Scare_%d", i, i);
            g_scare.tex[i] = ue_wrap::asset_load::LoadObjectByPath(path);
            if (g_scare.tex[i]) s_pins[i].Pin(g_scare.tex[i]);
        }
        if (g_scare.tex[i]) ++n;
    }
    void* gi = R::FindObjectByClass(ue_wrap::profile::name::GameInstanceClass);
    void* root = nullptr;
    if (n == 0 || !gi || !E::SpawnScreenImageWidget(gi, 120, &root, &g_scare.img) || !root || !g_scare.img) {
        if (!g_scare.tried) UE_LOGW("ls_entity: her scare frames (%d) or the screen picture did not load -- no PC jumpscare", n);
        g_scare.tried = true;
        g_scare.img = nullptr;
        return false;
    }
    g_scare.root.Set(root);
    E::SetWidgetVisibility(root, 1);   // collapsed until she strikes
    return true;
}
void ScareHide() {
    if (g_scare.root.Raw() && g_scare.root.Alive()) E::SetWidgetVisibility(g_scare.root.Raw(), 1);
    g_scare.startAt = 0;
    g_scare.shown = -1;
}
// kFxPc on this machine: the scare for a player within 4 m of the laptop and facing it.
void PcScareStart() {
    if (!coop::players::Registry::Get().Local()) return;
    void* lap = ue_wrap::laptop::Instance();
    if (!lap || !R::IsLive(lap)) { UE_LOGI("ls_entity: the PC went off -- no laptop here, no jumpscare"); return; }
    DiagScreen(lap);
    const Pt l = PlaceOf(lap);
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const ue_wrap::FRotator cr = E::GetCameraRotation();
    const float dx = l.x - cam.X, dy = l.y - cam.Y, dz = l.z + 20.f - cam.Z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float p = cr.Pitch * 3.14159265f / 180.f, y = cr.Yaw * 3.14159265f / 180.f;
    const float look = d > 1.f ? (std::cos(p) * std::cos(y) * dx + std::cos(p) * std::sin(y) * dy + std::sin(p) * dz) / d : 1.f;
    if (d > 400.f || look < 0.6f) {
        UE_LOGI("ls_entity: the PC went off -- no jumpscare here (%.0f cm, look %.2f)", static_cast<double>(d),
                static_cast<double>(look));
        return;
    }
    if (!ScareReady()) return;
    g_scare.startAt = NowMs();
    g_scare.shown = -1;
    UE_LOGI("ls_entity: her face FULL SCREEN (%.0f cm from the laptop, look %.2f)", static_cast<double>(d),
            static_cast<double>(look));
}
void TickPcScare(int64_t now) {
    if (g_scare.startAt == 0) return;
    if (!g_scare.root.Raw() || !g_scare.root.Alive() || !g_scare.img) { ScareHide(); return; }
    const int64_t t = now - g_scare.startAt;
    const int frame = static_cast<int>(t / kScareFrameMs);
    if (frame >= kScareFrames) { ScareHide(); return; }
    // a flicker within each frame: dips of opacity
    E::SetWidgetRenderOpacity(g_scare.root.Raw(), (t / 60) % 4 == 3 ? 0.55f : 1.f);
    if (frame == g_scare.shown) return;
    g_scare.shown = frame;
    int k2 = frame;
    while (k2 > 0 && !g_scare.tex[k2]) --k2;
    if (g_scare.tex[k2]) E::SetImageTexture(g_scare.img, g_scare.tex[k2]);
    E::SetWidgetVisibility(g_scare.root.Raw(), 3);   // shown, input passes through
}

// ---- every peer, during her night-7 attack (Kam 12-13): "every 5-10 secs that computer jumpscare pic will appear
// lightly on your screen" (T_LS_Scare_0 at 10-30%, 0.3-0.6 s, flickering) "and the base lights will randomly
// flicker (even with power off)" -- a lamp's own light component near this player flashed on in 1-3 short bursts,
// never its switch or breaker, its exact visibility and intensity put back after each burst and when she goes.
bool AttackUp() { return g_c.active && g_c.phase == kMfAttack; }
struct Ghost { int64_t nextAt = 0, startAt = 0, len = 0; float alpha = 0.f; };
Ghost g_ghost;
void GhostHide() {
    if (g_ghost.startAt != 0 && g_scare.startAt == 0) ScareHide();
    g_ghost.startAt = 0;
}
void TickGhost(int64_t now) {
    if (!AttackUp()) { GhostHide(); g_ghost.nextAt = 0; return; }
    if (g_ghost.nextAt == 0) g_ghost.nextAt = now + static_cast<int64_t>(Rand(3000.f, 7000.f));
    if (g_ghost.startAt != 0) {
        const int64_t t = now - g_ghost.startAt;
        if (t >= g_ghost.len || !g_scare.root.Raw() || !g_scare.root.Alive()) { GhostHide(); return; }
        const float in = std::min(1.f, static_cast<float>(t) / 80.f), out = std::min(1.f, static_cast<float>(g_ghost.len - t) / 120.f);
        const float flick = (t / 45) % 5 == 3 ? 0.3f : 1.f;
        E::SetWidgetRenderOpacity(g_scare.root.Raw(), g_ghost.alpha * std::min(in, out) * flick);
        return;
    }
    if (now < g_ghost.nextAt || g_scare.startAt != 0 || !ScareReady() || !g_scare.tex[0]) return;
    g_ghost.nextAt = now + static_cast<int64_t>(Rand(5000.f, 10000.f));
    g_ghost.startAt = now;
    g_ghost.len = static_cast<int64_t>(Rand(300.f, 600.f));
    g_ghost.alpha = Rand(0.1f, 0.3f);
    E::SetImageTexture(g_scare.img, g_scare.tex[0]);
    E::SetWidgetRenderOpacity(g_scare.root.Raw(), 0.f);
    E::SetWidgetVisibility(g_scare.root.Raw(), 3);
}
struct Flicker {
    void* light = nullptr;
    int32_t idx = -1;
    bool wasVis = false, wasHidden = false;
    float wasInt = 0.f;
    int left = 0;
    bool on = false;
    int64_t nextAt = 0;
};
Flicker g_flick;
int64_t g_flickNext = 0, g_lampsAt = 0;
std::vector<std::pair<void*, int32_t>> g_lamps;
bool LightVisible(void* l, bool& vis) {
    static void* s_cls = nullptr;
    static int32_t s_off = -1;
    static uint8_t s_mask = 0;
    if (!s_cls) {
        s_cls = R::FindClass(L"SceneComponent");
        if (s_cls) R::FindBoolProperty(s_cls, L"bVisible", s_off, s_mask);
    }
    if (s_off < 0 || !s_mask) return false;
    vis = (*(static_cast<uint8_t*>(l) + s_off) & s_mask) != 0;
    return true;
}
bool LightHidden(void* l, bool& hid) {
    static void* s_cls = nullptr;
    static int32_t s_off = -1;
    static uint8_t s_mask = 0;
    if (!s_cls) {
        s_cls = R::FindClass(L"SceneComponent");
        if (s_cls) R::FindBoolProperty(s_cls, L"bHiddenInGame", s_off, s_mask);
    }
    if (s_off < 0 || !s_mask) return false;
    hid = (*(static_cast<uint8_t*>(l) + s_off) & s_mask) != 0;
    return true;
}
void SetLightHidden(void* l, bool hid) {   // USceneComponent::SetHiddenInGame(hid, false)
    static void* s_fn = nullptr;
    if (!s_fn) {
        if (void* c = R::FindClass(L"SceneComponent")) s_fn = R::FindFunction(c, L"SetHiddenInGame");
    }
    if (!s_fn) return;
    ue_wrap::ParamFrame f(s_fn);
    if (!f.valid()) return;
    f.Set<bool>(L"NewHidden", hid);
    f.Set<bool>(L"bPropagateToChildren", false);
    ue_wrap::Call(l, f);
}
void LampShow(const Flicker& f, bool on) {
    if (on) {
        SetLightHidden(f.light, false);
        E::SetSceneComponentVisibility(f.light, true, false);
        E::SetLightIntensity(f.light, f.wasInt > 1.f ? std::min(f.wasInt, 1500.f) : 600.f);   // Kam 12-13 "flashbangs": no blowout
    } else {   // exactly as it was
        E::SetLightIntensity(f.light, f.wasInt);
        E::SetSceneComponentVisibility(f.light, f.wasVis, false);
        SetLightHidden(f.light, f.wasHidden);
    }
}
float& LightIntensity(void* l) { return *reinterpret_cast<float*>(static_cast<uint8_t*>(l) + ue_wrap::profile::off::ULightComponentBase_Intensity); }
void FlickerRestore() {
    if (g_flick.light && R::IsLiveByIndex(g_flick.light, g_flick.idx) && g_flick.on) LampShow(g_flick, false);
    g_flick = Flicker{};
}
// ---- her night-7 fog (Kam 12-13 "add a fog as soon as she attacks, or day 7 foreshadowing the attack") ----
// The game's own height fog: the day-night cycle's finalFogDensity, pushed by its own SetFogDensity, the same pair the
// weather lane snaps a joiner with. Ours is a floor over the game's value (never lowers its fog); the cycle eases back
// from wherever we leave it, and the cycle's fog is not in the save. Clear sky reads about 0.06, a rolling fog about 0.4.
constexpr float kFogRolling = 0.30f, kFogAttack = 0.90f;
struct Fog { uint8_t want = 0; int64_t heardAt = 0; float cur = 0.f; bool said = false; };
Fog g_fog;
void FogWant(uint8_t level) {
    if (level != g_fog.want) UE_LOGI("ls_entity: her fog -> %s", level == 2 ? "her attack (thick)" : level == 1 ? "rolling in" : "easing out");
    g_fog.want = level;
    g_fog.heardAt = NowMs();
}
void TickFog(int64_t dt) {
    if (g_fog.want && !IsHost() && NowMs() - g_fog.heardAt > 15000) FogWant(0);   // the host went quiet
    const float target = g_fog.want == 2 ? kFogAttack : g_fog.want == 1 ? kFogRolling : 0.f;
    const float s = static_cast<float>(dt) / 1000.f;
    const float rate = target > g_fog.cur ? (g_fog.want == 2 ? kFogAttack / 8.f : kFogRolling / 180.f)   // up: 8 s / 3 min
                                          : kFogAttack / 60.f;                                            // down: ~1 min
    g_fog.cur = target > g_fog.cur ? std::min(target, g_fog.cur + rate * s) : std::max(target, g_fog.cur - rate * s);
    if (g_fog.cur <= 0.f) return;
    namespace DN = ue_wrap::daynightcycle;
    namespace P = ue_wrap::profile;
    void* cycle = DN::Cycle();
    if (!cycle || !R::IsLive(cycle) || DN::IsMenuCycle(cycle)) return;
    static void* s_fn = nullptr;
    if (!s_fn) s_fn = R::FindFunction(R::ClassOf(cycle), L"SetFogDensity");
    float& dens = *reinterpret_cast<float*>(static_cast<char*>(cycle) + P::off::AdaynightCycle_finalFogDensity);
    if (!std::isfinite(dens) || dens >= g_fog.cur) return;   // the game's own fog is thicker already
    if (!g_fog.said) {
        g_fog.said = true;
        UE_LOGI("ls_entity: fog driven through the cycle (game's %.3f, ours %.3f, SetFogDensity %s)", static_cast<double>(dens),
                static_cast<double>(g_fog.cur), s_fn ? "found" : "MISSING");
    }
    dens = g_fog.cur;
    if (s_fn) {
        ue_wrap::ParamFrame f(s_fn);
        ue_wrap::Call(cycle, f);
    }
}
void ListLamps(int64_t now) {
    if (now - g_lampsAt < 10000 && !g_lamps.empty()) return;
    g_lampsAt = now;
    g_lamps.clear();
    for (const wchar_t* cls : {L"PointLightComponent", L"SpotLightComponent", L"RectLightComponent"})
        for (void* l : R::FindObjectsByClass(cls)) {
            if (!l || !R::IsLive(l)) continue;
            void* owner = R::OuterOf(l);
            if (!owner || !R::IsLive(owner)) continue;
            const std::wstring on = Lower(R::ClassNameOf(owner));
            const bool lamp = on.find(L"lamp") != std::wstring::npos || on.find(L"light") != std::wstring::npos ||
                              on.find(L"bulb") != std::wstring::npos;
            const bool not_ = on.find(L"flashlight") != std::wstring::npos || on.find(L"mainplayer") != std::wstring::npos ||
                              on.find(L"sky") != std::wstring::npos || on.find(L"sun") != std::wstring::npos ||
                              on.find(L"moon") != std::wstring::npos || on.find(L"equipment") != std::wstring::npos;
            if (!lamp || not_) continue;   // the base's lamps only
            g_lamps.push_back({l, R::InternalIndexOf(l)});
        }
    static bool s_said = false;
    if (!s_said) {   // once: which owners were taken (Kam 12-13 "the lights in the rooms she was in didn't flicker")
        s_said = true;
        std::map<std::wstring, int> by;
        for (auto& l : g_lamps) ++by[R::ClassNameOf(R::OuterOf(l.first))];
        for (auto& [k, n] : by) UE_LOGI("ls_entity: lamp lights: %d on %ls", n, k.c_str());
        if (by.empty()) UE_LOGW("ls_entity: no lamp light components found -- nothing to flicker");
    }
}
void TickFlicker(int64_t now) {
    if (!AttackUp()) { FlickerRestore(); g_flickNext = 0; return; }
    if (g_flick.light) {
        if (!R::IsLiveByIndex(g_flick.light, g_flick.idx)) { g_flick = Flicker{}; return; }
        if (now < g_flick.nextAt) return;
        if (g_flick.on) {   // off again: exactly as it was
            LampShow(g_flick, false);
            g_flick.on = false;
            if (--g_flick.left <= 0) { g_flick = Flicker{}; return; }
            g_flick.nextAt = now + static_cast<int64_t>(Rand(60.f, 220.f));
        } else {
            LampShow(g_flick, true);
            g_flick.on = true;
            g_flick.nextAt = now + static_cast<int64_t>(Rand(50.f, 250.f));
        }
        return;
    }
    if (g_flickNext == 0) g_flickNext = now + static_cast<int64_t>(Rand(500.f, 1500.f));
    if (now < g_flickNext) return;
    g_flickNext = now + static_cast<int64_t>(Rand(1000.f, 3000.f));
    void* me = Ctx();
    if (!me) return;
    ListLamps(now);
    // Kam 12-13: "whatever room she is in flickers randomly" -- the lamps around HER, not the player
    const Pt at = g_c.active ? g_c.pos : PlaceOf(me);
    std::vector<std::pair<void*, int32_t>> near;
    for (auto& l : g_lamps) {
        if (!R::IsLiveByIndex(l.first, l.second)) continue;
        ue_wrap::FVector p{};
        if (E::TryGetComponentLocation(l.first, p) && Dist3D({p.X, p.Y, p.Z}, at) < 1400.f) near.push_back(l);
    }
    if (near.empty()) {
        static int64_t s_saidAt = 0;
        if (now - s_saidAt > 20000) { s_saidAt = now; UE_LOGI("ls_entity: no lamp within 14 m of her to flicker (%zu lamps)", g_lamps.size()); }
        return;
    }
    const auto& pick = near[RandInt(static_cast<int>(near.size()))];
    Flicker f{};
    f.light = pick.first;
    f.idx = pick.second;
    if (!LightVisible(f.light, f.wasVis)) return;
    LightHidden(f.light, f.wasHidden);
    f.wasInt = LightIntensity(f.light);
    if (!std::isfinite(f.wasInt)) return;
    f.left = 1 + RandInt(3);
    UE_LOGI("ls_entity: a lamp flickers (%ls, %zu near her; was visible %d hidden %d intensity %.0f)",
            R::ClassNameOf(R::OuterOf(f.light)).c_str(), near.size(), f.wasVis ? 1 : 0, f.wasHidden ? 1 : 0,
            static_cast<double>(f.wasInt));
    f.nextAt = now;
    g_flick = f;
}

// A one-shot whose clips were not warm yet is tried again for a few seconds (the Roach's first sound was lost so).
struct ShotWish { uint8_t fx = 0, order = 0, speaker = 0; Pt at{}; int64_t until = 0, nextAt = 0; };
ShotWish g_shotWish;
bool PlayFxOnce(uint8_t fx, uint8_t order, uint8_t speaker, const Pt& at);
void PlayFx(uint8_t fx, uint8_t order, uint8_t speaker, const Pt& at) {
    if (PlayFxOnce(fx, order, speaker, at)) return;
    g_shotWish = {fx, order, speaker, at, NowMs() + 4000, NowMs() + 250};
}
void TickShotWish(int64_t now) {
    if (g_shotWish.until == 0 || now < g_shotWish.nextAt) return;
    if (now > g_shotWish.until) { g_shotWish.until = 0; return; }
    g_shotWish.nextAt = now + 250;
    if (PlayFxOnce(g_shotWish.fx, g_shotWish.order, g_shotWish.speaker, g_shotWish.at)) g_shotWish.until = 0;
}
// True when it is done (or has its own retry); false when a clip of hers was not warm yet.
bool PlayFxOnce(uint8_t fx, uint8_t order, uint8_t speaker, const Pt& at) {
    HV::WorldWarm(kClipName);
    switch (fx) {
    case kFxLament: Wide(HV::Event::Lament, -1); break;
    case kFxLullaby: Wide(HV::Event::Lullaby, -1); break;
    case kFxDay7Start:
        if (HV::WorldClipCount(kClipName, HV::Event::Day7Start) > 0 || HV::WorldClipCount(kClipName, HV::Event::Scream) == 0)
            Wide(HV::Event::Day7Start, -1);
        else
            Wide(HV::Event::Scream, -1);   // no ls.day7_start.wav: a scream stands in
        break;
    case kFxCut: SanCut(); break;
    case kFxScream: {
        const int n = HV::WorldClipCount(kClipName, HV::Event::Scream);
        const int pick = n > 0 ? order % n : -1;
        if (HV::WorldPlay(kChShot, kClipName, HV::Event::Scream, pick, false, at.x, at.y, at.z,
                          std::clamp(speaker / 100.f, 0.05f, 1.5f), 0) < 0)
            return false;
        HV::WorldRange(kChShot, kShotRangeCm);
        break;
    }
    case kFxWhisper:
    case kFxBreath: {
        HV::Event e = fx == kFxWhisper ? HV::Event::Whisper : HV::Event::Breath;
        float gain = std::clamp(speaker / 100.f, 0.05f, 1.5f);
        int n = HV::WorldClipCount(kClipName, e);
        if (n <= 0 && fx == kFxBreath) {   // no ls.breath*.wav: a scream, very low
            e = HV::Event::Scream;
            n = HV::WorldClipCount(kClipName, e);
            gain *= 0.25f;
        }
        if (n <= 0 || HV::WorldPlay(kChShot, kClipName, e, order % n, false, at.x, at.y, at.z, gain, 0) < 0)
            return false;
        HV::WorldRange(kChShot, 1800.f);   // close by: only the one she haunts hears it well
        break;
    }
    case kFxPhantom: PlayPhantom(order, at, speaker / 100.f); break;
    case kFxSwitch:
        if (!IsHost()) ApplySwitch(at, order != 0);
        break;
    case kFxDoors: LockDoors(order != 0, order != 0 ? "her attack" : "the host let them go"); break;
    case kFxFog: FogWant(order); break;
    case kFxBoxAt: PinBoxAt(at); break;
    case kFxSteps: {
        const float a = static_cast<float>(speaker) * 2.f * 3.14159265f / 180.f;
        g_steps.total = g_steps.left = std::clamp<int>(order, 2, 14);
        g_steps.to = {at.x, at.y, at.z - 80.f};   // feet: `at` is head height
        const float len = 90.f * static_cast<float>(g_steps.total);
        g_steps.from = {g_steps.to.x + len * std::cos(a), g_steps.to.y + len * std::sin(a), g_steps.to.z};
        g_steps.nextAt = NowMs();
        g_steps.gain = 1.f;
        break;
    }
    case kFxPc: {
        PcScareStart();   // the picture does not wait on the sound
        const int n = HV::WorldClipCount(kClipName, HV::Event::Pc);
        if (HV::WorldPlay(kChShot, kClipName, HV::Event::Pc, n > 0 ? order % n : -1, false, at.x, at.y, at.z, 1.f, 0) < 0)
            return false;
        HV::WorldRange(kChShot, kShotRangeCm);
        break;
    }
    case kFxChase: {
        const HV::Event e = speaker == 1 ? HV::Event::Scream : HV::Event::Day7;
        if (HV::WorldPlay(kChLoop, kClipName, e, order, false, at.x, at.y, at.z, 1.2f, 0) < 0) return false;
        HV::WorldRange(kChLoop, kChaseRangeCm);
        // Kam's bone-snapping crawl (ls.crawl1..N.wav, optional): under the screams, a new take whenever one ends
        if (!HV::WorldPlaying(kChCrawl) && HV::WorldClipCount(kClipName, HV::Event::Crawl) > 0 &&
            HV::WorldPlay(kChCrawl, kClipName, HV::Event::Crawl, -1, false, at.x, at.y, at.z, 0.8f, 0) >= 0)
            HV::WorldRange(kChCrawl, kChaseRangeCm);
        break;
    }
    case kFxChaseStop:
        HV::WorldStop(kChLoop);
        HV::WorldStop(kChCrawl);
        if (g_shotWish.fx == kFxChase) g_shotWish.until = 0;
        break;
    case kFxPassOut: {
        auto& reg = coop::players::Registry::Get();
        if (speaker != reg.LocalPeerId()) break;
        void* me = reg.Local();
        bool ragdoll = false, dead = false;
        if (!me || !R::IsLive(me)) break;
        if (E::ReadMainPlayerRagdollState(me, ragdoll, dead) && (ragdoll || dead)) {
            UE_LOGI("ls_entity: she caught this player, already down (ragdoll %d dead %d) -- no pass-out on top",
                    ragdoll ? 1 : 0, dead ? 1 : 0);
            break;
        }
        if (order == 1) {   // Kam 12-13: on her late nights she shoves you down and vanishes (no faint, no sleep)
            const bool down = E::SetMainPlayerRagdollMode(me, true, false, false);
            g_getUpAt = down ? NowMs() + 2500 : 0;
            UE_LOGI("ls_entity: she shoved this player down %d", down ? 1 : 0);
            break;
        }
        // The game's faint (ragdollMode(true, passOut, false)): not a death, so no death/revive path runs.
        const bool ok = E::SetMainPlayerRagdollMode(me, true, true, false);
        // Kam 12-13 "her attack didn't make me sleep": she drains their sleep to nothing too, so the game's own
        // exhaustion puts them to sleep where they lie.
        const bool slept = ue_wrap::vitals::Write(ue_wrap::vitals::Field::Sleep, 0.f);
        UE_LOGI("ls_entity: she caught this player -- passed out (the game's own pass-out) %d, sleep to 0 %d", ok ? 1 : 0,
                slept ? 1 : 0);
        break;
    }
    default: break;
    }
    return true;
}

// ===================================================================================================================
// ---- the wire ----
N::StoryEventPayload PoseNow(uint8_t op) {
    N::StoryEventPayload p{};
    p.event = N::kStoryEventLs;
    p.op = op;
    p.phase = g_c.phase;
    p.clip = g_c.clip;
    p.speaker = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(g_c.wantOpacity * 255.f)), 0, 255));
    p.eventMs = static_cast<uint32_t>(std::max<int64_t>(0, g_c.active ? NowMs() - g_c.startAt : 0));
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
// HOST: an effect here and on every client.
// ---- HOST: never two of her sounds at once (Kam 12-13) -- every audible thing she does holds this until it ends ----
int64_t g_busyUntil = 0;
bool g_actDid = false;   // the act under way did something
void HoldSound(int ms) {
    g_actDid = true;
    if (ms > 0) g_busyUntil = std::max(g_busyUntil, NowMs() + ms);
}
int ClipMs(HV::Event e, uint8_t order, int fallback) {
    const int n = HV::WorldClipCount(kClipName, e);
    const int ms = n > 0 ? HV::WorldClipMs(kClipName, e, order % n) : -1;
    return ms > 0 ? ms : fallback;
}
int PhantomMs(int i) {   // the game sound's own SoundBase.Duration (a looping one counts 8 s)
    void* snd = PhantomSound(i);
    if (!snd) return 2500;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(snd), L"Duration");
    if (off < 0) return 2500;
    const float s = *reinterpret_cast<const float*>(static_cast<uint8_t*>(snd) + off);
    return std::isfinite(s) && s > 0.f ? static_cast<int>(std::min(s, 8.f) * 1000.f) : 2500;
}
int FxSoundMs(uint8_t fx, uint8_t order) {
    switch (fx) {
    case kFxLament: return ClipMs(HV::Event::Lament, 0, 17300);
    case kFxLullaby: return ClipMs(HV::Event::Lullaby, 0, 30000);
    case kFxDay7Start: return ClipMs(HV::Event::Day7Start, 0, 6000);
    case kFxScream: return ClipMs(HV::Event::Scream, order, 3000);
    case kFxPc: return ClipMs(HV::Event::Pc, order, 2000);
    case kFxWhisper: return ClipMs(HV::Event::Whisper, order, 3000);
    case kFxBreath: return ClipMs(HV::Event::Breath, order, 3000);
    case kFxPhantom: return PhantomMs(order);
    case kFxSteps: return 520 * std::clamp<int>(order, 2, 14) + 300;
    case kFxCut: return 2000;
    default: return 0;
    }
}
void HostFx(uint8_t fx, const Pt& at, uint8_t order = 0, uint8_t speaker = 0) {
    PlayFx(fx, order, speaker, at);
    HoldSound(FxSoundMs(fx, order));
    if (!IsHost()) return;
    N::StoryEventPayload p{};
    p.event = N::kStoryEventLs;
    p.op = N::kLsOpFx;
    p.scene = fx;
    p.order = order;
    p.speaker = speaker;
    p.x = at.x;
    p.y = at.y;
    p.z = at.z;
    Send(p);
}

// ===================================================================================================================
// ---- the per-save state (HOST): <mod data dir>\ls_state.txt, one line a save ----
// "<slot>\tbox\tx\ty\tz\tarmed\tcycleStart\tlastAttackNight\tcured\trevealed\trelic,relic,..."
struct Save {
    bool box = false;
    Pt boxAt{};
    Pt boxAt0{};                // where she first put it
    bool armed = false;
    int cycleStart = -1000;     // the night index of her night 1; -1000 = not woken
    int lastAttack = -1000;
    bool cured = false;
    bool revealed = false;
    std::vector<std::wstring> relics;
    std::string lockedDoors;    // her night-7 lock: "key:wasActive|..." while it holds (a save made then keeps it)
    // Kam 12-13 battery rule: `cured` is "fed": a charged battery in her box puts her to sleep, its charge drains 5 a
    // day (an hour under the test) and at 0, or with it taken out, she wakes at the night she was on.
    int sleptFrom = -1000;      // the night index she fell asleep at (her cycle moves on by the nights slept)
    int drainedAt = -1000;      // the last day (test: hour) the battery was drained for
};
Save g_s;
bool g_saveRead = false;
std::wstring StateFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\ls_state.txt";
}
std::vector<std::string> ReadLines() {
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
std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(sep, a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}
constexpr const wchar_t* kRelicRows[] = {L"goldingot", L"goldingot", L"goldingot", L"truffle_B_L", L"truffle_B_L"};
bool BadRelic(const std::wstring& row) {
    const std::wstring l = Lower(row);
    return l.rfind(L"rad", 0) == 0 || l.find(L"uran") != std::wstring::npos || l.find(L"radcrystal") != std::wstring::npos ||
           l.find(L"floortv") != std::wstring::npos || l.find(L"argem") != std::wstring::npos || l == L"core" ||
           l == L"gravgun";   // Kam 12-13: "Take out the Grav gun"
}
void LoadState() {
    g_saveRead = true;
    g_s = Save{};
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (slot.empty()) return;
    const std::string key = coop::text::ToUtf8(slot);
    for (const std::string& l : ReadLines()) {
        const auto f = Split(l, '\t');
        if (f.size() < 11 || f[0] != key) continue;
        g_s.box = f[1] == "1";
        g_s.boxAt = {std::strtof(f[2].c_str(), nullptr), std::strtof(f[3].c_str(), nullptr), std::strtof(f[4].c_str(), nullptr)};
        g_s.armed = f[5] == "1";
        g_s.cycleStart = std::atoi(f[6].c_str());
        g_s.lastAttack = std::atoi(f[7].c_str());
        g_s.cured = f[8] == "1";
        g_s.revealed = f[9] == "1";
        g_s.relics.clear();
        for (const std::string& r : Split(f[10], ','))
            if (!r.empty()) g_s.relics.push_back(coop::text::FromUtf8Lossy(r.c_str()));
        bool bad = false;
        for (const std::wstring& r : g_s.relics) bad = bad || BadRelic(r);
        if (bad) {
            UE_LOGW("ls_entity: this save's valuables list holds a radioactive or oversized row -- replaced");
            g_s.relics = std::vector<std::wstring>(std::begin(kRelicRows), std::end(kRelicRows));
        }
        g_s.boxAt0 = g_s.boxAt;
        if (f.size() >= 14)
            g_s.boxAt0 = {std::strtof(f[11].c_str(), nullptr), std::strtof(f[12].c_str(), nullptr),
                          std::strtof(f[13].c_str(), nullptr)};
        if (f.size() >= 15) g_s.lockedDoors = f[14];
        if (f.size() >= 17) {
            g_s.sleptFrom = std::atoi(f[15].c_str());
            g_s.drainedAt = std::atoi(f[16].c_str());
        }
    }
    UE_LOGI("ls_entity: this save's record -- crate %d at (%.0f, %.0f, %.0f), %zu valuables, armed %d, night 1 = %d, "
            "last attack %d, cured %d", g_s.box ? 1 : 0, g_s.boxAt.x, g_s.boxAt.y, g_s.boxAt.z, g_s.relics.size(),
            g_s.armed ? 1 : 0, g_s.cycleStart, g_s.lastAttack, g_s.cured ? 1 : 0);
}
void StoreState() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    const std::wstring path = StateFile();
    if (slot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(slot);
    std::string bytes;
    for (const std::string& l : ReadLines())
        if (Split(l, '\t')[0] != key) bytes += l + "\n";
    char head[256];
    std::snprintf(head, sizeof(head), "\t%d\t%.0f\t%.0f\t%.0f\t%d\t%d\t%d\t%d\t%d\t", g_s.box ? 1 : 0, g_s.boxAt.x,
                  g_s.boxAt.y, g_s.boxAt.z, g_s.armed ? 1 : 0, g_s.cycleStart, g_s.lastAttack, g_s.cured ? 1 : 0,
                  g_s.revealed ? 1 : 0);
    std::string relics;
    for (const std::wstring& r : g_s.relics) relics += (relics.empty() ? "" : ",") + coop::text::ToUtf8(r);
    char tail[96];
    std::snprintf(tail, sizeof(tail), "\t%.0f\t%.0f\t%.0f", g_s.boxAt0.x, g_s.boxAt0.y, g_s.boxAt0.z);
    bytes += key + head + relics + tail + "\t" + g_s.lockedDoors + "\t" + std::to_string(g_s.sleptFrom) + "\t" +
             std::to_string(g_s.drainedAt) + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(std::filesystem::path(path), bytes,
                                                                 coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok()) UE_LOGW("ls_entity: her record was not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

// ===================================================================================================================
// ---- HOST: the world, the tests, the clock ----
void* g_box = nullptr;
int32_t g_boxIdx = -1;
int64_t g_nextBoxPoll = 0, g_nextBoxFind = 0;
int g_relicsSeen = -1;
int g_actNight = -1000;
int g_boxMisses = 0;
bool g_boxSeenLive = false, g_boxGoneLogged = false;   // her box stood in this world / its loss was reported
uint8_t g_seq = 0;            // Seq: her waking's lament, then the cut
int64_t g_seqAt = 0;
int64_t g_worldInAt = 0;
extern bool g_allOnDone;
bool g_worldIn = false;
int64_t g_noLocalSince = 0;
uint32_t g_worldSerial = 0;
int g_testEnv = -1, g_nightEnv = -1;
bool g_nightEnvApplied = true;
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
    g_saveRead = false;
    g_nightEnvApplied = false;
    g_allOnDone = false;
    g_box = nullptr;          // the last world's crate is gone with it
    g_boxIdx = -1;
    g_relicsSeen = -1;
    g_nextBoxFind = 0;
    g_boxMisses = 0;
    g_boxSeenLive = false;
    g_boxGoneLogged = false;
    g_actNight = -1000;
    g_seq = 0;                // her waking's power cut belonged to the old world; her cycle is already kept
}
void ReadEnv() {
    if (g_testEnv >= 0) return;
    char* v = nullptr;
    size_t n = 0;
    g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_LS_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
    std::free(v);
    v = nullptr;
    g_nightEnv = 0;
    if (_dupenv_s(&v, &n, "VOTVCOOP_LS_NIGHT") == 0 && v) g_nightEnv = std::clamp(std::atoi(v), 0, kNights);
    std::free(v);
#if !VOTVCOOP_DEV_SSJ_BUTTON
    g_testEnv = 0;   // release builds (Update 7.5): no test aids, no debug readout
    g_nightEnv = 0;
#endif
    if (g_testEnv) UE_LOGI("ls_entity: VOTVCOOP_LS_TEST=1 -- her box comes %lld s after a world loads, selling one of "
                           "its valuables wakes her even unrobbed", static_cast<long long>(kTestAfterMs / 1000));
    if (g_nightEnv) UE_LOGI("ls_entity: VOTVCOOP_LS_NIGHT=%d -- her cycle starts at night %d, any hour", g_nightEnv, g_nightEnv);
}
// The night index of a time (the night of day d runs 20:00 d .. 06:00 d+1), or -1000 in the daytime. With
// VOTVCOOP_LS_NIGHT any hour counts as that day's night.
int NightIndex(int day, int hour) {
    if (day < 0 || hour < 0) return -1000;
    if (g_testEnv == 1) return day * 24 + hour;   // VOTVCOOP_LS_TEST (Kam 12-13): each in-game hour is her next night
    if (hour >= kNightFrom) return day;
    if (hour < kNightTo) return day - 1;
    return g_nightEnv > 0 ? day : -1000;
}
int NightNumber(int nightIdx) {   // 1..7, or 0 when she is not awake tonight
    if (g_s.cured || g_s.cycleStart <= -1000 || nightIdx <= -1000) return 0;
    const int n = nightIdx - g_s.cycleStart + 1;
    return n < 1 ? 0 : std::min(n, kNights);
}
float OpacityFor(int night) { return std::clamp(0.2f + 0.8f * static_cast<float>(night - 1) / (kNights - 1), 0.2f, 1.f); }
bool OtherStoryOn() {
    return coop::perfect_cell::Active() || coop::vegeta_drop::Active() || coop::majin_buu::Active() ||
           coop::teto_visit::Active() || coop::yamcha_visit::Active() || coop::flight23_entity::Active() ||
           coop::roach_entity::Active() || coop::jack_calls::HostCallBusy() ||
           (HV::StoryActive() && !g_c.active && g_seq == 0 && g_testEnv != 1);   // under the test her own hold is up   // another's story flag (hers is down while she is idle)
}

// ---- HOST: her grudges (Kam 12-13: "target random players and bully them ... especially hates the person who
// took her gold") ----
// Whoever stood nearest her box when a valuable left it is her thief: she picks them as her victim far more often.
// A victim is kept for a few bursts, then she may turn on someone else.
int g_thief = -1;
int g_victim = -1, g_victimBursts = 0;
// Her "relationship chart": a hate score per player slot. Everyone starts at 1; taking from her box +3, chasing her
// off (walking up to her, a light on her) +1. Her victim is picked by these weights.
float g_hate[coop::players::kMaxPeers + 1] = {};
float HateOf(int slot) {
    if (slot < 0 || slot > coop::players::kMaxPeers) return 1.f;
    return 1.f + g_hate[slot];
}
void AddHate(int slot, float v, const char* why) {
    if (slot < 0 || slot > coop::players::kMaxPeers) return;
    g_hate[slot] = std::min(g_hate[slot] + v, 12.f);
    UE_LOGI("ls_entity: her hate for slot %d is now %.0f (%s)", slot, static_cast<double>(1.f + g_hate[slot]), why);
}
void* BoxPtr();
void NoteThief() {
    void* box = BoxPtr();
    if (!box) return;
    const Pt b = PlaceOf(box);
    float best = 500.f;
    int slot = -1;
    for (const Target& t : LivePlayers()) {
        const float d = Dist3D(t.at, b);
        if (d < best) { best = d; slot = t.slot; }
    }
    if (slot < 0) return;
    g_thief = slot;
    AddHate(slot, 3.f, "took from her box");
}
void PickVictim() {
    if (g_victim >= 0 && --g_victimBursts > 0) return;
    const auto all = LivePlayers();
    if (all.empty()) { g_victim = -1; return; }
    float sum = 0.f;
    for (const Target& t : all) sum += HateOf(t.slot);
    float r = Rand(0.f, sum);
    int pick = all.back().slot;
    for (const Target& t : all) {
        const float w = HateOf(t.slot);
        if (r < w) { pick = t.slot; break; }
        r -= w;
    }
    if (pick != g_victim)
        UE_LOGI("ls_entity: she turns on slot %d (hate %.0f)%s", pick, static_cast<double>(HateOf(pick)),
                pick == g_thief ? " -- her thief" : "");
    g_victim = pick;
    g_victimBursts = 2 + RandInt(4);
}
bool VictimTarget(Target& out) {
    if (g_victim < 0) return false;
    for (const Target& t : LivePlayers())
        if (t.slot == g_victim) { out = t; return true; }
    g_victimBursts = 0;   // gone: someone else next burst
    return false;
}

// ---- HOST: the crate ----
bool BoxLive() { return g_box && R::IsLiveByIndex(g_box, g_boxIdx); }
void* BoxPtr() { return BoxLive() ? g_box : nullptr; }
// Her box held fast on this peer: the prop's own `frozen` and its physics off, every poll (a grab or a wake thaws it).
int64_t g_pinAt = 0;            // host: when her new box has settled and is pinned (0 = not yet asked)
void* g_peerBox = nullptr;      // a client's copy of her box, found by the host's word
int32_t g_peerBoxIdx = -1;
void PinBox(void* box) {
    if (!box || !R::IsLive(box)) return;
    ue_wrap::prop::WriteFrozen(box, true);
    if (E::IsActorRootSimulatingPhysics(box)) E::SetActorSimulatePhysics(box, false);
}
bool IsHerBox(void* o) {
    if (!o) return false;
    if (o == g_box && BoxLive()) return true;
    return o == g_peerBox && R::IsLiveByIndex(g_peerBox, g_peerBoxIdx);
}
void PinBoxAt(const Pt& at) {
    if (IsHost()) return;
    if (!R::IsLiveByIndex(g_peerBox, g_peerBoxIdx) || Dist3D(PlaceOf(g_peerBox), at) > 150.f) {
        g_peerBox = nullptr;
        float best = 150.f;
        for (const wchar_t* cls : kBoxClassNames)
            for (void* a : R::FindObjectsByClass(cls)) {
                if (!a || !R::IsLive(a)) continue;
                const float dd = Dist3D(PlaceOf(a), at);
                if (dd < best) { best = dd; g_peerBox = a; }
            }
        g_peerBoxIdx = g_peerBox ? R::InternalIndexOf(g_peerBox) : -1;
        if (g_peerBox) UE_LOGI("ls_entity: her box found on this peer (%.0f cm off) -- held fast", best);
    }
    PinBox(g_peerBox);
}
void* LoadClassPath(const wchar_t* path) {
    void* c = ue_wrap::asset_load::LoadObjectByPath(path);
    return c && R::IsLive(c) ? c : nullptr;
}
void PlaceBox(const char* why, bool withRelics);
// Her crate in a loaded world: the save keeps it (a prop with its inventory), so it is looked for -- among the game's
// containers and the crate classes, near where it was put or last seen -- and placed again only when three looks
// 10 s apart find none (a world that was never saved after she placed it). Never a second one beside a found one.
void FindBox() {
    if (BoxLive() || !g_s.box) return;
    if (g_boxSeenLive) {
        // Her box stood in this world and is gone now: broken or destroyed under the players' hands. No new one (a
        // duplicate); her valuables lie loose and are still hers (a sale still wakes her: the sale watch goes by
        // name), the loss arms her, and a battery laid where it stood still feeds her (PollLooseBattery).
        if (!g_boxGoneLogged) {
            g_boxGoneLogged = true;
            if (!g_s.armed) { g_s.armed = true; StoreState(); }
            UE_LOGW("ls_entity: her box is gone from the world (broken?) -- not placed again; armed; a battery left "
                    "where it stood still cures her");
        }
        return;
    }
    const int64_t now = NowMs();
    if (now < g_nextBoxFind) return;
    g_nextBoxFind = now + 10000;
    g_box = nullptr;   // a dead box's stale pointer is no find
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (!gm) return;
    std::vector<void*> cands;
    void* list[2048];
    const size_t n = CI::AllContainers(gm, list, 2048);
    cands.assign(list, list + n);
    for (const wchar_t* cls : kBoxClassNames)
        for (void* a : R::FindObjectsByClass(cls)) cands.push_back(a);
    float best = 250.f;
    for (void* c : cands) {
        if (!c || !R::IsLive(c)) continue;
        const Pt at = PlaceOf(c);
        const float dd = std::min(Dist3D(at, g_s.boxAt), Dist3D(at, g_s.boxAt0));
        if (dd < best) { best = dd; g_box = c; }
    }
    if (g_box) {
        g_boxIdx = R::InternalIndexOf(g_box);
        g_boxMisses = 0;
        g_boxSeenLive = true;
        g_pinAt = NowMs();
        UE_LOGI("ls_entity: her crate found again (%.0f cm from where it was, %ls)", best, R::ClassNameOf(g_box).c_str());
        return;
    }
    if (++g_boxMisses < 3) return;
    g_boxMisses = 0;
    UE_LOGW("ls_entity: her crate is not in this world (never saved?) -- placed again%s",
            g_s.cycleStart > -1000 ? " with her note only (she is awake)" : "");
    PlaceBox("placed again", g_s.cycleStart <= -1000);
}
// The valuables (list_props prices, read from the game's table 12-13): the dearest sellable rows are goldingot 1500,
// gravgun 500, rad 375 (RADIOACTIVE -- Kam's first test nearly killed Goku), the floor TVs 300 (too big for a box),
// large truffles 225. Hers: three gold ingots and two large truffles (plain props: no rot), 4950 points, all small
// (Kam 12-13 took the gravity gun out). Nothing radioactive or big
// ever: a stored list from an older build that holds one is replaced.
std::vector<std::wstring> PickRelics() {
    std::vector<std::wstring> out(std::begin(kRelicRows), std::end(kRelicRows));
    UE_LOGI("ls_entity: her valuables -- 3 gold ingots + 2 large truffles (4950 points)");
    return out;
}
void* SpawnRow(void* gm, void* fn, const std::wstring& name, const Pt& at) {
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return nullptr;
    const R::FName row = ue_wrap::fname_utils::StringToFName(name.c_str());
    const ue_wrap::FTransform xform = ue_wrap::MakeTransform(V(at));
    if (!f.SetRaw(L"prop", &row, sizeof(row)) || !f.SetRaw(L"InputPin", &xform, sizeof(xform)) ||
        !f.Set<int32_t>(L"Amount", 1) || !ue_wrap::Call(gm, f))
        return nullptr;
    return f.Get<void*>(L"actor ");   // the out pin's name carries a trailing space in the game's graph
}
// Where the crate goes: beside the note in the room behind the basement's fake wall.
bool BoxSpot(Pt& out) {
    std::vector<void*> walls = R::FindObjectsByClass(L"prop_basementSecretWall_C");
    void* wall = nullptr;
    for (void* w : walls)
        if (w && R::IsLive(w)) { wall = w; break; }
    if (!wall) {
        UE_LOGW("ls_entity: no prop_basementSecretWall_C in this world -- her crate waits");
        return false;
    }
    const Pt w = PlaceOf(wall);
    void* note = nullptr;
    float best = 900.f;
    for (const wchar_t* cls : kNoteClasses)
        for (void* a : R::FindObjectsByClass(cls)) {
            if (!a || !R::IsLive(a)) continue;
            const float d = Dist3D(PlaceOf(a), w);
            if (d < best) { best = d; note = a; }
        }
    void* ctx = ue_wrap::world_singleton::Gamemode();
    if (!ctx) return false;
    auto floorAt = [&](Pt& p) {
        ue_wrap::trace::Hit h;
        const uint8_t stat[] = {0};
        if (ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{p.x, p.y, p.z + 60.f}, ue_wrap::FVector{p.x, p.y, p.z - 300.f},
                                              stat, 1, nullptr, 0, &h) && h.blocked) {
            p.z = h.point.Z;
            return true;
        }
        return false;
    };
    if (note) {
        const Pt n = PlaceOf(note);
        UE_LOGI("ls_entity: the fake wall at (%.0f, %.0f, %.0f), the note (%ls) %.0f cm from it at (%.0f, %.0f, %.0f)",
                w.x, w.y, w.z, R::ClassNameOf(note).c_str(), best, n.x, n.y, n.z);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 3.14159265f / 4.f;
            Pt p{n.x + 90.f * std::cos(a), n.y + 90.f * std::sin(a), n.z};
            if (ue_wrap::trace::LineBlockedStatDyn(ctx, ue_wrap::FVector{n.x, n.y, n.z + 30.f}, ue_wrap::FVector{p.x, p.y, p.z + 30.f}) != 0)
                continue;
            if (!floorAt(p)) continue;
            out = p;
            return true;
        }
    }
    // No note found near it: 2 m behind the wall, the side away from the base's middle.
    float dx = w.x - kBaseCentre.x, dy = w.y - kBaseCentre.y;
    const float len = std::max(1.f, std::sqrt(dx * dx + dy * dy));
    dx /= len;
    dy /= len;
    Pt p{w.x + dx * 200.f, w.y + dy * 200.f, w.z};
    if (!floorAt(p)) p.z = w.z;
    UE_LOGW("ls_entity: no note found near the fake wall at (%.0f, %.0f, %.0f) -- her crate goes 2 m behind it", w.x, w.y, w.z);
    out = p;
    return true;
}
struct FillItem { void* a; int32_t idx; std::wstring row; };
struct Fill { std::vector<FillItem> items; int64_t at = 0; };
Fill g_fill;
void FileBox(int64_t now) {
    if (g_fill.at == 0 || now < g_fill.at) return;
    void* inv = BoxLive() ? CI::InventoryOf(g_box) : nullptr;
    int filed = 0;
    for (const FillItem& f : g_fill.items) {
        const bool live = f.a && R::IsLiveByIndex(f.a, f.idx);
        if (!live) continue;
        E::SetActorEnableCollision(f.a, true);
        E::SetActorHiddenInGame(f.a, false);
        if (inv && CI::AddItemAsObject(inv, f.a)) { ++filed; continue; }
        if (R::IsLive(f.a)) E::DestroyActor(f.a);   // never left loose beside the box (Kam's spilled TVs)
        UE_LOGW("ls_entity: '%ls' did not fit her box -- not placed", f.row.c_str());
    }
    UE_LOGI("ls_entity: %d of %zu things filed into her box", filed, g_fill.items.size());
    g_fill = Fill{};
    g_relicsSeen = -1;
}
void PlaceBox(const char* why, bool withRelics) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* spawnFn = gm ? R::FindFunction(R::ClassOf(gm), L"spawnPropThroughGamemode") : nullptr;
    if (!gm || !spawnFn) return;
    Pt at{};
    if (!BoxSpot(at)) return;
    void* cls = nullptr;
    for (const wchar_t* p : kBoxClassPaths)
        if ((cls = LoadClassPath(p))) break;
    if (!cls) {
        UE_LOGW("ls_entity: no crate class loaded -- her crate waits");
        return;
    }
    const Pt where{at.x, at.y, at.z + 40.f};
    void* box = E::SpawnActor(cls, V(where));   // by class: the row's spawn could roll its own loot (a battery cures her)
    void* inv = box ? CI::InventoryOf(box) : nullptr;
    if (box) {   // never locked (prop_container's own `locked`; the old crate defaults it on)
        int32_t off = -1;
        uint8_t mask = 0;
        if (R::FindBoolProperty(R::ClassOf(box), L"locked", off, mask) && off >= 0)
            *(static_cast<uint8_t*>(box) + off) &= static_cast<uint8_t>(~mask);
    }
    if (!inv) {
        UE_LOGW("ls_entity: her crate did not spawn or has no inventory (%p)", box);
        if (box) E::DestroyActor(box);
        return;
    }
    if (g_s.relics.empty()) g_s.relics = PickRelics();
    // Kam 12-13: items filed the frame they spawned showed the placeholder icon, "[goldingot]" and volume 0 -- so they
    // are spawned now (held still, hidden, over the box) and filed by FileBox ~2 s later, fully begun.
    g_fill = Fill{};
    for (const std::wstring& r : g_s.relics) {
        if (!withRelics) break;
        void* item = SpawnRow(gm, spawnFn, r, {where.x, where.y, where.z + 80.f});
        if (item && R::IsLive(item)) {
            E::SetActorHiddenInGame(item, true);
            E::SetActorEnableCollision(item, false);
            g_fill.items.push_back({item, R::InternalIndexOf(item), r});
        } else {
            UE_LOGW("ls_entity: '%ls' did not spawn -- not placed", r.c_str());
        }
    }
    // Her note, a sheet of paper with two pages of her warning.
    void* paper = SpawnRow(gm, spawnFn, L"paper", {where.x, where.y, where.z + 100.f});
    if (!paper || !R::IsLive(paper)) {
        paper = nullptr;
        if (void* pc = LoadClassPath(kPaperClassPath)) paper = E::SpawnActor(pc, ue_wrap::FVector{where.x, where.y, where.z + 100.f});
    }
    if (paper) {
        const std::vector<std::wstring> pages(std::begin(kNotePages), std::end(kNotePages));
        if (ue_wrap::notebook::WritePages(paper, pages)) {
            E::SetActorHiddenInGame(paper, true);
            E::SetActorEnableCollision(paper, false);
            g_fill.items.push_back({paper, R::InternalIndexOf(paper), L"(her note)"});
        } else {
            UE_LOGW("ls_entity: her note was not written -- it lies by the box");
        }
    }
    g_fill.at = NowMs() + 2000;
    const int filed = 0;
    const bool noted = paper != nullptr;
    g_box = box;
    g_boxIdx = R::InternalIndexOf(box);
    g_boxSeenLive = true;
    g_pinAt = NowMs() + 3000;   // it drops onto the floor first, then it is held fast
    if (!g_s.box) g_s.boxAt0 = where;
    g_s.box = true;
    g_s.boxAt = where;
    g_relicsSeen = -1;   // counted once FileBox has filed them
    StoreState();
    UE_LOGI("ls_entity: her crate is placed (%s) at (%.0f, %.0f, %.0f) with %d of %zu valuables, note %d", why, where.x,
            where.y, where.z, filed, g_s.relics.size(), noted ? 1 : 0);
}

// ===================================================================================================================
// ---- HOST: the manifestation (her copy) ----
struct Run {
    uint8_t kind = kMfNone;
    int64_t startAt = 0, endAt = 0, fadeAt = 0;
    bool fading = false;
    float opacity = 1.f;
    void* root = nullptr;        // an apparition: the light group she darkened
    int32_t rootIdx = -1;
    int64_t litMs = 0, litLocalAt = 0;
    int64_t litAt[coop::players::kMaxPeers] = {};
    int64_t nextScream = 0;
    bool stalk = false;   // Kam 12-13: with her scream she shows up near a player and creeps after them
    // the attack
    int prey = -1;
    int64_t chaseAt = 0, nextTake = 0;
    int lastTake = -1;
    std::vector<ue_wrap::FVector> path;
    size_t pathIdx = 1;
    int64_t pathAt = 0;
    bool caught = false;
    Pt progressAt{};
    int64_t progressMs = 0;      // last time she got 1 m nearer her prey
    float bestDist = 1e30f;
    int relocations = 0;
    void* doorWait = nullptr;    // a closed door in her way she opened (or found locked)
};
Run g_m;
int64_t g_lastPoseAt = 0;

// The floor under a standing spot: a WorldStatic trace from knee height down (never from above, which lands on a table
// or a prop), the point kept when nothing is hit.
Pt OnFloor(const Pt& p) {
    void* ctx = Ctx();
    if (!ctx) return p;
    ue_wrap::trace::Hit h;
    const uint8_t stat[] = {0};
    if (ue_wrap::trace::LineHitForObjects(ctx, ue_wrap::FVector{p.x, p.y, p.z + 50.f}, ue_wrap::FVector{p.x, p.y, p.z - 250.f},
                                          stat, 1, nullptr, 0, &h) && h.blocked)
        return {p.x, p.y, h.point.Z};
    return p;
}
void StartManifest(uint8_t kind, const Pt& atIn, float opacity, uint8_t clip, const char* why) {
    if (g_c.active) EndLocal("a new manifestation");
    const Pt at = OnFloor(atIn);
    Target t{};
    float yaw = 0.f;
    if (Nearest(at, t)) yaw = YawTo(at, t.at);
    BeginLocal(at, yaw, 0, kind);
    g_m = Run{};
    g_m.kind = kind;
    g_m.startAt = NowMs();
    g_m.opacity = opacity;
    g_c.clip = clip;
    g_c.opacity = g_c.wantOpacity = opacity;
    HV::SetStory("ls", true);
    g_dbg.last = static_cast<uint8_t>(8 + kind);
    g_dbg.lastAt = NowMs();
    Send(PoseNow(N::kStoryOpStart));
    UE_LOGI("ls_entity: she manifests (%s) kind %u at (%.0f, %.0f, %.0f), opacity %.2f", why, kind, at.x, at.y, at.z, opacity);
}
void StartFade(const char* why) {
    if (g_m.fading || !g_c.active) return;
    g_m.fading = true;
    g_m.fadeAt = NowMs();
    UE_LOGI("ls_entity: she fades (%s)", why);
}
void FinishManifest() {
    if (g_m.kind == kMfAttack) HostFx(kFxChaseStop, g_c.pos);
    Send(PoseNow(N::kStoryOpEnd));
    EndLocal("her manifestation ended");
    g_m = Run{};
}

// ---- HOST: the power cut ----
void PowerCut(const char* why) {
    void* panel = PC::EnsureResolved() ? PC::Panel() : nullptr;
    bool solar = false;
    uint8_t mask = 0xFF;
    if (panel) {
        solar = PC::CallSolar(panel);
        if (!PC::ReadPress(panel, mask) || mask != 0) {
            PC::WritePress(panel, 0);   // the breakers down by hand, then the panel's own apply
            PC::ButtonsVisibility(panel);
            PC::ReadPress(panel, mask);
        }
    }
    HostFx(kFxCut, kBaseCentre);
    g_dbg.last = 13;
    g_dbg.lastAt = NowMs();
    UE_LOGI("ls_entity: she cuts the power (%s) -- panel %p, solar %d, breakers now 0x%02X", why, panel, solar ? 1 : 0, mask);
}
bool PowerBack() {
    void* panel = PC::EnsureResolved() ? PC::Panel() : nullptr;
    uint8_t mask = 0;
    return panel && PC::ReadPress(panel, mask) && mask != 0;
}

// ---- HOST: the trigger and the reveal ----
enum Seq : uint8_t { kSeqNone = 0, kSeqLament, kSeqCut };
void Trigger(const char* why) {
    if (g_s.cured || g_seq != kSeqNone || g_s.cycleStart > -1000) return;
    int hour = -1;
    const int day = ReadDay(&hour);
    const int idx = NightIndex(day, hour);
    g_s.cycleStart = idx > -1000 ? idx : std::max(day, 0);   // tonight is her night 1
    g_s.armed = true;
    StoreState();
    g_seq = kSeqLament;
    const int ms = HV::WorldClipMs(kClipName, HV::Event::Lament, 0);
    g_seqAt = NowMs() + (ms > 0 ? ms : 17300) + 400;
    HostFx(kFxLament, kBaseCentre);
    UE_LOGI("ls_entity: SHE WAKES (%s) -- the lament, then the dark", why);
    g_dbg.last = 12;
    g_dbg.lastAt = NowMs();
}
void TickSeq(int64_t now) {
    if (g_seq != kSeqLament || now < g_seqAt) return;
    const bool others = OtherStoryOn();   // asked while her own waking still holds her story flag
    g_seq = kSeqNone;
    PowerCut("her waking");
    HostFx(kFxLullaby, kBaseCentre);
    // she waits by her crate, staring, for whoever goes to the breakers
    if (g_s.box && !others) {
        Pt at{g_s.boxAt.x + 80.f, g_s.boxAt.y, g_s.boxAt.z - 40.f};
        Pt nav{};
        if (OnNav(at, nav, 200.f)) at = nav;
        StartManifest(kMfReveal, at, 0.85f, kClipStare, "by her crate");
    }
}

// ---- HOST: watching the crate ----
void PollBox(int64_t now) {
    FileBox(now);
    if (g_fill.at != 0) return;   // her things are not in yet
    if (now < g_nextBoxPoll) return;
    g_nextBoxPoll = now + kPollBoxMs;
    FindBox();
    if (!BoxLive()) {
        // Her box broke: a battery laid where it stood (within 2 m) feeds her all the same.
        if (g_boxGoneLogged && !g_s.cured) {
            for (const wchar_t* cls : {L"prop_batts_C", L"prop_batts_acc_C", L"prop_atvcarbattery_C", L"prop_wirebattery_C"})
                for (void* a : R::FindObjectsByClass(cls)) {
                    if (!a || !R::IsLive(a) || Dist3D(PlaceOf(a), g_s.boxAt) > 200.f) continue;
                    g_s.cured = true;
                    StoreState();
                    g_seq = kSeqNone;
                    if (g_c.active) StartFade("she was fed -- cured");
                    HostFx(kFxChaseStop, g_c.pos);
                    UE_LOGI("ls_entity: a battery (%ls) lies where her box stood -- she is fed and sleeps for good",
                            R::ClassNameOf(a).c_str());
                    return;
                }
        }
        return;
    }
    if (g_pinAt && now >= g_pinAt) {
        static void* s_said = nullptr;
        if (s_said != g_box) {
            s_said = g_box;
            UE_LOGI("ls_entity: her box (%ls) is held fast: frozen, no physics, no damage, no grab", R::ClassNameOf(g_box).c_str());
        }
        PinBox(g_box);
        static int64_t s_toldAt = 0;
        if (now - s_toldAt >= 10000) {   // the peers pin their own copy
            s_toldAt = now;
            N::StoryEventPayload p{};
            p.event = N::kStoryEventLs;
            p.op = N::kLsOpFx;
            p.scene = kFxBoxAt;
            const Pt b = PlaceOf(g_box);
            p.x = b.x;
            p.y = b.y;
            p.z = b.z;
            Send(p);
        }
    }
    if (const Pt now2 = PlaceOf(g_box); Dist3D(now2, g_s.boxAt) > 100.f) {   // carried: remember where it is now
        g_s.boxAt = now2;
        StoreState();
    }
    void* inv = CI::InventoryOf(g_box);
    std::vector<ue_wrap::inventory_item::Item> items;
    if (!inv || !CI::ReadContents(inv, items, 256)) return;
    int relics = 0;
    std::set<std::wstring> want;
    for (const std::wstring& r : g_s.relics) want.insert(Lower(r));
    // Kam 12-13: "will work but consume 5% of that battery a day and come back when it detects 0% power in the box".
    // The charge is the battery's own invRead_Energy (prop_batts_C, prop_batts_acc_C: what the game shows as Charge),
    // inside its entry's saved stream.
    float charge = 0.f;
    int battIdx = -1;
    std::wstring battText;
    for (size_t i = 0; i < items.size(); ++i) {
        const ue_wrap::inventory_item::Item& it = items[i];
        if (ue_wrap::inventory_item::IsEmpty(it)) continue;
        const std::wstring n = Lower(it.name);
        if (want.count(n)) ++relics;
        const std::wstring leaf = ue_wrap::inventory_item::ClassLeaf(it);
        if (leaf != L"prop_batts_C" && leaf != L"prop_batts_acc_C") continue;
        void* cls = R::FindClass(leaf.c_str());
        std::wstring v;
        if (!cls || !ue_wrap::player_record::GetPropertyInBytes(cls, it.actorData, L"invRead_Energy", v)) continue;
        const float e = std::wcstof(v.c_str(), nullptr);
        if (!std::isfinite(e) || e <= 0.f) continue;
        charge += e;
        if (battIdx < 0) { battIdx = static_cast<int>(i); battText = v; }
    }
    int hour = -1;
    const int day = ReadDay(&hour);
    const int unit = day < 0 ? -1000 : g_testEnv == 1 ? day * 24 + std::max(hour, 0) : day;   // a day, an hour under the test
    if (charge > 0.f && !g_s.cured) {
        g_s.cured = true;
        g_s.sleptFrom = unit;
        g_s.drainedAt = unit;
        StoreState();
        g_seq = kSeqNone;
        if (g_c.active) StartFade("she was fed -- asleep");
        HostFx(kFxChaseStop, g_c.pos);
        UE_LOGI("ls_entity: a battery (charge %.1f) lies in her crate -- she is fed and sleeps while it holds",
                static_cast<double>(charge));
        return;
    }
    if (g_s.cured && charge > 0.f && unit > -1000 && g_s.drainedAt > -1000 && unit > g_s.drainedAt && battIdx >= 0) {
        const float take = 5.f * static_cast<float>(unit - g_s.drainedAt);
        ue_wrap::inventory_item::Item& it = items[static_cast<size_t>(battIdx)];
        const float was = std::wcstof(battText.c_str(), nullptr);
        const float now3 = std::max(0.f, was - take);
        wchar_t buf[32];
        if (battText.find(L'.') != std::wstring::npos) std::swprintf(buf, 32, L"%.3f", static_cast<double>(now3));
        else std::swprintf(buf, 32, L"%d", static_cast<int>(std::lround(now3)));
        void* cls = R::FindClass(ue_wrap::inventory_item::ClassLeaf(it).c_str());
        if (cls && ue_wrap::player_record::SetPropertyInBytes(cls, it.actorData, L"invRead_Energy", buf) &&
            CI::WriteContents(inv, items) == CI::WriteResult::Written) {
            g_s.drainedAt = unit;
            StoreState();
            charge -= was - now3;
            UE_LOGI("ls_entity: she fed on her battery: %.1f -> %.1f (%d %s)", static_cast<double>(was),
                    static_cast<double>(now3), static_cast<int>(take / 5.f), g_testEnv == 1 ? "hours" : "days");
        }
    } else if (g_s.cured && g_s.drainedAt <= -1000 && unit > -1000) {
        g_s.drainedAt = unit;   // an older save's cure: the drain starts now
        if (g_s.sleptFrom <= -1000) g_s.sleptFrom = unit;
        StoreState();
    }
    if (g_s.cured && charge <= 0.f && unit > -1000) {   // flat or taken out: she wakes where she left off
        if (g_s.cycleStart > -1000 && g_s.sleptFrom > -1000 && unit > g_s.sleptFrom) g_s.cycleStart += unit - g_s.sleptFrom;
        g_s.cured = false;
        g_s.sleptFrom = g_s.drainedAt = -1000;
        StoreState();
        UE_LOGI("ls_entity: her battery is flat or gone -- she WAKES (cycle night 1 now = %d)", g_s.cycleStart);
    }
    if (g_relicsSeen < 0) g_relicsSeen = relics;
    if (relics < g_relicsSeen) NoteThief();
    if (relics < g_relicsSeen && !g_s.armed) {
        g_s.armed = true;
        StoreState();
        UE_LOGI("ls_entity: a valuable was taken from her crate (%d -> %d) -- she is ARMED", g_relicsSeen, relics);
    }
    g_relicsSeen = relics;
}

// ---- HOST: the sale watch (lib_C::sellObject, the game's own sale: the coin gun's arbiter, the drone's sell) ----
UE_FACT_FN(kRowSellObject, "ls_entity", L"lib_C", L"sellObject", Declared);
constexpr int kTagSell = 0x4C53534F;   // 'LSSO'
R::ParamOffset g_sellArg{L"object"};
bool g_sellWatched = false, g_sellSettled = false;
SG::Verdict OnSellPre(const SG::Call& call) {
    if (!IsHost() || g_s.cured || !g_s.box || g_s.relics.empty()) return SG::Verdict::Run;
    const int32_t off = g_sellArg.Of(call.function);
    if (off < 0 || !call.locals) return SG::Verdict::Run;
    R::FName name{};
    std::memcpy(&name, call.locals + off, sizeof(name));
    const std::wstring n = Lower(R::ToString(name));
    for (const std::wstring& r : g_s.relics) {
        if (Lower(r) != n) continue;
        UE_LOGI("ls_entity: one of her valuables ('%ls') is being SOLD (armed %d)", r.c_str(), g_s.armed ? 1 : 0);
        // Only a SALE wakes her (Kam 12-13): taking one out of her box arms her, nothing more. Gold ingots are found
        // elsewhere too (dirthole digs, undergroundGarbageSpawner), so a sale counts only once her box was robbed.
        if (g_s.armed || g_testEnv == 1) Trigger("her valuable was sold");
        break;
    }
    return SG::Verdict::Run;
}

// ---- every peer: her box takes no damage and no grab (prop_C's own bodies, cancelled on her box only) ----
UE_FACT_FN(kRowBoxDamage, "ls_entity", L"prop_C", L"addDamage", Declared);
UE_FACT_FN(kRowBoxPhysDmg, "ls_entity", L"prop_C", L"receivedPhyiscsDamage", Declared);
UE_FACT_FN(kRowBoxPreDestroy, "ls_entity", L"prop_C", L"physPreDestroyed", Declared);
UE_FACT_FN(kRowBoxDestroy, "ls_entity", L"prop_C", L"physDestroyed", Declared);
UE_FACT_FN(kRowBoxBlast, "ls_entity", L"prop_C", L"reachedByExplosion", Declared);
UE_FACT_FN(kRowBoxFire, "ls_entity", L"prop_C", L"fireDamage", Declared);
UE_FACT_FN(kRowBoxGrab, "ls_entity", L"prop_C", L"playerTryToGrab", Declared);
UE_FACT_FN(kRowBoxHold, "ls_entity", L"prop_C", L"playerTryToHold", Declared);
UE_FACT_FN(kRowBoxCollect, "ls_entity", L"prop_C", L"playerTryToCollect", Declared);
UE_FACT_FN(kRowBoxUnfreeze, "ls_entity", L"prop_C", L"awakeUnfreeze", Declared);
UE_FACT_FN(kRowBoxKick, "ls_entity", L"prop_C", L"kick", Declared);
SG::Verdict OnBoxPre(const SG::Call& c) {
    if (!IsHerBox(c.object)) return SG::Verdict::Run;
    static uint32_t s_n = 0;
    if (++s_n <= 20) UE_LOGI("ls_entity: her box refused %ls", R::ToString(R::NameOf(c.function)).c_str());
    return SG::Verdict::Cancel;
}
void WatchBox() {
    const ue_wrap::facts::Function* rows[] = {&kRowBoxDamage, &kRowBoxPhysDmg, &kRowBoxPreDestroy, &kRowBoxDestroy,
                                              &kRowBoxBlast, &kRowBoxFire, &kRowBoxGrab, &kRowBoxHold, &kRowBoxCollect,
                                              &kRowBoxUnfreeze, &kRowBoxKick};
    int tag = 0x4C534230;   // 'LSB0'..
    for (const ue_wrap::facts::Function* r : rows)
        if (!SG::WatchName(*r, tag++, &OnBoxPre, nullptr)) UE_LOGW("ls_entity: a box guard watch was refused");
}

// ---- HOST: the nights ----
int64_t g_nextAct = 0;
int g_burstLeft = 0, g_burstTries = 0;
uint32_t g_burstUsed = 0;
std::vector<std::pair<void*, int32_t>> g_switches;
int64_t g_switchesAt = 0;
void ListSwitches(int64_t now) {
    if (now - g_switchesAt < 60000 && !g_switches.empty()) return;
    g_switchesAt = now;
    g_switches.clear();
    for (void* sw : R::FindObjectsByClass(L"lightswitch_C"))
        if (sw && R::IsLive(sw) && NearBase(PlaceOf(sw))) g_switches.emplace_back(sw, R::InternalIndexOf(sw));
}
bool SomeoneInBase(Target& out) {
    std::vector<Target> in;
    for (const Target& t : LivePlayers())
        if (NearBase(t.at)) in.push_back(t);
    if (in.empty()) return false;
    out = in[RandInt(static_cast<int>(in.size()))];
    return true;
}
Pt AroundPlayerAt(const Pt& at, float r0, float r1) {
    for (int i = 0; i < 8; ++i) {
        const float a = Rand(0.f, 6.2831853f), r = Rand(r0, r1);
        Pt nav{};
        if (OnNav({at.x + r * std::cos(a), at.y + r * std::sin(a), at.z}, nav, 200.f)) return nav;
    }
    return at;
}
Pt AroundPlayer(const Target& t, float r0, float r1) {
    for (int i = 0; i < 8; ++i) {
        const float a = Rand(0.f, 6.2831853f), r = Rand(r0, r1);
        Pt p{t.at.x + r * std::cos(a), t.at.y + r * std::sin(a), t.at.z};
        Pt nav{};
        if (OnNav(p, nav, 200.f)) return nav;
    }
    return t.at;
}
// An apparition in the room whose light she just put out: a NavMesh point 1.5-3.5 m from the switch, in its sight,
// not on top of a player.
bool Apparition(void* sw, void* root, int night) {
    if (g_c.active || OtherStoryOn()) return false;
    const Pt s = PlaceOf(sw);
    for (int i = 0; i < 12; ++i) {
        const float a = Rand(0.f, 6.2831853f), r = Rand(150.f, 350.f);
        Pt p{s.x + r * std::cos(a), s.y + r * std::sin(a), s.z - 100.f};
        Pt nav{};
        if (!OnNav(p, nav, 150.f)) continue;
        if (!Clear({s.x, s.y, s.z}, {nav.x, nav.y, nav.z + 120.f})) continue;
        Target t{};
        float d = 0.f;
        if (!Nearest(nav, t, &d) || d < VanishCm() + 150.f || d > 2500.f) continue;
        StartManifest(kMfApparition, nav, OpacityFor(night), kClipStare, "in the room she darkened");
        g_m.root = root;
        g_m.rootIdx = root ? R::InternalIndexOf(root) : -1;
        g_m.endAt = NowMs() + static_cast<int64_t>(Rand(static_cast<float>(kApparitionMinMs), static_cast<float>(kApparitionMaxMs)));
        g_m.nextScream = NowMs() + static_cast<int64_t>(Rand(4000.f, 12000.f));
        g_m.stalk = true;   // Kam 12-13: when she appears she walks closer and closer
        return true;
    }
    return false;
}
// ---- every peer: her night-7 lock on the base's OUTSIDE doors (Kam 12-13) ----
// An outside door: near the base, open sky (no roof in 30 m up) on one side of it and a roof on the other. Locked =
// shut (force-snap) and unpowered (`active` false), held so every 250 ms: her cut's blackout opens doors that do not
// ignore one, and a press opens an unpowered door by hand while the power is off. Let go (each door's own `active`
// back) when she gets someone, after 2 minutes, when her copy goes, the world unloads or the session ends.
struct LockedDoor { void* d; int32_t idx; bool wasActive; bool wasJammed; };
// The lobby's glass double door (lobbyDoor_C, the base's FRONT DOOR) is no door_C: two physics leaves on hinges that a
// walk pushes open. Held: the leaf's physics off, snapped to where its ChildActorComponent put it (shut).
struct HeldLeaf { void* leaf; int32_t idx; void* cac; int32_t cacIdx; bool wasSim; };
std::vector<HeldLeaf> g_leaves;
std::vector<LockedDoor> g_locked;
int64_t g_lockedAt = 0, g_lockTickAt = 0;
constexpr int64_t kDoorLockCapMs = 120000;
bool SkyAbove(const Pt& p) { return Clear(p, {p.x, p.y, p.z + 3000.f}); }
void LeafShut(const HeldLeaf& h) {
    ue_wrap::FVector at{};
    ue_wrap::FRotator rot{};
    if (!E::TryGetComponentLocation(h.cac, at) || !E::TryGetComponentWorldRotation(h.cac, rot)) return;
    E::SetActorSimulatePhysics(h.leaf, false);
    E::SetActorLocation(h.leaf, at);
    E::SetActorRotation(h.leaf, rot);
}
void HoldLobby(void* lobby) {
    for (const wchar_t* nm : {L"doorL", L"doorR"}) {
        const int32_t off = R::FindPropertyOffset(R::ClassOf(lobby), nm);
        void* cac = off >= 0 ? *reinterpret_cast<void**>(static_cast<char*>(lobby) + off) : nullptr;
        if (!cac || !R::IsLive(cac)) continue;
        const int32_t co = R::FindPropertyOffset(R::ClassOf(cac), L"ChildActor");
        void* leaf = co >= 0 ? *reinterpret_cast<void**>(static_cast<char*>(cac) + co) : nullptr;
        if (!leaf || !R::IsLive(leaf)) continue;
        HeldLeaf h{leaf, R::InternalIndexOf(leaf), cac, R::InternalIndexOf(cac), E::IsActorRootSimulatingPhysics(leaf)};
        LeafShut(h);
        g_leaves.push_back(h);
    }
}
// Outdoors: open sky, or (under a porch roof) open ground around -- 5 of 8 ways clear for 12 m.
bool Outdoors(const Pt& p) {
    if (SkyAbove(p)) return true;
    int open = 0;
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * 3.14159265f / 4.f;
        if (Clear(p, {p.x + 1200.f * std::cos(a), p.y + 1200.f * std::sin(a), p.z})) ++open;
    }
    return open >= 5;
}
// door_C's `jammed`: its doorOpen then plays the jam shake and never opens -- a press or a walk-up included.
bool DoorJam(void* door, bool* read, const bool* write) {
    int32_t off = -1;
    uint8_t mask = 0;
    if (!R::FindBoolProperty(R::ClassOf(door), L"jammed", off, mask) || off < 0 || !mask) return false;
    uint8_t& b = *(static_cast<uint8_t*>(door) + off);
    if (read) *read = (b & mask) != 0;
    if (write) b = static_cast<uint8_t>(*write ? (b | mask) : (b & ~mask));
    return true;
}
void LockDoors(bool lock, const char* why) {
    if (!lock) {
        if (g_locked.empty() && g_leaves.empty()) return;
        int n = 0;
        for (const LockedDoor& l : g_locked)
            if (l.d && R::IsLiveByIndex(l.d, l.idx)) {
                ue_wrap::door::WriteActive(l.d, l.wasActive);
                DoorJam(l.d, nullptr, &l.wasJammed);
                ++n;
            }
        g_locked.clear();
        for (const HeldLeaf& h : g_leaves)
            if (R::IsLiveByIndex(h.leaf, h.idx)) { E::SetActorSimulatePhysics(h.leaf, h.wasSim); ++n; }
        g_leaves.clear();
        g_lockedAt = 0;
        if (IsHost() && !g_s.lockedDoors.empty()) { g_s.lockedDoors.clear(); StoreState(); }
        UE_LOGI("ls_entity: the base's outside doors are let go (%s): %d", why, n);
        return;
    }
    if (!g_locked.empty() || !g_leaves.empty() || !ue_wrap::door::EnsureResolved()) return;
    // Kam 12-13 "just walked outside" (the FRONT DOOR) with 3 locked: the class search is by exact name, so door_C's
    // subclasses (door_scaled_C, door_pryable_C) were never looked at, and a porch roof fooled the sky test. Every
    // door-ish actor near the base is logged once with what the test said.
    static const wchar_t* const kDoorish[] = {L"door_C", L"door_scaled_C", L"door_pryable_C", L"lobbyDoor_C", L"garage_C",
                                              L"hallwayDoor_C", L"swingdoor_C", L"bunkerHatch_C", L"TheDoor_C", L"cargoliftDoor_C"};
    for (const wchar_t* cls : kDoorish)
        for (void* d : R::FindObjectsByClass(cls)) {
            if (!d || !R::IsLive(d)) continue;
            const Pt at = PlaceOf(d);
            if (!NearBase(at)) continue;
            const ue_wrap::FVector f = E::GetActorForwardVector(d);
            Pt a{at.x + f.X * 220.f, at.y + f.Y * 220.f, at.z + 100.f}, b{at.x - f.X * 220.f, at.y - f.Y * 220.f, at.z + 100.f};
            bool oa = Outdoors(a), ob = Outdoors(b);
            if (oa == ob) {   // a door whose forward runs along its wall: across it instead
                a = {at.x - f.Y * 220.f, at.y + f.X * 220.f, at.z + 100.f};
                b = {at.x + f.Y * 220.f, at.y - f.X * 220.f, at.z + 100.f};
                oa = Outdoors(a);
                ob = Outdoors(b);
            }
            const bool lobby = std::wcscmp(cls, L"lobbyDoor_C") == 0;
            const bool outside = oa != ob || lobby;   // the lobby's door is the front door whatever the test says
            const bool lockable = ue_wrap::door::IsDoor(d) || lobby;
            UE_LOGI("ls_entity: door near the base: %ls '%ls' at (%.0f, %.0f, %.0f), outdoors %d|%d -> %s", cls,
                    lockable ? ue_wrap::door::GetKeyString(d).c_str() : L"-", at.x, at.y, at.z, oa ? 1 : 0, ob ? 1 : 0,
                    !outside ? "inside" : lockable ? "OUTSIDE: locked" : "OUTSIDE (not a door_C: cannot lock)");
            if (!outside || !lockable) continue;
            if (lobby) { HoldLobby(d); continue; }
            bool act = true, jam = false;
            ue_wrap::door::TryReadActive(d, act);
            DoorJam(d, &jam, nullptr);
            g_locked.push_back({d, R::InternalIndexOf(d), act, jam});
        }
    g_lockedAt = NowMs();
    g_lockTickAt = 0;
    if (IsHost()) {   // kept with her record, so a save made while they are held is put right at the next load
        std::string rec;
        for (const LockedDoor& l : g_locked) {
            const std::wstring k = ue_wrap::door::GetKeyString(l.d);
            if (k.empty() || k == L"None") continue;
            rec += (rec.empty() ? "" : "|") + coop::text::ToUtf8(k) + (l.wasActive ? ":1" : ":0") + (l.wasJammed ? ":1" : ":0");
        }
        g_s.lockedDoors = rec;
        StoreState();
    }
    UE_LOGI("ls_entity: %zu outside doors of the base LOCKED, %zu lobby leaves held (%s)", g_locked.size(), g_leaves.size(), why);
}
void TickDoors(int64_t now) {
    if (g_locked.empty() && g_leaves.empty()) return;
    if (now - g_lockedAt > kDoorLockCapMs) { LockDoors(false, "2 minutes passed"); return; }
    if (now < g_lockTickAt) return;
    g_lockTickAt = now + 250;
    for (const LockedDoor& l : g_locked) {
        if (!l.d || !R::IsLiveByIndex(l.d, l.idx)) continue;
        bool open = false, act = false, jam = true;
        if (DoorJam(l.d, &jam, nullptr) && !jam) { const bool t = true; DoorJam(l.d, nullptr, &t); }   // its unjam timer
        if (ue_wrap::door::TryReadOpenIntent(l.d, open) && open) {
            ue_wrap::door::ForceClose(l.d);
            UE_LOGI("ls_entity: a locked door was open -- shut again");
        }
        if (ue_wrap::door::TryReadActive(l.d, act) && act) ue_wrap::door::WriteActive(l.d, false);
    }
    for (const HeldLeaf& h : g_leaves)   // shut again (a grab or a shove thaws a leaf)
        if (R::IsLiveByIndex(h.leaf, h.idx) && R::IsLiveByIndex(h.cac, h.cacIdx)) LeafShut(h);
}
bool PickPrey(Target& t);
// Kam 12-13 "make her smart": the rooms she darkened (switches she put out). While a player is in one and its light
// is still off, she works faster there and picks that player first.
struct Dark { void* sw; int32_t idx; void* root; };
std::vector<Dark> g_dark;
bool InHerDark(Target& out) {
    for (size_t i = 0; i < g_dark.size();) {
        const Dark& d = g_dark[i];
        bool on = true;
        if (!R::IsLiveByIndex(d.sw, d.idx) || !d.root || !LS::TryReadActive(d.root, on) || on) {
            g_dark.erase(g_dark.begin() + static_cast<std::ptrdiff_t>(i));   // a player put it back on
            continue;
        }
        ++i;
    }
    for (const Target& t : LivePlayers())
        for (const Dark& d : g_dark)
            if (Dist3D(PlaceOf(d.sw), t.at) < 1000.f) { out = t; return true; }
    return false;
}
// A client lands her flip: the switch nearest x,y,z through its own use() (the switch moves and its lamps with it),
// then the group set outright if the breaker gate held use() back.
void ApplySwitch(const Pt& at, bool on) {
    if (!LS::EnsureSwitchResolved() || !LS::EnsureResolved()) return;
    ListSwitches(NowMs());
    void* best = nullptr;
    float bd = 80.f;
    for (auto& [sw, idx] : g_switches) {
        if (!R::IsLiveByIndex(sw, idx)) continue;
        const float dd = Dist3D(PlaceOf(sw), at);
        if (dd < bd) { bd = dd; best = sw; }
    }
    void* root = best ? LS::SwitchRoot(best) : nullptr;
    bool cur = !on;
    if (!root || !LS::TryReadActive(root, cur) || cur == on) return;
    LS::CallUse(best);
    if (LS::TryReadActive(root, cur) && cur != on) LS::ApplyGroupState(root, on);
}
// Kam 12-13: she really turns the lights off where a player is (the switch nearest them, in their room first), off
// four times in five; a flip she makes stays until a player flips it back. Every peer lands it (kFxSwitch).
void ActLight(int night) {
    if (!LS::EnsureSwitchResolved() || !LS::EnsureResolved()) return;
    ListSwitches(NowMs());
    if (g_switches.empty()) return;
    Target t{};
    if (!PickPrey(t)) return;
    const bool wantOn = Rand(0.f, 1.f) >= 0.9f;
    struct C { void* sw; void* root; float d; };
    std::vector<C> cs;
    for (auto& [sw, idx] : g_switches) {
        if (!R::IsLiveByIndex(sw, idx)) continue;
        void* root = LS::SwitchRoot(sw);
        bool gate = false, on = false;
        if (!root || !LS::TryReadBreaker(root, gate) || !gate) continue;   // its breaker is off: a press moves nothing
        if (!LS::TryReadActive(root, on) || on == wantOn) continue;        // already the way she wants it
        cs.push_back({sw, root, Dist3D(PlaceOf(sw), t.at)});
    }
    if (cs.empty()) return;
    std::sort(cs.begin(), cs.end(), [](const C& a, const C& b) { return a.d < b.d; });
    size_t pool = 0;
    while (pool < cs.size() && cs[pool].d < 1200.f) ++pool;   // the room they are in
    if (pool == 0) pool = std::min<size_t>(cs.size(), 2);     // else the nearest
    const C& c = cs[RandInt(static_cast<int>(pool))];
    bool was = !wantOn, now = !wantOn;
    LS::TryReadActive(c.root, was);
    LS::CallUse(c.sw);
    LS::TryReadActive(c.root, now);
    if (now != wantOn) {
        LS::ApplyGroupState(c.root, wantOn);
        LS::TryReadActive(c.root, now);
    }
    if (now == was) return;
    if (!now) g_dark.push_back({c.sw, R::InternalIndexOf(c.sw), c.root});
    HostFx(kFxSwitch, PlaceOf(c.sw), now ? 1 : 0);
    UE_LOGI("ls_entity: night %d -- she turns the lights %s near slot %d (%.0f cm away)", night, now ? "ON" : "OFF",
            t.slot, static_cast<double>(c.d));
    HoldSound(700);   // the switch's own click
    if (was && !now && Rand(0.f, 1.f) < 0.45f + 0.08f * static_cast<float>(night) &&
        !Apparition(c.sw, c.root, night))
        UE_LOGI("ls_entity: night %d -- no spot for her in that dark room (or she is already out)", night);
}
// Test aid (Kam 12-13 "launch with all lights on the base"): VOTVCOOP_LS_LIGHTS_ON=1 turns every base light on once,
// a few seconds after a world loads, on the host (every peer lands it through kFxSwitch).
bool g_allOnDone = false;
void TestAllLightsOn(int64_t now) {
    if (g_allOnDone || now - g_worldInAt < 8000) return;
    char* v = nullptr;
    size_t n = 0;
    const bool want = _dupenv_s(&v, &n, "VOTVCOOP_LS_LIGHTS_ON") == 0 && v && v[0] == '1';
    std::free(v);
    if (!want || !VOTVCOOP_DEV_SSJ_BUTTON) { g_allOnDone = true; return; }
    if (!LS::EnsureSwitchResolved() || !LS::EnsureResolved()) return;
    g_switchesAt = 0;
    ListSwitches(now);
    if (g_switches.empty()) return;
    g_allOnDone = true;
    int turned = 0;
    for (auto& [sw, idx] : g_switches) {
        if (!R::IsLiveByIndex(sw, idx)) continue;
        void* root = LS::SwitchRoot(sw);
        bool on = true;
        if (!root || !LS::TryReadActive(root, on) || on) continue;
        LS::CallUse(sw);
        if (LS::TryReadActive(root, on) && !on) LS::ApplyGroupState(root, true);
        HostFx(kFxSwitch, PlaceOf(sw), 1);
        ++turned;
    }
    UE_LOGI("ls_entity: VOTVCOOP_LS_LIGHTS_ON -- %d base lights turned on (of %d switches)", turned,
            static_cast<int>(g_switches.size()));
}
bool PickPrey(Target& t) {
    if (InHerDark(t)) return true;   // whoever is in a room she darkened
    if (Rand(0.f, 1.f) < 0.75f && VictimTarget(t) && NearBase(t.at)) return true;   // the one she is bullying
    // Kam 12-13: "ONLY harasses ... when people are in the base; out of the base she won't follow them".
    return SomeoneInBase(t);
}
// A point just behind a player (their back, 0.8-1.6 m, +-40 degrees), else beside them; head height.
Pt BehindPlayer(const Target& t) {
    ue_wrap::FRotator r{};
    float yaw = Rand(0.f, 360.f);
    if (E::TryGetActorRotation(t.body, r)) yaw = r.Yaw + 180.f + Rand(-40.f, 40.f);
    const float a = yaw * 3.14159265f / 180.f, d = Rand(80.f, 160.f);
    return {t.at.x + d * std::cos(a), t.at.y + d * std::sin(a), t.at.z + 60.f};
}
// Kam 12-13: "Every time a scream is played she should appear nearby and stalk, behind, or around", her opacity by
// the night (OpacityFor). She stands 5-9 m off (behind them most often), screams from there and creeps after them.
bool StalkSpot(const Target& t, Pt& out) {
    ue_wrap::FRotator r{};
    float base = Rand(0.f, 360.f);
    const bool behind = Rand(0.f, 1.f) < 0.65f && E::TryGetActorRotation(t.body, r);
    if (behind) base = r.Yaw + 180.f;
    for (int i = 0; i < 12; ++i) {
        const float a = (base + (behind ? Rand(-50.f, 50.f) : Rand(0.f, 360.f))) * 3.14159265f / 180.f;
        const float k = static_cast<float>(std::clamp(g_curNight, 1, 7) - 1) / 6.f;   // 0 night 1 .. 1 night 7
        const float d = Rand(500.f - 250.f * k, 900.f - 450.f * k);                     // 5-9 m .. 2.5-4.5 m
        Pt nav{};
        if (!OnNav({t.at.x + d * std::cos(a), t.at.y + d * std::sin(a), t.at.z}, nav, 200.f)) continue;
        if (!Clear({nav.x, nav.y, nav.z + 120.f}, {t.at.x, t.at.y, t.at.z + 60.f})) continue;   // in their line of sight
        out = nav;
        return true;
    }
    return false;
}
void ActScream(int night) {
    Target t{};
    if (!PickPrey(t)) return;
    Pt at = AroundPlayer(t, 600.f, 1400.f);
    Pt spot{};
    const bool shows = !g_c.active && !OtherStoryOn() && StalkSpot(t, spot);
    if (shows) {
        StartManifest(kMfApparition, spot, OpacityFor(night), kClipScream, "with her scream");
        g_m.endAt = NowMs() + static_cast<int64_t>(Rand(7000.f, 13000.f));
        g_m.nextScream = NowMs() + 60000;   // one scream: this one
        g_m.stalk = true;
        at = {spot.x, spot.y, spot.z + kChestCm - 150.f};
    }
    HostFx(kFxScream, {at.x, at.y, at.z + 150.f}, static_cast<uint8_t>(RandInt(16)), static_cast<uint8_t>(55 + 8 * night));
    UE_LOGI("ls_entity: night %d -- a scream%s", night, shows ? ", and she shows herself near them" : "");
}
// Her whispers and breath (Kam: "random sounds she will play to harass you"): close to a player, most often just
// behind them.
void ActWhisper(int night, bool breath) {
    Target t{};
    if (!PickPrey(t)) return;
    const Pt at = Rand(0.f, 1.f) < 0.7f ? BehindPlayer(t) : AroundPlayer(t, 200.f, 500.f);
    const int gain = breath ? 55 + 5 * night : 70 + 5 * night;
    HostFx(breath ? kFxBreath : kFxWhisper, at, static_cast<uint8_t>(RandInt(64)), static_cast<uint8_t>(gain));
    UE_LOGI("ls_entity: night %d -- %s by slot %d", night, breath ? "her breath" : "a whisper", t.slot);
}
// miku_beam's RadialForceActor push (pawns left alone), here.
void RadialPush(const Pt& at, float radius, float strength) {
    static void* s_cls = nullptr;
    static void* s_fire = nullptr;
    static void* s_remove = nullptr;
    static int32_t s_comp = -2, s_radius = -1, s_strength = -1;
    if (s_comp == -2) {
        s_cls = R::FindClass(L"RadialForceActor");
        void* comp = R::FindClass(L"RadialForceComponent");
        s_comp = s_cls ? R::FindPropertyOffset(s_cls, L"ForceComponent") : -1;
        if (comp) {
            s_radius = R::FindPropertyOffset(comp, L"Radius");
            s_strength = R::FindPropertyOffset(comp, L"ImpulseStrength");
            s_fire = R::FindFunction(comp, L"FireImpulse");
            s_remove = R::FindFunction(comp, L"RemoveObjectTypeToAffect");
        }
    }
    if (!s_cls || s_comp < 0 || s_radius < 0 || s_strength < 0 || !s_fire) return;
    void* a = E::SpawnActor(s_cls, V(at));
    if (!a) return;
    void* comp = *reinterpret_cast<void**>(static_cast<uint8_t*>(a) + s_comp);
    if (comp && R::IsLive(comp)) {
        *reinterpret_cast<float*>(static_cast<uint8_t*>(comp) + s_radius) = radius;
        *reinterpret_cast<float*>(static_cast<uint8_t*>(comp) + s_strength) = strength;
        if (s_remove) {
            ue_wrap::ParamFrame f2(s_remove);
            if (f2.valid()) {
                f2.Set<uint8_t>(L"ObjectType", 2);   // Pawn
                ue_wrap::Call(comp, f2);
            }
        }
        ue_wrap::ParamFrame fi(s_fire);
        if (fi.valid()) ue_wrap::Call(comp, fi);
    }
    E::DestroyActor(a);
}
// A game sound with nothing behind it (Kam: "anything to make the player paranoid"): a door, a switch's click, a
// knock, the fridge, something dropped, a noise -- in the next room (3-9 m off) or just behind a player; or footsteps
// walking up behind them and stopping.
void ActPhantom(int night) {
    Target t{};
    if (!PickPrey(t)) return;
    const float r = Rand(0.f, 1.f);
    if (r < 0.35f) {
        ue_wrap::FRotator rot{};
        float back = Rand(0.f, 360.f);
        if (E::TryGetActorRotation(t.body, rot)) back = rot.Yaw + 180.f + Rand(-50.f, 50.f);
        const float a = back * 3.14159265f / 180.f, d = Rand(120.f, 220.f);
        const Pt stop{t.at.x + d * std::cos(a), t.at.y + d * std::sin(a), t.at.z + 60.f};
        const float from = std::fmod(back + 360.f, 360.f);
        HostFx(kFxSteps, stop, static_cast<uint8_t>(4 + RandInt(3 + night)), static_cast<uint8_t>(from / 2.f));
        UE_LOGI("ls_entity: night %d -- phantom footsteps walk up behind slot %d", night, t.slot);
        return;
    }
    static const int kPool[] = {0, 1, 2, 3, 4, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    const int i = kPool[RandInt(static_cast<int>(sizeof(kPool) / sizeof(kPool[0])))];
    const Pt at = r < 0.6f ? BehindPlayer(t) : AroundPlayer(t, 300.f, 900.f);
    HostFx(kFxPhantom, {at.x, at.y, at.z + (r < 0.6f ? 0.f : 100.f)}, static_cast<uint8_t>(i), 100);
    UE_LOGI("ls_entity: night %d -- a phantom sound (%d) near slot %d", night, i, t.slot);
}
void ActPush(int night) {
    Target t{};
    if (!SomeoneInBase(t)) return;
    const Pt at = AroundPlayer(t, 300.f, 700.f);
    RadialPush({at.x, at.y, at.z + 40.f}, 260.f, 350.f + 90.f * static_cast<float>(night));
    HoldSound(1800);   // things falling
    UE_LOGI("ls_entity: night %d -- she pushes things over near slot %d", night, t.slot);
}
void ActDoor(int night) {
    Target t{};
    if (!SomeoneInBase(t)) return;
    std::vector<void*> shut;
    for (void* d : R::FindObjectsByClass(L"door_C")) {
        if (!d || !R::IsLive(d)) continue;
        bool open = true;
        if (Dist3D(PlaceOf(d), t.at) < 2500.f && ue_wrap::door::TryReadOpenIntent(d, open) && !open) shut.push_back(d);
    }
    if (shut.empty()) return;
    void* d = shut[RandInt(static_cast<int>(shut.size()))];
    const bool ok = ue_wrap::door::CallDoorOpen(d, /*bypass*/ false);   // keycards and locks hold: a locked door stays shut
    UE_LOGI("ls_entity: night %d -- she opens a door %d", night, ok ? 1 : 0);
    if (ok) HoldSound(1800);
}
void ActPc(int night) {
    ue_wrap::laptop::PowerState ps;
    if (!ue_wrap::laptop::ReadPower(ps) || !ps.isOpened || ps.anim) return;
    ue_wrap::console_desk::Scalars ds;
    ue_wrap::comp_pane::CompScalars cs;
    if ((ue_wrap::console_desk::ReadScalars(ds) && ds.dlDownloading != 0.f) ||
        (ue_wrap::comp_pane::ReadCompScalars(cs) && cs.decodeActive)) {
        UE_LOGI("ls_entity: night %d -- a signal is downloading or decoding: she leaves the computer be", night);
        return;
    }
    if (!ue_wrap::laptop::CallPowerToggle()) return;
    const Pt at = PlaceOf(ue_wrap::laptop::Instance());
    HostFx(kFxPc, at, static_cast<uint8_t>(RandInt(16)));
    UE_LOGI("ls_entity: night %d -- she turns the computer off", night);
}
int ActType(int what) { return what == 6 ? 2 : what; }   // a whisper near or behind is one kind
// One act, never a kind already in `used` (a bit per ActType); the act done, or -1 when nothing happened.
int HostAct(int night, uint32_t used) {
    g_curNight = night;
    struct W { int what; float w; };
    const float n = static_cast<float>(night);
    // Early nights mostly phantom sounds (subtle); screams and whispers grow with the night.
    const W ws[] = {{0, 5.f + 0.8f * n},   // Kam 12-13: lights out far more often
                     {1, 0.3f + 0.6f * n}, {2, 0.8f + 0.3f * n}, {3, night >= 2 ? 0.5f * n : 0.f},
                    {4, night >= 2 ? 0.4f * n : 0.f}, {5, night >= 3 ? 0.35f * n : (g_testEnv == 1 ? 1.5f : 0.f)}, {6, 0.5f + 0.6f * n},
                    {7, std::max(1.5f, 9.f - 1.1f * n)}};
    float sum = 0.f;
    for (const W& w : ws) sum += (used >> ActType(w.what)) & 1u ? 0.f : w.w;
    if (sum <= 0.f) return -1;
    float r = Rand(0.f, sum);
    int what = -1;
    for (const W& w : ws) {
        const float ww = (used >> ActType(w.what)) & 1u ? 0.f : w.w;
        if (ww <= 0.f) continue;
        what = w.what;
        if (r < ww) break;
        r -= ww;
    }
    if (what < 0) return -1;
    g_actDid = false;
    g_dbg.last = static_cast<uint8_t>(1 + what);
    g_dbg.lastAt = NowMs();
    switch (what) {
    case 0: ActLight(night); break;
    case 1: ActScream(night); break;
    case 2: ActWhisper(night, true); break;
    case 3: ActPush(night); break;
    case 4: ActDoor(night); break;
    case 5: ActPc(night); break;
    case 6: ActWhisper(night, false); break;
    default: ActPhantom(night); break;
    }
    return g_actDid ? what : -1;
}

// ---- HOST: the night-7 attack ----
void AllLightsOff(const char* why) {
    if (!LS::EnsureSwitchResolved() || !LS::EnsureResolved()) return;
    g_switchesAt = 0;
    ListSwitches(NowMs());
    int off = 0;
    for (auto& [sw, idx] : g_switches) {
        if (!R::IsLiveByIndex(sw, idx)) continue;
        void* root = LS::SwitchRoot(sw);
        bool on = false;
        if (!root || !LS::TryReadActive(root, on) || !on) continue;
        LS::CallUse(sw);
        if (LS::TryReadActive(root, on) && on) LS::ApplyGroupState(root, false);
        HostFx(kFxSwitch, PlaceOf(sw), 0);
        ++off;
    }
    UE_LOGI("ls_entity: every base light off (%s) -- %d switches", why, off);
}
bool StartAttack(int nightIdx) {
    Target t{};
    if (!SomeoneInBase(t)) return false;
    // she climbs out of her hole by her box: no box in this world yet (a fresh test world places it ~20 s in), no attack
    if (!BoxLive() || NowMs() - g_worldInAt < 30000) return false;   // she only strikes inside the base: she waits for them to come home
    // Kam 12-13: "don't blow out the fuses, just shut all lights off" -- every base light switch off (the game's own
    // use(), so it syncs and a player can turn one back on), and the room she is in flickers (TickFlicker).
    AllLightsOff("her attack");
    HostFx(kFxDay7Start, kBaseCentre);
    HostFx(kFxDoors, kBaseCentre, 1);   // Kam: the base doors LOCK so nobody can escape
    // Kam: "she comes from her hole in the basement" -- her box behind the fake wall (or where it stood)
    Pt at = BoxLive() ? PlaceOf(g_box) : g_s.box ? g_s.boxAt : g_s.boxAt0;
    if (Dist3D(at, Pt{}) < 1.f) at = AroundPlayer(t, 1500.f, 2200.f);
    StartManifest(kMfAttack, at, 1.f, kClipScream, "night 7 -- the attack");
    g_m.prey = t.slot;
    g_m.chaseAt = NowMs() + kChaseScreamMs;
    const int ms = HV::WorldClipMs(kClipName, HV::Event::Day7Start, 0);
    g_m.nextTake = NowMs() + (ms > 0 ? ms : 6000);
    g_s.lastAttack = nightIdx;
    StoreState();
    return true;
}
void NextChaseTake(int64_t now) {
    int n = HV::WorldClipCount(kClipName, HV::Event::Day7);
    uint8_t fallback = 0;
    if (n <= 0) {
        n = HV::WorldClipCount(kClipName, HV::Event::Scream);
        fallback = 1;
    }
    if (n <= 0) { g_m.nextTake = now + 1000; return; }
    int pick = RandInt(n);
    if (n > 1 && pick == g_m.lastTake) pick = (pick + 1 + RandInt(n - 1)) % n;   // never the same take twice running
    g_m.lastTake = pick;
    const int ms = HV::WorldClipMs(kClipName, fallback ? HV::Event::Scream : HV::Event::Day7, pick);
    g_m.nextTake = now + (ms > 0 ? ms : 1500);
    HostFx(kFxChase, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}, static_cast<uint8_t>(pick), fallback);
}
void TickChase(int64_t now, int64_t dtMs) {
    if (g_m.fading || g_m.caught) return;
    if (now >= g_m.nextTake) NextChaseTake(now);
    if (now < g_m.chaseAt) return;
    // the prey: the one she started on while alive, else the nearest
    Target prey{};
    bool have = false;
    for (const Target& t : LivePlayers())
        if (t.slot == g_m.prey) { prey = t; have = true; }
    if (!have && Nearest(g_c.pos, prey)) { g_m.prey = prey.slot; have = true; }
    if (!have) { StartFade("nobody left to chase"); return; }
    if (!NearBase(prey.at)) {   // they got out of the base: she does not follow
        HostFx(kFxChaseStop, g_c.pos);
        StartFade("her prey left the base");
        return;
    }
    g_c.clip = g_clips[kClipCrawl] ? kClipCrawl : kClipRun;
    if (Dist2D(g_c.pos, prey.at) < kCatchCm && std::fabs(g_c.pos.z - prey.at.z) < 200.f) {
        g_m.caught = true;
        HostFx(kFxChaseStop, g_c.pos);
        HostFx(kFxDoors, kBaseCentre, 0);   // Kam: "doors of course unlock when she gets someone"
        HostFx(kFxScream, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}, static_cast<uint8_t>(RandInt(16)), 120);
        HostFx(kFxPassOut, prey.at, 0, static_cast<uint8_t>(prey.slot));
        g_c.clip = kClipScream;
        UE_LOGI("ls_entity: she caught slot %d -- the attack is over", prey.slot);
        StartFade("she got them");
        return;
    }
    // Stuck (a locked door, no route, a ledge): after 6 s without getting 1 m nearer she is gone from there and stands
    // up again 10-14 m from her prey on the NavMesh, out of their sight when it can be (the Roach's door camping).
    const float dPrey = Dist3D(g_c.pos, prey.at);
    if (g_m.progressMs == 0 || dPrey < g_m.bestDist - 100.f) { g_m.bestDist = dPrey; g_m.progressMs = now; }
    if (now - g_m.progressMs > 6000) {
        if (++g_m.relocations > 6) { StartFade("she could not reach anyone"); return; }
        Pt spot = g_c.pos;
        for (int i = 0; i < 12; ++i) {
            Pt p = AroundPlayerAt(prey.at, 1000.f, 1400.f);
            if (Clear({p.x, p.y, p.z + 150.f}, {prey.at.x, prey.at.y, prey.at.z + 150.f}) && i < 8) continue;   // unseen first
            spot = p;
            break;
        }
        g_c.pos = OnFloor(spot);
        g_m.path.clear();
        g_m.pathAt = 0;
        g_m.progressMs = now;
        g_m.bestDist = Dist3D(g_c.pos, prey.at);
        UE_LOGI("ls_entity: the chase was stuck -- she stands up again at (%.0f, %.0f, %.0f), %.0f cm from slot %d",
                g_c.pos.x, g_c.pos.y, g_c.pos.z, g_m.bestDist, prey.slot);
        return;
    }
    // along the NavMesh, re-pathed twice a second; with no route she waits (the watchdog above moves her), never
    // through a wall
    void* ctx = Ctx();
    if (ctx && now - g_m.pathAt > 500) {
        g_m.pathAt = now;
        g_m.path.clear();
        g_m.pathIdx = 1;
        std::vector<ue_wrap::FVector> pts;
        const ue_wrap::FVector ext{150.f, 150.f, 300.f};
        ue_wrap::FVector a = V(g_c.pos), b = V(prey.at);
        bool ok = E::FindNavPath(ctx, a, b, pts);
        if (!ok && (E::ProjectToNav(ctx, V(g_c.pos), ext, &a) | E::ProjectToNav(ctx, V(prey.at), ext, &b)))
            ok = E::FindNavPath(ctx, a, b, pts);
        if (ok && pts.size() >= 2) g_m.path = std::move(pts);
    }
    if (g_m.path.size() < 2 && Dist3D(g_c.pos, prey.at) > 300.f) { g_c.clip = kClipStare; return; }
    // a closed door just ahead: the game's own open (its locks hold); she waits at a locked one
    static int64_t s_doorScan = 0;
    if (now - s_doorScan > 200) {
        s_doorScan = now;
        g_m.doorWait = nullptr;
        for (void* dr : R::FindObjectsByClass(L"door_C")) {
            if (!dr || !R::IsLive(dr)) continue;
            const Pt dp = PlaceOf(dr);
            if (Dist2D(dp, g_c.pos) > 160.f || std::fabs(dp.z - g_c.pos.z) > 250.f) continue;
            bool open = true;
            if (!ue_wrap::door::TryReadOpenIntent(dr, open) || open) continue;
            // only a door on her way: in front of her within 70 degrees
            const float toDoor = YawTo(g_c.pos, dp), dyaw = std::fabs(std::fmod(toDoor - g_c.yaw + 540.f, 360.f) - 180.f);
            if (dyaw > 70.f) continue;
            ue_wrap::door::CallDoorOpen(dr, /*bypass*/ false);
            g_m.doorWait = dr;
            break;
        }
    }
    if (g_m.doorWait) {
        bool open = false;
        if (R::IsLive(g_m.doorWait) && ue_wrap::door::TryReadOpenIntent(g_m.doorWait, open) && !open) {
            g_c.clip = kClipStare;   // at the door, waiting
            return;
        }
    }
    Pt goal = prey.at;
    while (g_m.pathIdx < g_m.path.size()) {
        const auto& q = g_m.path[g_m.pathIdx];
        if (Dist2D(g_c.pos, {q.X, q.Y, q.Z}) > 40.f) { goal = {q.X, q.Y, q.Z}; break; }
        ++g_m.pathIdx;
    }
    const float dx = goal.x - g_c.pos.x, dy = goal.y - g_c.pos.y, dz = goal.z - g_c.pos.z;
    const float d = std::max(1.f, std::sqrt(dx * dx + dy * dy));
    const float step = std::min(d, kChaseSpeed * static_cast<float>(dtMs) / 1000.f);
    g_c.pos.x += dx / d * step;
    g_c.pos.y += dy / d * step;
    g_c.pos.z += std::clamp(dz, -step, step);
    g_c.yaw = YawTo(g_c.pos, goal);
}

// ---- HOST: light on her ----
void TickLight(int64_t now, int64_t dtMs) {
    if (!g_c.active || g_m.fading || g_m.kind == kMfNone) return;
    bool lit = now - g_m.litLocalAt < kLitHoldMs;
    for (int64_t at : g_m.litAt) lit = lit || now - at < kLitHoldMs;
    if (g_m.kind == kMfApparition && g_m.root && R::IsLiveByIndex(g_m.root, g_m.rootIdx)) {
        bool on = false;
        if (LS::TryReadActive(g_m.root, on) && on) lit = true;   // her room's light is back on
    }
    g_m.litMs = lit ? g_m.litMs + dtMs : 0;
    if (g_m.litMs >= kLightVanishMs) {
        HostFx(kFxScream, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}, static_cast<uint8_t>(RandInt(16)), 70);
        Target lt{};
        if (Nearest(g_c.pos, lt)) AddHate(lt.slot, 1.f, "put a light on her");
        StartFade("light on her for 5 s");
    }
}

void HostManifest(int64_t now, int64_t dtMs) {
    if (!g_c.active) return;
    if (g_m.fading) {
        const float k = 1.f - std::clamp(static_cast<float>(now - g_m.fadeAt) / static_cast<float>(kFadeMs), 0.f, 1.f);
        g_c.opacity = g_c.wantOpacity = g_m.opacity * k;
        if (k <= 0.f) {
            if (g_m.kind == kMfReveal) { g_s.revealed = true; StoreState(); }
            FinishManifest();
        }
        return;
    }
    if (!std::isfinite(g_c.pos.x) || !std::isfinite(g_c.pos.y) || !std::isfinite(g_c.pos.z) ||
        std::fabs(g_c.pos.x) > 1e6f || std::fabs(g_c.pos.y) > 1e6f || std::fabs(g_c.pos.z) > 1e6f) {
        UE_LOGW("ls_entity: her pose is lost -- she ends here");
        FinishManifest();
        return;
    }
    Target t{};
    float near = 1e30f;
    Nearest(g_c.pos, t, &near);
    if (g_m.kind != kMfAttack) {
        // she stares at the nearest player and vanishes when one comes close
        if (near < 1e29f) {
            const float want = YawTo(g_c.pos, t.at);
            const float dy = std::fmod(want - g_c.yaw + 540.f, 360.f) - 180.f;
            g_c.yaw += dy * std::min(1.f, static_cast<float>(dtMs) / 400.f);
        }
        if (near < VanishCm()) {
            AddHate(t.slot, 1.f, "walked up to her");
            if (g_m.stalk && g_curNight >= 5 && Rand(0.f, 1.f) < 0.25f + 0.15f * static_cast<float>(g_curNight - 5)) {
                // Kam 12-13: "for nights she gets really close let her push you down and vanish to harass"
                HostFx(kFxScream, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}, static_cast<uint8_t>(RandInt(16)), 110);
                HostFx(kFxPassOut, t.at, 1, static_cast<uint8_t>(t.slot));
                UE_LOGI("ls_entity: night %d -- she shoves slot %d down and vanishes", g_curNight, t.slot);
                StartFade("she shoved them down");
                return;
            }
            StartFade("a player came near");
            return;
        }
    }
    switch (g_m.kind) {
    case kMfReveal:
        if (PowerBack() && now - g_m.startAt > 3000) StartFade("the power is back on");
        else if (now - g_m.startAt > kRevealCapMs) StartFade("nobody came to her crate");
        break;
    case kMfApparition:
        if (g_m.stalk && near < 1e29f && near > (g_curNight >= 5 ? 60.f : VanishCm() + 60.f) && now - g_m.startAt > 1500 &&
            Clear({g_c.pos.x, g_c.pos.y, g_c.pos.z + 120.f}, {t.at.x, t.at.y, t.at.z + 60.f})) {
            const float dx = t.at.x - g_c.pos.x, dy = t.at.y - g_c.pos.y;
            const float d = std::max(1.f, std::sqrt(dx * dx + dy * dy));
            const float creep = 40.f + 15.f * static_cast<float>(std::clamp(g_curNight, 1, 7) - 1);   // 40 .. 130 cm/s
            const float step = std::min(d, creep * static_cast<float>(dtMs) / 1000.f);
            g_c.pos.x += dx / d * step;
            g_c.pos.y += dy / d * step;
            g_c.clip = kClipWalk;
        } else if (g_m.stalk && now - g_m.startAt > 1500) {
            g_c.clip = kClipStare;
        }
        if (now >= g_m.endAt) StartFade(g_m.stalk ? "her stalk is over" : "her time in the room is up");
        else if (now >= g_m.nextScream) {
            g_m.nextScream = now + static_cast<int64_t>(Rand(9000.f, 20000.f));
            if (Rand(0.f, 1.f) < 0.5f) {
                HostFx(kFxScream, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}, static_cast<uint8_t>(RandInt(16)), 90);
                g_c.clip = kClipScream;
            } else {
                g_c.clip = kClipStare;
            }
        }
        break;
    case kMfAttack:
        TickChase(now, dtMs);
        if (now - g_m.startAt > kChaseCapMs) StartFade("the chase ran too long");
        break;
    default: break;
    }
    TickLight(now, dtMs);
}

// The host's clock for her: the crate, the env tests, the nights, the attack.
int64_t g_nextState = 0;
void HostClock(int64_t now) {
    if (!g_worldIn || now - g_worldInAt < 15000) return;
    if (!g_saveRead) LoadState();
    if (!g_s.lockedDoors.empty() && g_locked.empty() && !g_c.active) {   // a save made during her lock: undo it
        std::map<std::wstring, std::pair<bool, bool>> want;   // key -> (active, jammed) before her lock
        for (const std::string& e : Split(g_s.lockedDoors, '|')) {
            const auto f = Split(e, ':');
            if (f.size() >= 2) want[coop::text::FromUtf8Lossy(f[0].c_str())] = {f[1] == "1", f.size() >= 3 && f[2] == "1"};
        }
        int n = 0;
        if (ue_wrap::door::EnsureResolved())
            for (const wchar_t* cls : {L"door_C", L"door_scaled_C", L"door_pryable_C"})
                for (void* dr : R::FindObjectsByClass(cls)) {
                    if (!dr || !R::IsLive(dr)) continue;
                    const auto it = want.find(ue_wrap::door::GetKeyString(dr));
                    if (it == want.end()) continue;
                    ue_wrap::door::WriteActive(dr, it->second.first);
                    DoorJam(dr, nullptr, &it->second.second);
                    ++n;
                }
        UE_LOGI("ls_entity: this save was made while her lock held -- %d of %zu doors given their power back", n, want.size());
        g_s.lockedDoors.clear();
        StoreState();
    }
    ReadEnv();
    int hour = -1;
    const int day = ReadDay(&hour);
    if (!g_nightEnvApplied) {
        g_nightEnvApplied = true;
        if (g_testEnv == 1 && day >= 0 && hour >= 0) {   // a stored cycle in days becomes one in hours (test only)
            const int at = day * 24 + hour;
            if (g_s.cycleStart > -1000 && g_s.cycleStart <= day) g_s.cycleStart = std::min(g_s.cycleStart * 24 + kNightFrom, at);
            if (g_s.lastAttack > -1000 && g_s.lastAttack <= day) g_s.lastAttack = g_s.lastAttack * 24 + kNightFrom;
        }
        if (g_nightEnv > 0 && !g_s.cured && day >= 0) {
            g_s.cycleStart = (g_testEnv == 1 ? day * 24 + std::max(hour, 0) : day) - g_nightEnv + 1;
            g_s.armed = true;
            g_s.lastAttack = -1000;
            UE_LOGI("ls_entity: VOTVCOOP_LS_NIGHT -- her night %d starts now (day %d)", g_nightEnv, day);
        }
    }
    TestAllLightsOn(now);
    if (!g_s.box && !g_s.cured && day >= 0 &&
        (day >= kBoxDay || (g_testEnv == 1 && now - g_worldInAt >= kTestAfterMs))) {
        if (now >= g_nextState) {
            g_nextState = now + 30000;
            PlaceBox(day >= kBoxDay ? "day 10" : "VOTVCOOP_LS_TEST", true);
        }
    }
    if (g_s.box) PollBox(now);
    TickSeq(now);
    if (g_s.cured) return;
    const int idx = NightIndex(day, hour);
    const int night = NightNumber(idx);
    if (night <= 0 || g_c.active || g_seq != kSeqNone || OtherStoryOn()) return;   // another visitor out: she waits
    if (idx != g_actNight) {   // a new night: her first act comes soon
        g_actNight = idx;
        g_nextAct = now + static_cast<int64_t>(Rand(20000.f, 45000.f));
        UE_LOGI("ls_entity: night %d of her cycle begins (opacity %.2f)", night, OpacityFor(night));
    }
    // night 7: the attack, once a cycle, late in the night (any hour under VOTVCOOP_LS_NIGHT)
    if (night >= kNights && g_s.lastAttack < g_s.cycleStart && !OtherStoryOn()) {
        const bool late = g_nightEnv > 0 || g_testEnv == 1 || hour >= 22 || hour < 4;
        static int64_t s_roll = 0;
        if (late && now >= s_roll) {
            s_roll = now + 30000;
            if (g_testEnv == 1 || (g_nightEnv > 0 ? now - g_worldInAt > 45000 : Rand(0.f, 1.f) < 0.2f)) {
                if (!StartAttack(idx)) return;   // nobody in the base: she tries again in 30 s
                g_s.cycleStart = idx + 1;   // a week without an attack: night 1 again tomorrow
                StoreState();
                return;
            }
        }
    }
    // Kam 12-13: a burst of 3 different acts, each after the last one's sound ended + 1-4 s, never two sounds at once;
    // between bursts ~120 s on night 1, ~45 s on night 4, ~15 s on night 7 (+-35%, a third of that under the test).
    if (now < g_nextAct || now < g_busyUntil) return;
    { Target in{}; if (!SomeoneInBase(in)) { g_nextAct = now + 5000; return; } }   // nobody home: she waits
    if (g_burstLeft <= 0) { g_burstLeft = 3; g_burstUsed = 0; g_burstTries = 0; PickVictim(); }
    const int what = HostAct(night, g_burstUsed);
    if (what >= 0) {
        g_burstUsed |= 1u << ActType(what);
        --g_burstLeft;
    } else if (++g_burstTries >= 10) {
        g_burstLeft = 0;   // nothing more she can do now
    } else {
        g_nextAct = now + 300;   // that act found nothing: another kind at once
        return;
    }
    const int64_t after = std::max(now, g_busyUntil);
    Target dk{};
    const bool dark = InHerDark(dk);   // someone is in a room she darkened: she is quicker there
    if (g_burstLeft > 0) {
        g_nextAct = after + static_cast<int64_t>(dark ? Rand(500.f, 1500.f) : Rand(1000.f, 4000.f));
        return;
    }
    const float f = static_cast<float>(night - 1) / (kNights - 1);
    const float gap = static_cast<float>(kActEveryMs) * std::pow(static_cast<float>(kActEvery7Ms) / kActEveryMs, f);
    g_nextAct = after + static_cast<int64_t>(gap * Rand(0.65f, 1.35f) * (g_testEnv == 1 ? (1.f / 3.f) : 1.f) *
                                             (dark ? 0.35f : 1.f));
    if (dark) UE_LOGI("ls_entity: night %d -- slot %d is in a room she darkened: her next burst comes sooner", night, dk.slot);
}

// ---- every peer: its own player's flashlight on her ----
int64_t g_litSentAt = 0;
const wchar_t* const kFlashClasses[] = {L"prop_equipment_flashlight_C", L"prop_equipment_flashlight_b_C",
                                        L"prop_equipment_flashlight_c_C"};
// This player's own worn flashlight (the three flashlight classes only) loses `amount` of its 0..100 charge, never
// below 0; an unreadable charge is left alone.
void DrainFlashlight(float amount) {
    for (const wchar_t* cls : kFlashClasses) {
        std::wstring v;
        if (!ue_wrap::inventory::ReadWornItemProperty(cls, L"battery", v)) continue;
        wchar_t* end = nullptr;
        const float was = std::wcstof(v.c_str(), &end);
        if (end == v.c_str() || !std::isfinite(was)) return;
        if (was <= 0.f) return;
        const float now = std::max(0.f, was - amount);
        wchar_t buf[32];
        std::swprintf(buf, 32, L"%.3f", static_cast<double>(now));
        ue_wrap::inventory::WriteWornItemProperty(cls, L"battery", buf);
        return;
    }
}
void TickLocalFlashlight(int64_t now, int64_t dtMs, bool host) {
    if (!g_c.active || g_c.opacity < 0.05f) return;
    void* me = Ctx();
    if (!me) return;
    E::MainPlayerFlashlightState fl{};
    if (!E::ReadMainPlayerFlashlightState(me, fl) || !fl.flashlight || !fl.equippedFlashlight) return;
    const ue_wrap::FVector cam = E::GetCameraLocation();
    const ue_wrap::FRotator rot = E::GetCameraRotation();
    const float p = rot.Pitch * 3.14159265f / 180.f, y = rot.Yaw * 3.14159265f / 180.f;
    const float fx = std::cos(p) * std::cos(y), fy = std::cos(p) * std::sin(y), fz = std::sin(p);
    const Pt chest{g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm};
    const float dx = chest.x - cam.X, dy = chest.y - cam.Y, dz = chest.z - cam.Z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (d > kFlashReachCm || d < 1.f) return;
    if ((dx * fx + dy * fy + dz * fz) / d < kFlashCos) return;
    if (!Clear({cam.X, cam.Y, cam.Z}, chest)) return;
    static float s_drain = 0.f;
    static int64_t s_drainAt = 0;
    s_drain += kFlashDrainPerS * static_cast<float>(dtMs) / 1000.f;
    if (now - s_drainAt >= 250) {   // the item's saved stream rewritten 4 times a second, not every frame
        s_drainAt = now;
        DrainFlashlight(s_drain);
        s_drain = 0.f;
    }
    if (host) {
        g_m.litLocalAt = now;
        return;
    }
    if (now - g_litSentAt < kLitReportMs) return;
    g_litSentAt = now;
    N::VegetaEventPayload p2{};
    p2.op = N::kVegOpLsLit;
    p2.x = chest.x;
    p2.y = chest.y;
    p2.z = chest.z;
    if (auto* s = Sess(); s && s->connected()) s->SendReliable(N::ReliableKind::VegetaEvent, &p2, sizeof(p2));
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_sellWatched) return;
    g_sellWatched = true;
    if (!SG::WatchName(kRowSellObject, kTagSell, &OnSellPre, nullptr))
        UE_LOGW("ls_entity: the sellObject watch was refused -- a sold valuable will not wake her");
    WatchBox();
}

// ---- VOTVCOOP_LS_TEST: her state on screen (every peer), the host's view sent once a second ----
constexpr const wchar_t* kDbgStates[] = {L"dormant (no box yet)", L"box placed, not robbed", L"ARMED (robbed, waits for a sale)",
                                         L"TRIGGERED (lament / blackout)", L"night", L"cooldown (between cycles)", L"CURED"};
constexpr const wchar_t* kDbgActs[] = {L"-", L"light switch", L"scream", L"whisper (near)", L"push", L"door", L"PC off",
                                       L"whisper (behind)", L"phantom sound", L"by her box", L"APPARITION", L"ATTACK",
                                       L"woke (lament)", L"power cut"};
ue_wrap::CachedObjRef g_dbgRoot;
void* g_dbgText = nullptr;
uint32_t g_dbgSerial = 0;
void TickDebug() {
    auto* s = Sess();
    const bool host = !s || !s->running() || s->role() == N::Role::Host;
    const int64_t now = NowMs();
    const bool heard = g_dbg.gotAt != 0 && now - g_dbg.gotAt < 3000;
    if (g_testEnv != 1 && !heard) {
        if (g_dbgRoot.Raw() && g_dbgRoot.Alive()) E::RemoveWidgetFromViewport(g_dbgRoot.Raw());
        g_dbgRoot.Reset();
        g_dbgText = nullptr;
        return;
    }
    if (host && g_worldIn) {
        int hour = -1;
        const int day = ReadDay(&hour);
        const int night = NightNumber(NightIndex(day, hour));
        g_dbg.state = g_s.cured ? 6 : g_seq != kSeqNone ? 3 : night > 0 ? 4 : g_s.cycleStart > -1000 ? 5 : g_s.armed ? 2
                    : g_s.box ? 1 : 0;
        g_dbg.night = static_cast<uint8_t>(std::max(night, 0));
        g_dbg.nextActMs = static_cast<uint32_t>(std::max<int64_t>(0, g_nextAct - now));
        if (s && s->connected() && now - g_dbg.sentAt >= 1000) {
            g_dbg.sentAt = now;
            N::StoryEventPayload p{};
            p.event = N::kStoryEventLs;
            p.op = N::kLsOpDbg;
            p.phase = g_dbg.state;
            p.order = g_dbg.night;
            p.clip = g_dbg.last;
            p.scene = g_c.active ? g_c.phase : 0;
            p.speaker = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(g_c.opacity * 255.f)), 0, 255));
            p.eventMs = g_dbg.nextActMs;
            Send(p);
        }
    }
    if (now - g_dbg.drawnAt < 250) return;
    g_dbg.drawnAt = now;
    if (g_dbgRoot.Raw() && !g_dbgRoot.Alive()) { g_dbgRoot.Reset(); g_dbgText = nullptr; }
    if (!g_dbgRoot.Raw()) {
        void* gi = R::FindObjectByClass(ue_wrap::profile::name::GameInstanceClass);
        if (!gi) return;
        void* root = nullptr;
        if (!E::SpawnScreenTextWidget(gi, 96, ue_wrap::FVector2D{0.f, 0.f}, ue_wrap::FVector2D{40.f, 160.f}, 0, 16,
                                      ue_wrap::FLinearColor{1.f, 0.35f, 0.35f, 1.f}, &root, &g_dbgText) ||
            !root || !g_dbgText) {
            g_dbgText = nullptr;
            return;
        }
        g_dbgRoot.Set(root);
        g_dbgSerial = g_worldSerial;
    } else if (g_dbgSerial != g_worldSerial) {   // a level load drops its Slate tree: put it back
        g_dbgSerial = g_worldSerial;
        E::RemoveWidgetFromViewport(g_dbgRoot.Raw());
        E::AddWidgetToViewport(g_dbgRoot.Raw(), 96);
    }
    const uint8_t st = std::min<uint8_t>(g_dbg.state, 6), la = std::min<uint8_t>(g_dbg.last, 13);
    wchar_t state[64];
    if (st == 4) std::swprintf(state, 64, L"NIGHT %u of 7", static_cast<unsigned>(g_dbg.night));
    else std::swprintf(state, 64, L"%ls", kDbgStates[st]);
    const wchar_t* up = !g_c.active ? L"no" : g_c.phase == kMfAttack ? L"YES - ATTACK" : g_c.phase == kMfApparition
                       ? L"YES - apparition" : L"YES - by her box";
    wchar_t buf[512];
    std::swprintf(buf, 512,
                  L"LIGHT SWITCH DEBUG (VOTVCOOP_LS_TEST: 1 in-game hour = 1 night, any hour)\n"
                  L"State: %ls\nActive now: %ls   opacity %.2f\nLast act: %ls (%lld s ago)\nNext act in: %u s%ls",
                  state, up, static_cast<double>(g_c.opacity), kDbgActs[la],
                  static_cast<long long>(g_dbg.lastAt ? (now - g_dbg.lastAt) / 1000 : 0),
                  static_cast<unsigned>(g_dbg.nextActMs / 1000), host ? L"" : (heard ? L"" : L"\n(no word from the host)"));
    E::SetWidgetText(g_dbgText, buf);
}

// Host: the level from her night (7 from 20:00, the test's any hour), up while she attacks, down once she is gone tonight.
void HostFog(int64_t now) {
    static int64_t s_sentAt = 0;
    static int s_doneNight = -100000;
    static bool s_wasUp = false;
    int hour = -1;
    const int day = ReadDay(&hour);
    const int idx = NightIndex(day, hour);
    const bool up = AttackUp();
    if (s_wasUp && !up) s_doneNight = idx;
    s_wasUp = up;
    const uint8_t level = up ? 2 : (NightNumber(idx) == kNights && idx != s_doneNight && !g_s.cured) ? 1 : 0;
    if (level == g_fog.want && (level == 0 || now - s_sentAt < 5000)) return;
    s_sentAt = now;
    FogWant(level);
    N::StoryEventPayload p{};
    p.event = N::kStoryEventLs;
    p.op = N::kLsOpFx;
    p.scene = kFxFog;
    p.order = level;
    Send(p);
}

void Tick() {
    // Her story flag: the other visitors wait while it is up (and she waits for theirs). On the host her waking counts.
    ReadEnv();
    // VOTVCOOP_LS_TEST (Kam 12-13, Buu came in his test): her flag stays up, so the other visitors never start.
    HV::SetStory("ls", g_c.active || g_seq != 0 || g_testEnv == 1);
    TickDebug();
    TickWideWish();
    TickShotWish(NowMs());
    TickSteps(NowMs());
    auto* s = Sess();
    if (!s) return;
    const int64_t now = NowMs();
    const bool host = s->role() == N::Role::Host;
    static int64_t s_last = 0;
    const int64_t dt = s_last == 0 ? 0 : std::min<int64_t>(now - s_last, 200);
    s_last = now;
    if (g_sellWatched && !g_sellSettled) {
        SG::ResolvePendingNames();
        if (SG::NameWatchSettled(kRowSellObject, kTagSell)) {
            g_sellSettled = true;
            if (SG::NameWatchLive(kRowSellObject, kTagSell)) UE_LOGI("ls_entity: the sellObject watch is live");
            else UE_LOGW("ls_entity: the sellObject watch settled dead -- a sold valuable will not wake her");
        }
    }
    if (host) {
        TrackWorld(now);
        HostClock(now);
        if (g_worldIn) HostFog(now);
        HostManifest(now, dt);
        if (g_c.active && now - g_lastPoseAt >= kPoseEveryMs) {
            g_lastPoseAt = now;
            Send(PoseNow(N::kStoryOpPose));
        }
    }
    TickDoors(now);
    if (coop::players::Registry::Get().Local()) {
        TickSanity(now, dt);   // her mark on this player's sanity, also after she goes
        if (g_getUpAt && now >= g_getUpAt) {
            g_getUpAt = 0;
            void* me = coop::players::Registry::Get().Local();
            bool rag = false, dead = false;
            if (me && R::IsLive(me) && E::ReadMainPlayerRagdollState(me, rag, dead) && rag && !dead)
                E::ForceMainPlayerGetUp(me);
        }
        TickPcScare(now);
        TickGhost(now);
        TickFlicker(now);
        TickFog(dt);
    } else {
        g_fog = Fog{};         // the cycle goes with the world
        g_san = San{};         // a world unloaded: nothing to give back
        g_locked.clear();      // its doors are gone with it
        g_leaves.clear();
        g_scare.startAt = 0;
        g_flick = Flicker{};   // its lamps too
        g_lamps.clear();
        g_ghost = Ghost{};
    }
    if (!g_c.active) return;
    static int64_t s_noLocalSince = 0;
    if (!coop::players::Registry::Get().Local()) {
        if (s_noLocalSince == 0) s_noLocalSince = now;
        if (now - s_noLocalSince > 5000) {
            s_noLocalSince = 0;
            if (host) Send(PoseNow(N::kStoryOpEnd));
            EndLocal("the world unloaded");
            g_m = Run{};
            g_seq = kSeqNone;
        }
        return;
    }
    s_noLocalSince = 0;
    if (!host && g_c.cueAt != 0 && now - g_c.cueAt > 6000) {   // the host's 10 Hz poses stopped: never left standing
        EndLocal("the host's cues stopped");
        return;
    }
    TickCopy(dt, host);
    TickLocalFlashlight(now, dt, host);
}

void OnLitRequest(const coop::net::VegetaEventPayload& p, uint8_t senderSlot) {
    if (!IsHost() || senderSlot >= coop::players::kMaxPeers || !g_c.active || g_m.kind == kMfNone) return;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    if (Dist3D({p.x, p.y, p.z}, {g_c.pos.x, g_c.pos.y, g_c.pos.z + kChestCm}) > 600.f) return;   // not where she stands
    g_m.litAt[senderSlot] = NowMs();
}

void OnCue(const coop::net::StoryEventPayload& p) {
    auto* s = Sess();
    if (!s || s->role() == N::Role::Host) return;   // the host authors her cues
    const bool placeOk = std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.yaw) &&
                         std::fabs(p.x) <= 1e7f && std::fabs(p.y) <= 1e7f && std::fabs(p.z) <= 1e7f;
    if (!placeOk) return;
    const Pt at{p.x, p.y, p.z};
    switch (p.op) {
    case N::kLsOpFx: PlayFx(p.scene, p.order, p.speaker, at); return;
    case N::kLsOpDbg:
        g_dbg.state = p.phase;
        g_dbg.night = p.order;
        if (p.clip != g_dbg.last) { g_dbg.last = p.clip; g_dbg.lastAt = NowMs(); }
        g_dbg.nextActMs = p.eventMs;
        g_dbg.gotAt = NowMs();
        return;
    case N::kStoryOpEnd: EndLocal("the host's manifestation ended"); return;
    case N::kStoryOpStart:
    case N::kStoryOpPose: break;
    default: return;
    }
    if (p.phase == kMfNone || p.clip >= kClipCount) return;
    if (!g_c.active) {
        BeginLocal(at, p.yaw, p.eventMs, p.phase);
        g_c.opacity = static_cast<float>(p.speaker) / 255.f;
    } else {
        const int64_t start = NowMs() - static_cast<int64_t>(p.eventMs);
        if (std::llabs(start - g_c.startAt) > 500) g_c.startAt = start;
    }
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
    g_c.clip = p.clip;
    g_c.wantOpacity = static_cast<float>(p.speaker) / 255.f;
}

void QueueConnectBroadcastForSlot(int slot) {
    if (!IsHost() || !g_c.active) return;
    Send(PoseNow(N::kStoryOpStart), slot);
    UE_LOGI("ls_entity: joiner slot %d told of her manifestation in progress (kind %u)", slot, static_cast<unsigned>(g_c.phase));
}

void OnDisconnect() {
    if (auto* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    EndLocal("the session ended");
    LockDoors(false, "the session ended");
    g_san = San{};
    g_m = Run{};
    g_seq = kSeqNone;
    g_session.store(nullptr, std::memory_order_release);
}

bool Active() { return g_c.active; }

}  // namespace coop::ls_entity
