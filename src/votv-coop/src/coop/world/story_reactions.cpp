// coop/world/story_reactions.cpp -- see coop/world/story_reactions.h (the Jigsaw rule and the IVO rule are there).
//
// Reused (template rule): event_cue_sync's runEvent watch (script gate, AnyClass row, the row's FName compared to names
// resolved once); event_active_sync's class->row map for the events' own actor classes; perfect_cell's base boxes;
// ue_wrap::trace's line of sight (the nameplate occlusion's call); hero_chatter's chatter.tsv table (FindEventLine), its
// host view of the players (HostHero), its HeroChat wire and its signal-caught edge (signal_catch_sync's counters);
// story_once (majin_buu's first-visit talk); majin_buu's BUU_REACT asides (hero_voice::ChatPlayAside, lower gain).

#include "coop/world/story_reactions.h"

#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/interactables/signal_catch_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/story_once.h"

#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/trace.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/desk/console_desk.h"
#include "ue_wrap/desk/saved_signals.h"
#include "ue_wrap/desk/space_renderer.h"
#include "ue_wrap/devices/serverbox.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

namespace coop::story_reactions {
namespace {

namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace HC = coop::hero_chatter;
namespace R  = ue_wrap::reflection;
namespace OI = ue_wrap::object_index;
namespace sg = ue_wrap::script_gate;
using ue_wrap::FVector;

constexpr int     kMaxPeers = coop::players::kMaxPeers;
constexpr float   kGain = 0.6f;                 // the aside level (BUU_REACT's is 0.5; these stand alone)
constexpr int64_t kGapMinMs = 600;              // between one line's end and the next's start
constexpr int64_t kGapMaxMs = 1000;
constexpr int64_t kMaxWaitMs = 20000;           // a line held this long past its due time: the event's rest is dropped
constexpr float   kHearCm = 3000.0f;            // a subtitle within 30 m of the speaker (the voices' range)
constexpr int64_t kSessionGapMs = 5000;         // no Tick this long: the session ended
constexpr int64_t kTestAfterMs = 20000;         // VOTVCOOP_EV_TEST: this long after a world is in
constexpr int64_t kEvalMs = 1000;               // the watches are judged once a second
constexpr int64_t kSpawnLookMs = 15000;         // a class first seen this long after the fire is the event's own
constexpr int64_t kLateJoinMs = 90000;          // after the first witness, others who come to see it still react
constexpr int     kMaxOrder = 8;                // the rows of a scene looked at (one per hero, 4 today)
constexpr int     kMaxTargets = 24;             // the actors judged per watch per second
constexpr float   kEyeCm = 60.f;                // the eye over a capsule's centre
constexpr float   kFeetCm = 90.f;               // the feet under it
constexpr float   kSkyTraceCm = 5000.f;         // nothing over the head this far: open sky
constexpr float   kRoofTraceCm = 1500.f;        // something over the head this near: a roof
constexpr float   kFacingCos = 0.34f;           // facing "roughly toward": within ~70 degrees of the body's yaw
constexpr float   kSeenNearCm = 300.f;          // a trace that stops this near the target still sees it (its feet)
constexpr float   kHearDefaultCm = 1500.f;      // a sound whose attenuation does not read: heard within 15 m
constexpr float   kThinWallCm = 60.f;           // one barrier this thin (a duct, a door) is no "full wall"
constexpr float   kSoundNearCm = 300.f;         // an unowned playing sound this near an event actor is its sound
constexpr int     kMaxAudioComps = 512;         // the audio components looked at per second
constexpr const char kWirePrefix[] = "EV#";

// ---- the scenes and the runEvent rows that start them ----
struct Scene {
    const char* id;    // chatter.tsv's scene (chatter_clips.py writes the Studio title upper-cased)
    const char* key;   // story_once's key
};
const Scene kScenes[] = {
    {"EV_STARRAIN", "ev_starRain"},       {"EV_SOLAR", "ev_solar"},
    {"EV_VENTCRAWLER", "ev_ventCrawler"}, {"EV_PEACE", "ev_peace"},
    {"EV_PICNIC", "ev_picnic"},           {"EV_BREAK_ROMEOSIERRA", "ev_break_RomeoSierra"},
    {"EV_ARIRSIGNAL", "ev_arirSignal"},   {"EV_ARIRSPK", "ev_arirSpk"},
    {"EV_VENTKNOCKER", "ev_ventKnocker"}, {"EV_ARIRSHIP", "ev_arirShip"},
    {"EV_WISPS", "ev_wisps"},             {"EV_ENASUS", "ev_enasus"},
    {"EV_ARIRBUSTER", "ev_arirBuster"},   {"EV_AGRAV", "ev_agrav"},
    {"EV_BREAK_VICTOR", "ev_break_Victor"}, {"EV_ENACROS", "ev_enacros"},
    {"EV_COOKIER", "ev_cookier"},         {"EV_OBELISK", "ev_obelisk"},
    {"EV_EARTHTP", "ev_earthTp"},         {"EV_LOOKER", "ev_looker"},
    {"EV_PIRAMID", "ev_piramid"},         {"EV_TENTACLEBALLS", "ev_tentacleBalls"},
    {"EV_SOLTOCLEAN", "ev_soltoClean"},   {"EV_MORNINGGAY", "ev_morningGay"},
    {"EV_BORGROZITAL", "ev_borgRozital"}, {"EV_ROZITALHOLE", "ev_rozitalHole"},
    {"EV_FALLBODY", "ev_fallbody"},       {"EV_FALLCAR", "ev_fallcar"},
    {"EV_GRAYSFOREST", "ev_graysforest"}, {"EV_BOARWAR", "ev_boarwar"},
    {"EV_CALL0", "ev_call0"},
    // The scares (Kam 12-12; no runEvent row: ScareSightings and scare_fights queue them, never spent per save). Their
    // wire index follows the list, so they stay at its end.
    {"EV_KRAMPUS", "ev_krampus"},         {"EV_FIGURA", "ev_figura"},
    {"EV_INSOMNIAC", "ev_insomniac"},     {"GOKU_KRAMPUS_FIGHT", "fight_krampus"},
    {"GOKU_FIGURA_FIGHT", "fight_figura"}, {"GOKU_INSOMNIAC_FIGHT", "fight_insomniac"},
};
constexpr int kSceneCount = static_cast<int>(sizeof(kScenes) / sizeof(kScenes[0]));
constexpr int kFirstScareScene = 31;   // EV_KRAMPUS; EV_FIGURA, EV_INSOMNIAC follow in kScare* order
static_assert(kSceneCount == kFirstScareScene + 6, "the scare scenes sit at the end of kScenes");

struct Row {
    const wchar_t* name;   // the list_events row runEvent takes
    int scene;             // into kScenes
};
const Row kRows[] = {
    {L"starRain", 0},       {L"solar", 1},         {L"ventCrawler", 2},  {L"peace", 3},
    {L"picnic", 4},         {L"break_RomeoSierra", 5}, {L"arirSignal", 6}, {L"arirSpk", 7},
    {L"ventKnocker", 8},    {L"arirShip", 9},      {L"wisps", 10},       {L"enasus", 11},
    {L"arirBuster", 12},    {L"agrav", 13},        {L"break_Victor", 14}, {L"enacros", 15},
    {L"cookier", 16},       {L"obelisk", 17},      {L"earthTp", 18},
    {L"looker_0-1", 19},    {L"looker_1-1", 19},   {L"looker_2-1", 19},  {L"looker_3-1", 19}, {L"looker_4-1", 19},
    {L"piramid", 20},       {L"tentacleBalls", 21}, {L"soltoClean", 22}, {L"morningGay", 23},
    {L"borgRozital", 24},   {L"rozitalHole", 25},
    {L"fallbody_0", 26},    {L"fallbody_1", 26},   {L"fallcar_0", 27},
    {L"graysforest", 28},   {L"boarwar", 29},      {L"call0", 30},
};
constexpr int kRowCount = static_cast<int>(sizeof(kRows) / sizeof(kRows[0]));

// ---- WHERE and WHEN (Kam 12-12: "make sure the hero that says the line is IVO that event"), one rule per scene ----
// A hero reacts only once the event is perceivable for THEM, inside its window from the runEvent; nobody in the
// window: the reaction is not spent (no story_once mark). How each kind judges a hero (eye = capsule centre + 60 cm):
//   Seen     an actor of `cls` (or, with kSpawned, of a class first seen within 15 s of the fire: the event's own
//            spawns) within `radiusCm` and in line of sight (a {WorldStatic, WorldDynamic} trace from the eye that is
//            clear, stops on the actor, or stops within 3 m of it); kVisible: the actor's bHidden is off; kOutdoor:
//            open sky over the hero (nothing within 50 m straight up); kFacing: the body's yaw within ~70 degrees of
//            it; kBaseOk: a hero inside the base counts too (the alarms).
//   Outdoor  open sky over the hero (a sky-wide sight with no actor of its own).
//   Indoor   inside the base (feet in a base box, a roof within 15 m) -- where the lights go out; with `cls`, also
//            within `radiusCm` of that actor.
//   Heard    (Kam 12-12: "hearing it when its a sound") a sound of the event's actor (`cls`) is PLAYING now -- an
//            AudioComponent whose outer is that actor, or an unowned one within 3 m of it -- and the hero is within the
//            sound's own attenuation radius (its AttenuationSettings, or its sound asset's: shape extent + falloff;
//            15 m when that does not read) with no full wall between (a clear trace, or the two traces from either
//            end stopping within 60 cm of each other: one thin barrier). kFallbackIndoor: if the actor has no audio
//            component at all, the Indoor rule (inside the base, within `radiusCm` of it when `radiusCm` > 0).
//   Break    inside the base (the alarm and the dead panel), or a server box broken since the fire within
//            `radiusCm` and in sight.
//   Signal   (Kam 12-12: "need to have gotten the signal or hearing it") the event's own signal is the first sky row
//            (space_renderer) that was not in the sky at the fire (runEvent puts its object in forceObjects, which
//            the next spawn uses); a hero qualifies who CAUGHT that signal (signal_catch_sync::LastCatch, the catcher
//            slot and the object name), or who HEARS it: the desk's signalSound playing while the deck's selected
//            saved row is that object, the Heard distance and wall rule.
//   Anywhere every live hero (a sound the whole valley hears).
// `delayS`: the event is not perceivable before this long after the fire. `guess`: what is not proven (also listed
// in hero_chatter/VOTV_STORY_EVENTS.md).
enum class Kind : uint8_t { Seen, Outdoor, Indoor, Break, Signal, Anywhere, Heard };
enum : uint8_t { kVisible = 1, kOutdoorF = 2, kFacing = 4, kSpawned = 8, kBaseOk = 16, kFallbackIndoor = 32 };
struct Rule {
    Kind kind;
    const wchar_t* cls[4];
    uint8_t flags;
    float radiusCm;
    int delayS;
    int windowS;
    const char* guess;   // nullptr: from the decomp / a drill
};
const Rule kRules[kSceneCount] = {
    /* starRain    */ {Kind::Outdoor, {}, 0, 0.f, 0, 150, nullptr},
    /* solar       */ {Kind::Heard, {L"trigger_solarBoom_C"}, kFallbackIndoor, 0.f, 0, 120,
                       "a boom played 2D leaves no component: then inside the base (the lights) counts"},
    /* ventCrawler */ {Kind::Heard, {L"ventCrawler_C"}, kFallbackIndoor, 4000.f, 0, 300,
                       "no audio component on the crawler: inside the base within 40 m of it"},
    /* peace       */ {Kind::Signal, {}, 0, 0.f, 0, 1800, "the first sky row after the fire is taken as the event's"},
    /* picnic      */ {Kind::Seen, {}, kSpawned, 10000.f, 0, 900, "no class known: the classes spawned at the fire"},
    /* break_RS    */ {Kind::Break, {}, 0, 3000.f, 0, 300, nullptr},
    /* arirSignal  */ {Kind::Signal, {}, 0, 0.f, 0, 1800, "the first sky row after the fire is taken as the event's"},
    /* arirSpk     */ {Kind::Signal, {}, 0, 0.f, 0, 1800, "the first sky row after the fire is taken as the event's"},
    /* ventKnocker */ {Kind::Heard, {L"kocker_C"}, kFallbackIndoor, 4000.f, 0, 300,
                       "no audio component on the knocker: inside the base within 40 m of it"},
    /* arirShip    */ {Kind::Seen, {L"arirShipAppear_C", L"arirShip_C"}, kVisible | kOutdoorF | kFacing, 100000.f, 0, 1200,
                       nullptr},
    /* wisps       */ {Kind::Seen, {L"wisp_C", L"wisp_p_C", L"wisp_w_C", L"wisp_o_C"}, kSpawned, 8000.f, 0, 600,
                       "the wisp classes; an ambient wisp in the window counts"},
    /* enasus      */ {Kind::Seen, {}, kSpawned, 4000.f, 0, 900, "no class known: the drop's spawned classes"},
    /* arirBuster  */ {Kind::Seen, {L"arirBusterSpawner_C", L"prop_notebook_busterSpawner_C"}, kSpawned, 6000.f, 0, 900,
                       "the spawner's place is taken as the lantern's"},
    /* agrav       */ {Kind::Seen, {L"trigger_agrav_C"}, kSpawned | kBaseOk, 6000.f, 0, 300,
                       "the trigger's place, and anyone in the base"},
    /* break_V     */ {Kind::Break, {}, 0, 3000.f, 0, 300, nullptr},
    /* enacros     */ {Kind::Seen, {}, kSpawned, 4000.f, 0, 900, "no class known: the drop's spawned classes"},
    /* cookier     */ {Kind::Seen, {L"prop_cookiebox_C", L"prop_cookietray_C"}, kSpawned, 4000.f, 0, 900, nullptr},
    /* obelisk     */ {Kind::Seen, {L"obelisk_C"}, kBaseOk, 10000.f, 0, 600, nullptr},
    /* earthTp     */ {Kind::Outdoor, {}, 0, 0.f, 20, 86, nullptr},
    /* looker      */ {Kind::Signal, {}, 0, 0.f, 0, 1800, "the first sky row after the fire is taken as the feed's"},
    /* piramid     */ {Kind::Seen, {L"piramid2_C"}, kOutdoorF | kFacing, 300000.f, 0, 900, nullptr},
    /* tentacle    */ {Kind::Seen, {L"tentacleBallsFollower_C"}, 0, 6000.f, 0, 600, nullptr},
    /* soltoClean  */ {Kind::Seen, {L"soltomiaCleaning_C"}, kVisible, 3000.f, 0, 1800, nullptr},
    /* morningGay  */ {Kind::Seen, {L"morningUfo_C"}, kVisible | kOutdoorF | kFacing, 50000.f, 0, 900, nullptr},
    /* borgRozital */ {Kind::Seen, {L"rozitBorg_C"}, kOutdoorF | kFacing, 500000.f, 0, 600, nullptr},
    /* rozitalHole */ {Kind::Seen, {L"event_bottomHoleController_C"}, kSpawned, 15000.f, 0, 600,
                       "the controller's place is taken as the beams'"},
    /* fallbody    */ {Kind::Seen, {L"ufoDropper_body_C"}, kSpawned, 10000.f, 0, 300, nullptr},
    /* fallcar     */ {Kind::Seen, {L"ufoDropper_car_C"}, kSpawned, 10000.f, 0, 300, nullptr},
    /* graysforest */ {Kind::Seen, {L"grayEventController_C"}, kSpawned, 8000.f, 0, 900,
                       "the controller and its spawns; not timed to the power coming back"},
    /* boarwar     */ {Kind::Seen, {L"boarInvasion_C", L"firetank_C"}, kSpawned, 8000.f, 0, 1200,
                       "the invasion actor and its spawns"},
    /* call0       */ {Kind::Anywhere, {}, 0, 0.f, 0, 30, "the roar is taken as heard everywhere"},
    // The scares: never watched from a runEvent (kScareRules below judges the sightings; the fights are scare_fights').
    /* krampus     */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
    /* figura      */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
    /* insomniac   */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
    /* fight K     */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
    /* fight F     */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
    /* fight I     */ {Kind::Anywhere, {}, 0, 0.f, 0, 0, "not a runEvent row"},
};

// ---- the scares seen (Kam 12-12: the heroes react to the Krampus, the Shadow Figura and the Insomniac) ----
// A hero who SEES one (the Seen rule: within the radius, in line of sight, not hidden) says one of their role's EV_
// lines, once per sighting: once per creature for that hero, and not again for that kind within kScareAgainMs (a
// figura comes back night after night). The Krampus is the host's; a figura is each peer's own (the host sees the
// others' as display copies); the Insomniac is the host's (mirrored). kScareRules is in kScare* order.
const Rule kScareRules[] = {
    {Kind::Seen, {L"npc_krampus_C"}, kVisible, 6000.f, 0, 0, nullptr},
    {Kind::Seen, {L"figura_C"}, kVisible, 5000.f, 0, 0, nullptr},
    {Kind::Seen, {L"insomniac_C"}, kVisible, 3000.f, 0, 0, "the radius is a guess"},
};
constexpr int64_t kScareAgainMs = 5 * 60 * 1000;

// The base's inside (perfect_cell's two ground-floor boxes, up to the top floor): feet in one, and a roof.
struct Box { float x0, x1, y0, y1, z0, z1; };
constexpr Box kBaseBoxes[] = {
    {-1380.f, 100.f, 420.f, 2300.f, 6150.f, 7400.f},
    {100.f, 460.f, 1400.f, 2250.f, 6150.f, 7400.f},
};

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
std::minstd_rand g_rng{std::random_device{}()};
int64_t Gap() { return kGapMinMs + static_cast<int64_t>(g_rng() % static_cast<unsigned>(kGapMaxMs - kGapMinMs + 1)); }

bool RowOn() { return coop::config::ResolveFlag(coop::config_registry::rows::hero_chatter); }

std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string HeroName(const std::string& role) {
    if (role == "GOKU") return "Goku";
    if (role == "MIKU") return "Miku";
    if (role == "JACK") return "Handsome Jack";
    if (role == "LINK") return "Link";
    return role;
}

float Dist(const FVector& a, const FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// ---- the watch (event_cue_sync's) ----
constexpr int kTagStoryReact = 0x45565258;   // 'EVRX'
UE_FACT_FN(kRowRunEvent, "story_reactions", nullptr, L"runEvent", AnyClass);
std::atomic<N::Session*> g_session{nullptr};
bool g_watchInstalled = false;
bool g_watchLive = false;
void* g_runEventFn = nullptr;
int32_t g_offEventParam = -1;
R::FName g_rowNames[kRowCount] = {};
bool g_rowsResolved = false;

struct Fired { int scene; std::unordered_set<void*> classesBefore; };
std::vector<Fired> g_fired;              // rows the host's eventer ran, for the next Tick
std::unordered_set<void*> g_preClasses;  // the class set just before the body ran (its spawns are the new ones)
bool g_preTaken = false;

bool IsHost() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->role() == N::Role::Host;
}

bool ResolveRunEvent() {
    if (g_offEventParam >= 0) return true;
    void* cls = OI::ClassByName(L"trigger_eventer_C");
    if (!cls) return false;
    g_runEventFn = R::FindFunction(cls, L"runEvent");
    g_offEventParam = g_runEventFn ? R::FindParamOffset(g_runEventFn, L"event") : -1;
    return g_offEventParam >= 0;
}

// The row of ours this call runs, or -1.
int RowOf(const sg::Call& call) {
    if (!ResolveRunEvent() || call.function != g_runEventFn) return -1;
    if (!g_rowsResolved) {
        if (!ue_wrap::fname_utils::Resolved()) return -1;
        for (int i = 0; i < kRowCount; ++i) g_rowNames[i] = ue_wrap::fname_utils::StringToFName(kRows[i].name);
        g_rowsResolved = true;
    }
    const R::FName& row = *reinterpret_cast<const R::FName*>(call.locals + g_offEventParam);
    for (int i = 0; i < kRowCount; ++i)
        if (row.ComparisonIndex == g_rowNames[i].ComparisonIndex && row.Number == g_rowNames[i].Number) return i;
    return -1;
}

void CollectClass(void* ctx, void* cls, void*) { static_cast<std::unordered_set<void*>*>(ctx)->insert(cls); }

// HOST, before the body: the class set, so the classes the event spawns can be told apart afterwards.
sg::Verdict OnRunEventPre(const sg::Call& call) {
    if (!IsHost() || RowOf(call) < 0) return sg::Verdict::Run;
    g_preClasses.clear();
    OI::ForEachClass(&CollectClass, &g_preClasses);
    g_preTaken = true;
    return sg::Verdict::Run;
}

// HOST, after the body: a row of ours is kept for the Tick (nothing is judged or played inside the body).
void OnRunEventPost(const sg::Call& call) {
    if (!IsHost()) return;
    const int i = RowOf(call);
    if (i < 0) return;
    if (g_fired.size() < 16) g_fired.push_back({kRows[i].scene, g_preTaken ? std::move(g_preClasses) : std::unordered_set<void*>{}});
    g_preClasses.clear();
    g_preTaken = false;
    UE_LOGI("story_reactions: runEvent '%ls' -> %s, watching for a witness", kRows[i].name, kScenes[kRows[i].scene].id);
}

// ---- where the bodies are ----
void* ActorOfSlot(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) return reg.Local();
    if (slot < 0 || slot >= kMaxPeers) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    return rp ? rp->GetActor() : nullptr;
}
bool BodyAt(int slot, FVector& out) {
    void* a = ActorOfSlot(slot);
    return a && R::IsLive(a) && ue_wrap::engine::TryGetActorLocation(a, out) && std::isfinite(out.X) &&
           std::isfinite(out.Y) && std::isfinite(out.Z);
}

// ---- playing a line (both roles) ----
// The line's clip at the speaker's body, as an aside; its subtitle within earshot. The clip's length in ms (the row's
// when it did not load here; -1 when the row is not in this peer's chatter.tsv).
int PlayLine(int scene, int order, int slot) {
    HC::EventLine row;
    if (!HC::FindEventLine(kScenes[scene].id, order, row)) {
        UE_LOGW("story_reactions: %s line %d is not in this chatter.tsv -- skipped here", kScenes[scene].id, order);
        return -1;
    }
    auto& reg = coop::players::Registry::Get();
    const bool local = slot == reg.LocalPeerId();
    const int ms = HV::ChatLoad(row.file, row.path);
    const bool played = ms >= 0 && HV::ChatPlayAside(row.file, slot, local, kGain);
    bool near = local;
    if (!near) {
        FVector me{}, them{};
        void* meA = reg.Local();
        near = meA && R::IsLive(meA) && ue_wrap::engine::TryGetActorLocation(meA, me) && BodyAt(slot, them) &&
               Dist(me, them) <= kHearCm;
    }
    if (near && !row.text.empty())
        coop::chat_feed::Push(HeroName(row.role) + ": " + row.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("story_reactions: %s line %d by %s (slot %d)%s", kScenes[scene].id, order, row.role.c_str(), slot,
            played ? "" : " -- not heard here (hero voices off, or the clip/output not ready)");
    return ms >= 0 ? ms : row.durMs;
}

// ---- the host's queue (the Jigsaw rule) ----
struct Item {
    int order;          // the chatter.tsv row of the speaker's role
    int slot;
    std::string role;
    int durMs;
};
struct Reaction {
    int scene = -1;
    std::vector<Item> items;   // random order, one per hero
    size_t next = 0;
    int64_t dueAt = 0;         // the next line's earliest start
};
std::deque<Reaction> g_queue;
int64_t g_freeAt = 0;          // the last EV_ line's end plus its gap
bool g_noRowsSaid[kSceneCount] = {};
int64_t g_lastTickMs = 0;
bool g_worldIn = false;
int64_t g_worldInAt = 0;
int64_t g_nextEval = 0;

// VOTVCOOP_EV_TEST=<row or EV_ scene>: that scene's lines for every live hero, once, 20 s after a world is in --
// the voice path's test: it skips the where/when judging and the save's once-memory (the F1 menu's fire tests those).
int g_testScene = -2;   // -2 unread, -1 none
bool g_testDone = false;
void ReadTestEnv() {
    if (g_testScene != -2) return;
    g_testScene = -1;
    char* v = nullptr;
    size_t n = 0;
    if (_dupenv_s(&v, &n, "VOTVCOOP_EV_TEST") == 0 && v && v[0]) {
        const std::string want = Lower(v);
        for (int i = 0; i < kSceneCount && g_testScene < 0; ++i)
            if (want == Lower(kScenes[i].id) || want == Lower(kScenes[i].key + 3)) g_testScene = i;
        for (int i = 0; i < kRowCount && g_testScene < 0; ++i) {
            std::string row;
            for (const wchar_t* w = kRows[i].name; *w; ++w) row += static_cast<char>(*w);
            if (want == Lower(row)) g_testScene = kRows[i].scene;
        }
        if (g_testScene >= 0)
            UE_LOGI("story_reactions: VOTVCOOP_EV_TEST -- %s plays for every live hero %lld s after a world is in "
                    "(no where/when judging, the save's memory untouched)", kScenes[g_testScene].id,
                    static_cast<long long>(kTestAfterMs / 1000));
        else
            UE_LOGW("story_reactions: VOTVCOOP_EV_TEST='%s' names no EV_ scene or event row", v);
    }
    std::free(v);
}

// The scene's line for `role` (its chatter.tsv order and length), with a clip on disk. False: none.
bool LineFor(int scene, const std::string& role, int& order, int& durMs) {
    for (int o = 1; o <= kMaxOrder; ++o) {
        HC::EventLine l;
        if (!HC::FindEventLine(kScenes[scene].id, o, l) || !l.hasClip || l.role != role) continue;
        order = o;
        durMs = l.durMs;
        return true;
    }
    return false;
}
bool SceneHasRows(int scene) {
    for (int o = 1; o <= kMaxOrder; ++o) {
        HC::EventLine l;
        if (HC::FindEventLine(kScenes[scene].id, o, l) && l.hasClip) return true;
    }
    return false;
}

// HOST: the heroes `slots` (each with their role's line) queued as one reaction, in a random order.
void Queue(int scene, const std::vector<std::pair<int, std::string>>& heroes, int64_t now, const char* why) {
    Reaction r;
    r.scene = scene;
    r.dueAt = now;
    for (const auto& [slot, role] : heroes) {
        int order = 0, durMs = 0;
        if (LineFor(scene, role, order, durMs)) r.items.push_back({order, slot, role, durMs});
    }
    if (r.items.empty()) return;
    std::shuffle(r.items.begin(), r.items.end(), g_rng);
    UE_LOGI("story_reactions: %s queued, %d line(s) (%s); %d reaction(s) ahead", kScenes[scene].id,
            static_cast<int>(r.items.size()), why, static_cast<int>(g_queue.size()));
    g_queue.push_back(std::move(r));
}

// ---- the witness watches (IVO) ----
struct Watch {
    int scene = -1;
    int64_t firedAt = 0, endAt = 0;
    int64_t firstAt = 0;                       // the first witness's moment; 0 none yet
    std::unordered_set<void*> classesBefore;   // the class set before the fire
    std::vector<void*> spawnedClasses;         // actor classes first seen within kSpawnLookMs of it
    std::vector<int> spoke;                    // slots already queued for this event
    uint64_t catchSeq = 0;                     // Signal: signal_catch_sync's last catch seen
    std::vector<ue_wrap::space_renderer::SignalRow> skyBefore;   // Signal: the sky at the fire
    std::wstring sigName;                      // Signal: the event's own signal object; empty until known
    std::vector<void*> brokenBefore;           // Break: the boxes already down at the fire
};
std::vector<Watch> g_watches;

uint64_t CatchSeq() {
    int slot = -1;
    std::wstring name;
    return coop::signal_catch_sync::LastCatch(slot, name);
}

std::vector<void*> BrokenBoxes() {
    std::vector<void*> boxes, out;
    if (!ue_wrap::serverbox::EnsureBreakResolved()) return out;
    ue_wrap::serverbox::ReadServers(boxes);
    for (void* b : boxes)
        if (b && R::IsLive(b) && ue_wrap::serverbox::ReadIsBroken(b)) out.push_back(b);
    return out;
}

void StartWatch(int scene, std::unordered_set<void*>&& classesBefore, int64_t now) {
    const char* id = kScenes[scene].id;
    if (!RowOn()) {
        UE_LOGI("story_reactions: %s -- hero chatter is off, nobody reacts", id);
        return;
    }
    if (coop::story_once::Done(kScenes[scene].key)) {
        UE_LOGI("story_reactions: %s already played in this save -- quiet", id);
        return;
    }
    for (const Watch& w : g_watches)
        if (w.scene == scene) return;   // a looker's next feed while the first is still watched
    if (!SceneHasRows(scene)) {
        if (!g_noRowsSaid[scene]) {
            g_noRowsSaid[scene] = true;
            UE_LOGI("story_reactions: %s has no clips in chatter.tsv yet -- skipped", id);
        }
        return;
    }
    Watch w;
    w.scene = scene;
    w.firedAt = now;
    w.endAt = now + static_cast<int64_t>(kRules[scene].delayS + kRules[scene].windowS) * 1000;
    w.classesBefore = std::move(classesBefore);
    if (kRules[scene].kind == Kind::Signal) {
        w.catchSeq = CatchSeq();
        if (!ue_wrap::space_renderer::ReadSignals(w.skyBefore)) w.skyBefore.clear();
    }
    if (kRules[scene].kind == Kind::Break) w.brokenBefore = BrokenBoxes();
    UE_LOGI("story_reactions: %s watched for %d s%s", id, kRules[scene].delayS + kRules[scene].windowS,
            kRules[scene].guess ? " (rule partly a guess)" : "");
    g_watches.push_back(std::move(w));
}

struct Hero {
    int slot;
    std::string role;
    void* actor;
    FVector at, eye;
    float yaw;
};

std::vector<Hero> LiveHeroes() {
    std::vector<Hero> out;
    for (int slot = 0; slot < kMaxPeers; ++slot) {
        std::string role;
        float x = 0, y = 0, z = 0;
        if (!HC::HostHero(slot, role, x, y, z)) continue;
        Hero h{slot, role, ActorOfSlot(slot), {}, {}, 0.f};
        if (!h.actor || !R::IsLive(h.actor) || !ue_wrap::engine::TryGetActorLocation(h.actor, h.at)) continue;
        ue_wrap::FRotator rot{};
        h.yaw = ue_wrap::engine::TryGetActorRotation(h.actor, rot) ? rot.Yaw : 0.f;
        h.eye = h.at;
        h.eye.Z += kEyeCm;
        out.push_back(std::move(h));
    }
    return out;
}

// A trace from the hero's eye: 1 blocked, 0 clear, -1 could not trace.
int Trace(const Hero& h, const FVector& to, void* target, FVector* hitAt) {
    ue_wrap::trace::Hit hit;
    if (!ue_wrap::trace::LineHitStatDyn(h.actor, h.eye, to, &hit)) return -1;
    if (hitAt) *hitAt = hit.point;
    if (!hit.blocked) return 0;
    if (target && hit.actor == target) return 0;
    return 1;
}
bool OpenSky(const Hero& h) {
    FVector up = h.eye;
    up.Z += kSkyTraceCm;
    return Trace(h, up, nullptr, nullptr) == 0;
}
bool InBase(const Hero& h) {
    const float fx = h.at.X, fy = h.at.Y, fz = h.at.Z - kFeetCm;
    bool in = false;
    for (const Box& b : kBaseBoxes)
        if (fx >= b.x0 && fx <= b.x1 && fy >= b.y0 && fy <= b.y1 && fz >= b.z0 && fz <= b.z1) in = true;
    if (!in) return false;
    FVector up = h.eye;
    up.Z += kRoofTraceCm;
    return Trace(h, up, nullptr, nullptr) == 1;
}
bool Facing(const Hero& h, const FVector& p) {
    const float dx = p.X - h.eye.X, dy = p.Y - h.eye.Y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.f) return true;
    const float rad = h.yaw * 3.14159265f / 180.f;
    return (dx * std::cos(rad) + dy * std::sin(rad)) / len >= kFacingCos;
}
// The hero sees `target` (at `p`): in range and in line of sight; the rule's sky and facing flags on top.
bool Sees(const Hero& h, void* target, FVector p, const Rule& r) {
    if (Dist(h.eye, p) > r.radiusCm) return false;
    if ((r.flags & kFacing) && !Facing(h, p)) return false;
    p.Z += 50.f;
    FVector hitAt{};
    const int t = Trace(h, p, target, &hitAt);
    if (t == 0) return true;
    return t == 1 && Dist(hitAt, p) <= kSeenNearCm;
}

bool Hidden(void* actor) {
    int32_t off = -1;
    uint8_t mask = 0;
    void* cls = R::ClassOf(actor);
    if (!cls || !R::FindBoolProperty(cls, L"bHidden", off, mask) || off < 0) return false;
    return (*(static_cast<const uint8_t*>(actor) + off) & mask) != 0;
}

struct Targets { std::vector<void*> actors; };
void CollectActor(void* ctx, void* obj, int32_t) {
    auto* t = static_cast<Targets*>(ctx);
    if (t->actors.size() < static_cast<size_t>(kMaxTargets) && obj && R::IsLive(obj)) t->actors.push_back(obj);
}

void* ActorClass() {
    static void* s = nullptr;
    if (!s) s = OI::ClassByName(L"Actor");
    return s;
}

// The classes the fire brought in: actor classes not in the set before it, while kSpawnLookMs runs.
struct NewClasses { const std::unordered_set<void*>* before; std::vector<void*>* out; void* actorCls; };
void CollectNew(void* ctx, void* cls, void*) {
    auto* n = static_cast<NewClasses*>(ctx);
    if (n->before->count(cls) || std::find(n->out->begin(), n->out->end(), cls) != n->out->end()) return;
    void* const bases[] = {n->actorCls};
    if (n->out->size() < 16 && R::IsDescendantOfAny(cls, bases, 1)) n->out->push_back(cls);
}

// The actors a Seen/Indoor rule judges: its named classes, then (kSpawned) the fire's spawned classes.
std::vector<void*> TargetsOf(Watch& w, const Rule& r, int64_t now) {
    if ((r.flags & kSpawned) && now - w.firedAt <= kSpawnLookMs && !w.classesBefore.empty() && ActorClass()) {
        const size_t had = w.spawnedClasses.size();
        NewClasses n{&w.classesBefore, &w.spawnedClasses, ActorClass()};
        OI::ForEachClass(&CollectNew, &n);
        for (size_t i = had; i < w.spawnedClasses.size(); ++i)
            UE_LOGI("story_reactions: %s spawned %ls -- judged as the event's own", kScenes[w.scene].id,
                    R::ToString(R::NameOf(w.spawnedClasses[i])).c_str());
    }
    Targets t;
    for (const wchar_t* name : r.cls) {
        if (!name) continue;
        if (void* cls = OI::ClassByName(name)) OI::ForEachInstance(cls, &CollectActor, &t);
    }
    if (r.flags & kSpawned)
        for (void* cls : w.spawnedClasses) OI::ForEachInstance(cls, &CollectActor, &t);
    if (r.flags & kVisible)
        t.actors.erase(std::remove_if(t.actors.begin(), t.actors.end(), [](void* a) { return Hidden(a); }),
                       t.actors.end());
    return std::move(t.actors);
}

// ---- heard it (Kam 12-12) ----
// The sound's own audible radius: its AttenuationSettings (or its sound asset's), sphere extent + falloff distance,
// read from the attenuation's FBaseAttenuationSettings members; kHearDefaultCm when that does not read.
float FieldOffset(void* st, const wchar_t* prefix) {
    for (void* s2 = st; s2; s2 = R::SuperStructOf(s2))
        for (const R::StructFieldInfo& f : R::EnumerateStructFields(s2))
            if (f.name.rfind(prefix, 0) == 0) return static_cast<float>(f.offset);
    return -1.f;
}
void* ObjectAt(void* obj, const wchar_t* prop) {
    if (!obj) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), prop);
    if (off < 0) return nullptr;
    void* p = nullptr;
    std::memcpy(&p, static_cast<const uint8_t*>(obj) + off, sizeof(p));
    return p && R::IsLive(p) ? p : nullptr;
}
float AudibleRadius(void* comp) {
    void* att = ObjectAt(comp, L"AttenuationSettings");
    if (!att) att = ObjectAt(ObjectAt(comp, L"Sound"), L"AttenuationSettings");
    if (!att) return kHearDefaultCm;
    void* cls = R::ClassOf(att);
    const int32_t base = R::FindPropertyOffset(cls, L"Attenuation");
    void* st = R::PropertyInnerStruct(cls, L"Attenuation");
    if (base < 0 || !st) return kHearDefaultCm;
    const float offExt = FieldOffset(st, L"AttenuationShapeExtents");
    const float offFall = FieldOffset(st, L"FalloffDistance");
    if (offExt < 0 || offFall < 0) return kHearDefaultCm;
    const uint8_t* a = static_cast<const uint8_t*>(att) + base;
    float ext = 0, fall = 0;
    std::memcpy(&ext, a + static_cast<int32_t>(offExt), sizeof(ext));
    std::memcpy(&fall, a + static_cast<int32_t>(offFall), sizeof(fall));
    const float r = ext + fall;
    return std::isfinite(r) && r > 100.f ? std::min(r, 50000.f) : kHearDefaultCm;
}

