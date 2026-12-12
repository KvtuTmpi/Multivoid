// coop/world/story_reactions.cpp -- see coop/world/story_reactions.h (the Jigsaw rule is there).
//
// Reused (template rule): event_cue_sync's runEvent watch (script gate, AnyClass row, the row's FName compared to names
// resolved once); hero_chatter's chatter.tsv table (FindEventLine), its host view of the players (HostHero), its
// HeroChat wire and its once-per-save habit (here story_once, like majin_buu's first-visit talk); majin_buu's BUU_REACT
// asides (hero_voice::ChatPlayAside at a lower gain); vegeta_drop's base middle.

#include "coop/world/story_reactions.h"

#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/story_once.h"

#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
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
#include <vector>

namespace coop::story_reactions {
namespace {

namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace HC = coop::hero_chatter;
namespace R  = ue_wrap::reflection;
namespace sg = ue_wrap::script_gate;

constexpr int     kMaxPeers = coop::players::kMaxPeers;
constexpr float   kGain = 0.6f;                 // the aside level (BUU_REACT's is 0.5; these stand alone)
constexpr int64_t kGapMinMs = 600;              // between one line's end and the next's start
constexpr int64_t kGapMaxMs = 1000;
constexpr int64_t kMaxWaitMs = 20000;           // a line held this long past its due time: the event's rest is dropped
constexpr float   kHearCm = 3000.0f;            // a subtitle within 30 m of the speaker (the voices' range)
constexpr float   kBaseRangeCm = 25000.0f;      // "at the base": within 250 m of its middle (the array and the yard)
constexpr float   kBaseX = -460.f, kBaseY = 1360.f, kBaseZ = 6250.f;   // vegeta_drop's kBaseMiddle
constexpr int64_t kSessionGapMs = 5000;         // no Tick this long: the session ended
constexpr int64_t kTestAfterMs = 20000;         // VOTVCOOP_EV_TEST: this long after a world is in
constexpr int     kMaxOrder = 8;                // the rows of a scene looked at (one per hero, 4 today)
constexpr const char kWirePrefix[] = "EV#";

// ---- the scenes and the runEvent rows that start them ----
struct Scene {
    const char* id;    // chatter.tsv's scene (chatter_clips.py writes the Studio title upper-cased)
    const char* key;   // story_once's key
    bool sky;          // seen from anywhere: every live hero reacts, not only those at the base
};
const Scene kScenes[] = {
    {"EV_STARRAIN", "ev_starRain", true},          {"EV_SOLAR", "ev_solar", true},
    {"EV_VENTCRAWLER", "ev_ventCrawler", false},   {"EV_PEACE", "ev_peace", false},
    {"EV_PICNIC", "ev_picnic", false},             {"EV_BREAK_ROMEOSIERRA", "ev_break_RomeoSierra", false},
    {"EV_ARIRSIGNAL", "ev_arirSignal", false},     {"EV_ARIRSPK", "ev_arirSpk", false},
    {"EV_VENTKNOCKER", "ev_ventKnocker", false},   {"EV_ARIRSHIP", "ev_arirShip", false},
    {"EV_WISPS", "ev_wisps", false},               {"EV_ENASUS", "ev_enasus", false},
    {"EV_ARIRBUSTER", "ev_arirBuster", false},     {"EV_AGRAV", "ev_agrav", false},
    {"EV_BREAK_VICTOR", "ev_break_Victor", false}, {"EV_ENACROS", "ev_enacros", false},
    {"EV_COOKIER", "ev_cookier", false},           {"EV_OBELISK", "ev_obelisk", false},
    {"EV_EARTHTP", "ev_earthTp", true},            {"EV_LOOKER", "ev_looker", false},
    {"EV_PIRAMID", "ev_piramid", true},            {"EV_TENTACLEBALLS", "ev_tentacleBalls", false},
    {"EV_SOLTOCLEAN", "ev_soltoClean", false},     {"EV_MORNINGGAY", "ev_morningGay", true},
    {"EV_BORGROZITAL", "ev_borgRozital", true},    {"EV_ROZITALHOLE", "ev_rozitalHole", false},
    {"EV_FALLBODY", "ev_fallbody", false},         {"EV_FALLCAR", "ev_fallcar", false},
    {"EV_GRAYSFOREST", "ev_graysforest", false},   {"EV_BOARWAR", "ev_boarwar", false},
    {"EV_CALL0", "ev_call0", true},
};
constexpr int kSceneCount = static_cast<int>(sizeof(kScenes) / sizeof(kScenes[0]));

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
std::vector<int> g_fired;   // scenes whose row the host's eventer ran, for the next Tick

bool IsHost() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->role() == N::Role::Host;
}

bool ResolveRunEvent() {
    if (g_offEventParam >= 0) return true;
    void* cls = ue_wrap::object_index::ClassByName(L"trigger_eventer_C");
    if (!cls) return false;
    g_runEventFn = R::FindFunction(cls, L"runEvent");
    g_offEventParam = g_runEventFn ? R::FindParamOffset(g_runEventFn, L"event") : -1;
    return g_offEventParam >= 0;
}

// HOST: the eventer's body ran for a row; a row of ours is kept for the Tick (nothing is played inside the body).
void OnRunEventPost(const sg::Call& call) {
    if (!IsHost()) return;
    if (!ResolveRunEvent() || call.function != g_runEventFn) return;
    if (!g_rowsResolved) {
        if (!ue_wrap::fname_utils::Resolved()) return;
        for (int i = 0; i < kRowCount; ++i) g_rowNames[i] = ue_wrap::fname_utils::StringToFName(kRows[i].name);
        g_rowsResolved = true;
    }
    const R::FName& row = *reinterpret_cast<const R::FName*>(call.locals + g_offEventParam);
    for (int i = 0; i < kRowCount; ++i) {
        if (row.ComparisonIndex != g_rowNames[i].ComparisonIndex || row.Number != g_rowNames[i].Number) continue;
        if (g_fired.size() < 32) g_fired.push_back(kRows[i].scene);
        UE_LOGI("story_reactions: runEvent '%ls' -> %s", kRows[i].name, kScenes[kRows[i].scene].id);
        return;
    }
}

// ---- where the bodies are (both roles) ----
bool BodyAt(int slot, ue_wrap::FVector& out) {
    auto& reg = coop::players::Registry::Get();
    void* a = nullptr;
    if (slot == reg.LocalPeerId()) {
        a = reg.Local();
    } else if (slot >= 0 && slot < kMaxPeers) {
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        a = rp ? rp->GetActor() : nullptr;
    }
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
        ue_wrap::FVector me{}, them{};
        void* meA = reg.Local();
        if (meA && R::IsLive(meA) && ue_wrap::engine::TryGetActorLocation(meA, me) && BodyAt(slot, them)) {
            const float dx = me.X - them.X, dy = me.Y - them.Y, dz = me.Z - them.Z;
            near = std::sqrt(dx * dx + dy * dy + dz * dz) <= kHearCm;
        }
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

// VOTVCOOP_EV_TEST=<row or EV_ scene>: that scene, once, 20 s after a world is in, outside the once-memory.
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
            UE_LOGI("story_reactions: VOTVCOOP_EV_TEST -- %s plays %lld s after a world is in (the save's memory "
                    "untouched)", kScenes[g_testScene].id, static_cast<long long>(kTestAfterMs / 1000));
        else
            UE_LOGW("story_reactions: VOTVCOOP_EV_TEST='%s' names no EV_ scene or event row", v);
    }
    std::free(v);
}