// No full wall between the hero's eye and `src`: a clear line, or one thin barrier (the traces from either end stop
// within kThinWallCm of each other).
bool NoFullWall(const Hero& h, const FVector& src) {
    ue_wrap::trace::Hit fwd, back;
    if (!ue_wrap::trace::LineHitStatDyn(h.actor, h.eye, src, &fwd)) return false;
    if (!fwd.blocked) return true;
    if (!ue_wrap::trace::LineHitStatDyn(h.actor, src, h.eye, &back)) return false;
    if (!back.blocked) return true;
    return Dist(fwd.point, back.point) <= kThinWallCm;
}

// The hero hears a playing audio component.
bool HearsComp(const Hero& h, void* comp) {
    FVector at{};
    if (!comp || !ue_wrap::engine::TryGetComponentLocation(comp, at)) return false;
    return Dist(h.eye, at) <= AudibleRadius(comp) && NoFullWall(h, at);
}

void* AudioClass() {
    static void* s = nullptr;
    if (!s) s = OI::ClassByName(L"AudioComponent");
    return s;
}
struct AudioScan { std::vector<void*> comps; };
void CollectAudio(void* ctx, void* obj, int32_t) {
    auto* a = static_cast<AudioScan*>(ctx);
    if (a->comps.size() < static_cast<size_t>(kMaxAudioComps) && obj && R::IsLive(obj)) a->comps.push_back(obj);
}
// The event actors' sounds playing now (owned by one of `targets`, or unowned within kSoundNearCm of one); `anyOwned`:
// some target owns an audio component at all (playing or not).
std::vector<void*> PlayingSounds(const std::vector<void*>& targets, bool& anyOwned) {
    anyOwned = false;
    std::vector<void*> out;
    if (targets.empty() || !AudioClass()) return out;
    AudioScan scan;
    OI::ForEachInstance(AudioClass(), &CollectAudio, &scan);
    std::vector<FVector> at;
    for (void* t : targets) {
        FVector p{};
        if (ue_wrap::engine::TryGetActorLocation(t, p)) at.push_back(p);
    }
    for (void* c : scan.comps) {
        void* outer = R::OuterOf(c);
        const bool owned = std::find(targets.begin(), targets.end(), outer) != targets.end();
        if (owned) anyOwned = true;
        if (!owned) {
            void* const bases[] = {ActorClass()};
            if (outer && ActorClass() && R::IsDescendantOfAny(R::ClassOf(outer), bases, 1)) continue;   // another actor's
            FVector p{};
            if (!ue_wrap::engine::TryGetComponentLocation(c, p)) continue;
            bool near = false;
            for (const FVector& q : at) near = near || Dist(p, q) <= kSoundNearCm;
            if (!near) continue;
        }
        if (ue_wrap::engine::IsAudioComponentPlaying(c)) out.push_back(c);
    }
    return out;
}

// Signal: the desk's signalSound when it plays the event's signal (the deck's selected saved row is that object).
void* DeskPlaying(const std::wstring& sigName) {
    if (sigName.empty()) return nullptr;
    void* desk = ue_wrap::console_desk::Instance();
    void* snd = ObjectAt(desk, L"signalSound");
    if (!snd || !ue_wrap::engine::IsAudioComponentPlaying(snd)) return nullptr;
    ue_wrap::console_desk::Scalars sc{};
    ue_wrap::signal_dynamic::Row row;
    if (!ue_wrap::console_desk::ReadScalars(sc) || !ue_wrap::saved_signals::ReadRow(sc.playSelectIndex, row))
        return nullptr;
    return (row.object == sigName || row.signal == sigName) ? snd : nullptr;
}

// Signal: learn the event's signal (the first sky row not there at the fire) and who caught it. -2: no catch of it.
int SignalCatcher(Watch& w) {
    const char* id = kScenes[w.scene].id;
    auto inBefore = [&](const std::wstring& name, float x, float y) {
        for (const auto& b : w.skyBefore)
            if (b.objectName == name && std::fabs(b.x - x) < 1.f && std::fabs(b.y - y) < 1.f) return true;
        return false;
    };
    if (w.sigName.empty()) {
        std::vector<ue_wrap::space_renderer::SignalRow> now;
        if (ue_wrap::space_renderer::ReadSignals(now))
            for (const auto& r : now)
                if (!inBefore(r.objectName, r.x, r.y) && !r.objectName.empty() && r.objectName != L"None") {
                    w.sigName = r.objectName;
                    UE_LOGI("story_reactions: %s -- its signal is '%ls' (the first new sky row)", id, w.sigName.c_str());
                    break;
                }
    }
    int slot = -1;
    std::wstring name;
    const uint64_t seq = coop::signal_catch_sync::LastCatch(slot, name);
    if (seq == w.catchSeq) return -2;
    w.catchSeq = seq;
    bool wasThere = false;
    for (const auto& b : w.skyBefore) wasThere = wasThere || b.objectName == name;
    if (w.sigName.empty() && !wasThere && !name.empty()) {
        w.sigName = name;
        UE_LOGI("story_reactions: %s -- its signal is '%ls' (caught before the sky read saw it)", id, name.c_str());
    }
    if (w.sigName.empty() || name != w.sigName) {
        UE_LOGI("story_reactions: %s -- a catch of '%ls' is not its signal", id, name.c_str());
        return -2;
    }
    UE_LOGI("story_reactions: %s -- slot %d got its signal '%ls'", id, slot, name.c_str());
    return slot;
}