// HOST: who reacts to `scene` now -- each live hero in range with a row of their role -- shuffled, and queued.
void Enqueue(int scene, int64_t now, bool test) {
    const Scene& sc = kScenes[scene];
    if (!RowOn()) {
        UE_LOGI("story_reactions: %s -- hero chatter is off, nobody reacts", sc.id);
        return;
    }
    if (!test && coop::story_once::Done(sc.key)) {
        UE_LOGI("story_reactions: %s already played in this save -- quiet", sc.id);
        return;
    }
    // The scene's rows by role (one standalone line per hero).
    std::vector<std::pair<std::string, HC::EventLine>> rows;
    std::vector<int> orders;
    for (int order = 1; order <= kMaxOrder; ++order) {
        HC::EventLine l;
        if (!HC::FindEventLine(sc.id, order, l)) continue;
        if (!l.hasClip) continue;
        rows.emplace_back(l.role, l);
        orders.push_back(order);
    }
    if (rows.empty()) {
        if (!g_noRowsSaid[scene]) {
            g_noRowsSaid[scene] = true;
            UE_LOGI("story_reactions: %s has no clips in chatter.tsv yet -- skipped", sc.id);
        }
        return;
    }
    Reaction r;
    r.scene = scene;
    r.dueAt = now;
    for (int slot = 0; slot < kMaxPeers; ++slot) {
        std::string role;
        float x = 0, y = 0, z = 0;
        if (!HC::HostHero(slot, role, x, y, z)) continue;
        if (!sc.sky) {
            const float dx = x - kBaseX, dy = y - kBaseY, dz = z - kBaseZ;
            if (std::sqrt(dx * dx + dy * dy + dz * dz) > kBaseRangeCm) {
                UE_LOGI("story_reactions: %s -- slot %d (%s) is away from the base, silent", sc.id, slot, role.c_str());
                continue;
            }
        }
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].first != role) continue;
            r.items.push_back({orders[i], slot, role, rows[i].second.durMs});
            break;   // nobody speaks twice per event
        }
    }
    if (r.items.empty()) {
        UE_LOGI("story_reactions: %s -- no hero here with a line, nobody reacts", sc.id);
        return;
    }
    std::shuffle(r.items.begin(), r.items.end(), g_rng);
    if (!test) coop::story_once::Mark(sc.key);
    UE_LOGI("story_reactions: %s queued, %d line(s)%s; %d reaction(s) ahead", sc.id, static_cast<int>(r.items.size()),
            test ? " [test]" : "", static_cast<int>(g_queue.size()));
    g_queue.push_back(std::move(r));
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
    g_freeAt = 0;
    g_worldIn = false;
    g_testDone = false;
    for (bool& b : g_noRowsSaid) b = false;
}

}  // namespace

void Install(coop::net::Session* s) {
    g_session.store(s, std::memory_order_release);
    if (!g_watchInstalled) g_watchInstalled = sg::WatchName(kRowRunEvent, kTagStoryReact, nullptr, &OnRunEventPost);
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
            g_queue.clear();   // the world left: its reactions with it
            g_fired.clear();
            g_testDone = false;
        }
    }
    if (!in) return;
    if (!g_fired.empty()) {
        const std::vector<int> fired = std::move(g_fired);
        g_fired.clear();
        for (int scene : fired) Enqueue(scene, now, false);
    }
    ReadTestEnv();
    if (g_testScene >= 0 && !g_testDone && now - g_worldInAt >= kTestAfterMs) {
        g_testDone = true;
        Enqueue(g_testScene, now, true);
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

}  // namespace coop::story_reactions