// Whether hero `h` perceives the watched event now.
bool Witness(Watch& w, const Hero& h, const std::vector<void*>& targets, int catcher, void* deskSound,
             const std::vector<void*>& sounds, bool soundless, const std::vector<void*>& newlyBroken) {
    const Rule& r = kRules[w.scene];
    switch (r.kind) {
    case Kind::Anywhere: return true;
    case Kind::Outdoor: return OpenSky(h);
    case Kind::Signal: return h.slot == catcher || (deskSound && HearsComp(h, deskSound));
    case Kind::Heard: {
        for (void* c : sounds)
            if (HearsComp(h, c)) return true;
        if (!soundless || !(r.flags & kFallbackIndoor) || !InBase(h)) return false;
        if (r.radiusCm <= 0.f) return true;
        for (void* a : targets) {
            FVector p{};
            if (ue_wrap::engine::TryGetActorLocation(a, p) && Dist(h.at, p) <= r.radiusCm) return true;
        }
        return false;
    }
    case Kind::Indoor: {
        if (!InBase(h)) return false;
        if (r.cls[0] == nullptr) return true;
        for (void* a : targets) {
            FVector p{};
            if (ue_wrap::engine::TryGetActorLocation(a, p) && Dist(h.at, p) <= r.radiusCm) return true;
        }
        return false;
    }
    case Kind::Break: {
        if (InBase(h)) return true;
        for (void* b : newlyBroken) {
            FVector p{};
            if (ue_wrap::engine::TryGetActorLocation(b, p) && Sees(h, b, p, r)) return true;
        }
        return false;
    }
    case Kind::Seen: {
        if ((r.flags & kBaseOk) && InBase(h)) return true;
        if ((r.flags & kOutdoorF) && !OpenSky(h)) return false;
        for (void* a : targets) {
            FVector p{};
            if (ue_wrap::engine::TryGetActorLocation(a, p) && Sees(h, a, p, r)) return true;
        }
        return false;
    }
    }
    return false;
}

// HOST, once a second: each watch's heroes who perceive its event now are queued; a watch ends at its window's end,
// kLateJoinMs after its first witness, or once every live hero has spoken. Nobody in the window: not spent.
void EvalWatches(int64_t now) {
    if (g_watches.empty()) return;
    const std::vector<Hero> heroes = LiveHeroes();
    for (size_t wi = 0; wi < g_watches.size();) {
        Watch& w = g_watches[wi];
        const Rule& r = kRules[w.scene];
        const char* id = kScenes[w.scene].id;
        const bool over = now >= w.endAt || (w.firstAt != 0 && now - w.firstAt >= kLateJoinMs);
        if (over || !RowOn()) {
            if (w.firstAt == 0)
                UE_LOGI("story_reactions: %s -- no hero saw it in its window, not spent (it may play next time)", id);
            g_watches.erase(g_watches.begin() + static_cast<std::ptrdiff_t>(wi));
            continue;
        }
        ++wi;
        if (now - w.firedAt < static_cast<int64_t>(r.delayS) * 1000) continue;
        std::vector<void*> targets;
        if (r.kind == Kind::Seen || ((r.kind == Kind::Indoor || r.kind == Kind::Heard) && r.cls[0]))
            targets = TargetsOf(w, r, now);
        const int catcher = r.kind == Kind::Signal ? SignalCatcher(w) : -2;
        void* deskSound = r.kind == Kind::Signal ? DeskPlaying(w.sigName) : nullptr;
        bool anyOwned = false;
        std::vector<void*> sounds;
        if (r.kind == Kind::Heard) sounds = PlayingSounds(targets, anyOwned);
        const bool soundless = r.kind == Kind::Heard && !targets.empty() && !anyOwned && sounds.empty();
        std::vector<void*> newlyBroken;
        if (r.kind == Kind::Break)
            for (void* b : BrokenBoxes())
                if (std::find(w.brokenBefore.begin(), w.brokenBefore.end(), b) == w.brokenBefore.end())
                    newlyBroken.push_back(b);
        std::vector<std::pair<int, std::string>> seen;
        for (const Hero& h : heroes) {
            if (std::find(w.spoke.begin(), w.spoke.end(), h.slot) != w.spoke.end()) continue;
            int order = 0, durMs = 0;
            if (!LineFor(w.scene, h.role, order, durMs)) continue;
            if (!Witness(w, h, targets, catcher, deskSound, sounds, soundless, newlyBroken)) continue;
            seen.emplace_back(h.slot, h.role);
            w.spoke.push_back(h.slot);
        }
        if (seen.empty()) continue;
        if (w.firstAt == 0) {
            w.firstAt = now;
            coop::story_once::Mark(kScenes[w.scene].key);
        }
        Queue(w.scene, seen, now, w.spoke.size() == seen.size() ? "first witnesses" : "a late witness");
    }
}

// ---- the scares: one line of one hero, and the sightings (Kam 12-12) ----
constexpr int kMaxScareOrder = 16;   // EV_KRAMPUS and GOKU_KRAMPUS_FIGHT have 9 rows (kMaxOrder looks at 8)

int SceneIndex(const char* id) {
    for (int i = 0; i < kSceneCount; ++i)
        if (std::strcmp(kScenes[i].id, id) == 0) return i;
    return -1;
}

// A random line of `role` in `scene` that has a clip. False: none.
bool RandomLineFor(int scene, const std::string& role, int& order, int& durMs) {
    int orders[kMaxScareOrder], durs[kMaxScareOrder], n = 0;
    for (int o = 1; o <= kMaxScareOrder; ++o) {
        HC::EventLine l;
        if (!HC::FindEventLine(kScenes[scene].id, o, l) || !l.hasClip || l.role != role) continue;
        orders[n] = o;
        durs[n] = l.durMs;
        ++n;
    }
    if (n == 0) return false;
    const int pick = static_cast<int>(g_rng() % static_cast<unsigned>(n));
    order = orders[pick];
    durMs = durs[pick];
    return true;
}

// HOST: one hero's line queued as a reaction of its own (the Jigsaw queue: never over another line).
void QueueOne(int scene, int slot, const std::string& role, int order, int durMs, int64_t now, const char* why) {
    Reaction r;
    r.scene = scene;
    r.dueAt = now;
    r.items.push_back({order, slot, role, durMs});
    UE_LOGI("story_reactions: %s line %d by %s (slot %d) queued (%s); %d reaction(s) ahead", kScenes[scene].id, order,
            role.c_str(), slot, why, static_cast<int>(g_queue.size()));
    g_queue.push_back(std::move(r));
}

struct ScareSeen { void* actor; int32_t idx; int slot; };
std::vector<ScareSeen> g_scareSeen;                    // (creature, hero) pairs already judged seen
int64_t g_scareLastMs[kMaxPeers][N::kScareCount] = {};  // a hero's last line about that kind

bool IsDefaultObject(void* obj) {
    return R::ToString(R::NameOf(obj)).rfind(L"Default__", 0) == 0;
}

// HOST, once a second: every live hero who sees a scare they have not reacted to says one of their EV_ lines.
void ScareSightings(int64_t now) {
    g_scareSeen.erase(std::remove_if(g_scareSeen.begin(), g_scareSeen.end(),
                                     [](const ScareSeen& s) { return !R::IsLiveByIndex(s.actor, s.idx); }),
                      g_scareSeen.end());
    std::vector<Hero> heroes;
    bool heroesRead = false;
    for (int k = 0; k < N::kScareCount; ++k) {
        const Rule& r = kScareRules[k];
        void* cls = OI::ClassByName(r.cls[0]);
        if (!cls) continue;
        Targets t;
        OI::ForEachInstance(cls, &CollectActor, &t);
        if (t.actors.empty()) continue;
        if (!heroesRead) { heroes = LiveHeroes(); heroesRead = true; }
        const int scene = kFirstScareScene + k;
        for (void* a : t.actors) {
            if (IsDefaultObject(a) || ((r.flags & kVisible) && Hidden(a))) continue;
            FVector p{};
            if (!ue_wrap::engine::TryGetActorLocation(a, p)) continue;
            const int32_t idx = R::InternalIndexOf(a);
            for (const Hero& h : heroes) {
                bool done = false;
                for (const ScareSeen& s : g_scareSeen) done = done || (s.actor == a && s.idx == idx && s.slot == h.slot);
                if (done || !Sees(h, a, p, r)) continue;
                g_scareSeen.push_back({a, idx, h.slot});   // this sighting is spent, whatever is said
                if (g_scareLastMs[h.slot][k] != 0 && now - g_scareLastMs[h.slot][k] < kScareAgainMs) {
                    UE_LOGI("story_reactions: %s seen by slot %d again within %llds -- quiet", kScenes[scene].id,
                            h.slot, static_cast<long long>(kScareAgainMs / 1000));
                    continue;
                }
                int order = 0, durMs = 0;
                if (!RandomLineFor(scene, h.role, order, durMs)) continue;
                g_scareLastMs[h.slot][k] = now;
                QueueOne(scene, h.slot, h.role, order, durMs, now, "a scare seen");
            }
        }
    }
}

void Send(int scene, int order, int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    N::HeroChatPayload p{};
    const std::string id = std::string(kWirePrefix) + std::to_string(scene);
    std::memcpy(p.scene, id.c_str(), std::min(id.size(), sizeof(p.scene) - 1));
    p.order = static_cast<uint8_t>(order);
    p.speaker = static_cast<uint8_t>(slot);
    s->SendReliable(N::ReliableKind::HeroChat, &p, sizeof(p));
}

// HOST, every frame: the head reaction's next line once it is due and the voices are free.
void RunQueue(int64_t now) {
    while (!g_queue.empty()) {
        Reaction& r = g_queue.front();
        const char* id = kScenes[r.scene].id;
        if (r.next >= r.items.size()) {
            UE_LOGI("story_reactions: %s played out", id);
            g_queue.pop_front();
            continue;
        }
        if (now < r.dueAt) return;
        // Kam 12-12: a Jack call rings or runs -- every queued reaction (the scares and the fight lines too) waits, its
        // wait clock held so a long call never drops it, and plays after the call.
        if (coop::jack_calls::HostCallBusy()) {
            for (Reaction& q : g_queue)
                if (q.dueAt < now) q.dueAt = now;
            return;
        }
        const bool held = now < g_freeAt || HC::Busy() || HV::StoryActive();
        if (held) {
            if (now - r.dueAt > kMaxWaitMs) {
                UE_LOGI("story_reactions: %s held over %llds (%s) -- its other %d line(s) dropped", id,
                        static_cast<long long>(kMaxWaitMs / 1000),
                        HV::StoryActive() ? "a story event" : HC::Busy() ? "a chatter scene" : "an earlier line",
                        static_cast<int>(r.items.size() - r.next));
                g_queue.pop_front();
                continue;
            }
            return;
        }
        const Item it = r.items[r.next++];
        std::string role;
        float x = 0, y = 0, z = 0;
        if (!HC::HostHero(it.slot, role, x, y, z) || role != it.role) {
            UE_LOGI("story_reactions: %s line %d skipped -- %s (slot %d) died, left or changed", id, it.order,
                    it.role.c_str(), it.slot);
            continue;
        }
        Send(r.scene, it.order, it.slot);
        int ms = PlayLine(r.scene, it.order, it.slot);
        if (ms <= 0) ms = it.durMs;
        g_freeAt = now + ms + Gap();
        r.dueAt = g_freeAt;
    }
}

void ResetAll() {
    g_queue.clear();
    g_fired.clear();
    g_watches.clear();
    g_freeAt = 0;
    g_worldIn = false;
    g_testDone = false;
    g_nextEval = 0;
    for (bool& b : g_noRowsSaid) b = false;
    g_scareSeen.clear();
    for (auto& row : g_scareLastMs)
        for (int64_t& t : row) t = 0;
}

}  // namespace

void Install(coop::net::Session* s) {
    g_session.store(s, std::memory_order_release);
    if (!g_watchInstalled)
        g_watchInstalled = sg::WatchName(kRowRunEvent, kTagStoryReact, &OnRunEventPre, &OnRunEventPost);
    if (g_watchInstalled && !g_watchLive) {
        sg::ResolvePendingNames();
        if (sg::NameWatchLive(kRowRunEvent, kTagStoryReact)) {
            g_watchLive = true;
            UE_LOGI("story_reactions: the host's story events are seen at runEvent (a script-gate watch)");
        }
    }
}

void Tick() {
    UE_ASSERT_GAME_THREAD("story_reactions::Tick");
    const int64_t now = NowMs();
    if (g_lastTickMs != 0 && now - g_lastTickMs > kSessionGapMs) ResetAll();
    g_lastTickMs = now;
    if (!IsHost()) {
        g_fired.clear();
        return;
    }
    const bool in = coop::players::Registry::Get().Local() != nullptr;
    if (in != g_worldIn) {
        g_worldIn = in;
        g_worldInAt = now;
        if (!in) {
            g_queue.clear();   // the world left: its reactions and watches with it
            g_fired.clear();
            g_watches.clear();
            g_testDone = false;
        }
    }
    if (!in) return;
    if (!g_fired.empty()) {
        std::vector<Fired> fired = std::move(g_fired);
        g_fired.clear();
        for (Fired& f : fired) StartWatch(f.scene, std::move(f.classesBefore), now);
    }
    ReadTestEnv();
    if (g_testScene >= 0 && !g_testDone && now - g_worldInAt >= kTestAfterMs) {
        g_testDone = true;
        std::vector<std::pair<int, std::string>> all;
        for (const Hero& h : LiveHeroes()) all.emplace_back(h.slot, h.role);
        if (RowOn()) Queue(g_testScene, all, now, "VOTVCOOP_EV_TEST");
    }
    if (now >= g_nextEval) {
        g_nextEval = now + kEvalMs;
        EvalWatches(now);
        if (RowOn()) ScareSightings(now);
    }
    RunQueue(now);
}

bool IsCue(const coop::net::HeroChatPayload& p) {
    return std::strncmp(p.scene, kWirePrefix, sizeof(kWirePrefix) - 1) == 0;
}

void OnCue(const coop::net::HeroChatPayload& p) {
    UE_ASSERT_GAME_THREAD("story_reactions::OnCue");
    if (IsHost() || !RowOn() || p.order == 0 || p.speaker >= kMaxPeers) return;
    char id[N::kHeroChatSceneMax + 1] = {};
    std::memcpy(id, p.scene, N::kHeroChatSceneMax);
    const char* digits = id + sizeof(kWirePrefix) - 1;
    const int scene = (digits[0] >= '0' && digits[0] <= '9') ? std::atoi(digits) : -1;
    if (scene < 0 || scene >= kSceneCount) {
        UE_LOGW("story_reactions: the host's scene '%s' is not one of ours -- skipped", id);
        return;
    }
    PlayLine(scene, p.order, p.speaker);
}

bool Busy() {
    if (!IsHost()) return false;
    return !g_queue.empty() || NowMs() < g_freeAt;
}

bool QueueLine(const char* scene, int order, int slot, const char* why) {
    UE_ASSERT_GAME_THREAD("story_reactions::QueueLine");
    if (!IsHost() || !RowOn() || !scene || slot < 0 || slot >= kMaxPeers) return false;
    if (coop::players::Registry::Get().Local() == nullptr) return false;   // no world: the queue is not run
    const int si = SceneIndex(scene);
    if (si < 0) {
        UE_LOGW("story_reactions: QueueLine -- '%s' is not one of the scenes", scene);
        return false;
    }
    std::string role;
    float x = 0, y = 0, z = 0;
    if (!HC::HostHero(slot, role, x, y, z)) return false;
    int o = order, durMs = 0;
    if (o <= 0) {
        if (!RandomLineFor(si, role, o, durMs)) return false;
    } else {
        HC::EventLine l;
        if (!HC::FindEventLine(kScenes[si].id, o, l) || !l.hasClip || l.role != role) {
            UE_LOGI("story_reactions: %s line %d is not %s's (or has no clip) -- not queued", scene, o, role.c_str());
            return false;
        }
        durMs = l.durMs;
    }
    QueueOne(si, slot, role, o, durMs, NowMs(), why ? why : "asked");
    return true;
}

}  // namespace coop::story_reactions
