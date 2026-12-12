// coop/player/hero_chatter.cpp -- see coop/player/hero_chatter.h.
//
// Reused (template rule): hero_voice's output, mixer, fall-off, WAV reader and limits (its new chatter path, ChatLoad /
// ChatPlay); perfect_cell's host view of the players (the local body's save_health read, the puppets' streamed health)
// and its Active/Leaving for the Cell lines; the night from daynightcycle's timeZ hour, the rain from weather_rain's
// isRaining read, a caught signal from signal_catch_sync's catch counters, a kill from the host's Npc elements going
// away near a player (element registry snapshot); the subtitle is a transient chat_feed line.

#include "coop/player/hero_chatter.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/interactables/signal_catch_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/skin_registry.h"
#include "coop/save/save_transfer.h"
#include "coop/session/player_handshake.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/perfect_cell.h"
#include "coop/world/vegeta_drop.h"
#include "coop/world/story_reactions.h"
#include "coop/world/weather_rain.h"

#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace coop::hero_chatter {
namespace {

namespace fs = std::filesystem;
namespace N  = coop::net;
namespace HV = coop::hero_voice;
namespace R  = ue_wrap::reflection;
namespace CFG = coop::config;

constexpr int     kMaxPeers = coop::players::kMaxPeers;
constexpr int64_t kCheckMs = 8000;            // the host's look for banter and solos
constexpr int64_t kSampleMs = 1000;           // the host's read of the players and the world edges
constexpr float   kNearCm = 1500.0f;          // "together": every speaker within 15 m of the others
constexpr float   kHearCm = 3000.0f;          // a subtitle is shown within 30 m of the speaker (the voice's range)
constexpr float   kTrackCm = 2000.0f;         // creatures followed for a kill within 20 m of a player
constexpr int64_t kCombatMs = 10000;          // damage this recent: in combat
constexpr int64_t kLineGapMs = 400;           // between one line's end and the next's start
constexpr float   kLowHp = 0.25f;
constexpr float   kLowHpRearm = 0.5f;         // a player back above half may be "low" again
constexpr int     kMaxGoneAtOnce = 3;         // more creatures gone in one read: a world swap, not kills
// The cooldowns (Kam's design), divided by 10 with VOTVCOOP_CHATTER_TEST=1.
constexpr int64_t kSceneCdMs = 20 * 60 * 1000;
constexpr int64_t kHeroCdMs = 90 * 1000;
// Kam 12-11 ("too common and loops"): every scene plays once per save (g_played), and the casual ones (banter, group,
// a solo's idle line) come about half as often: 9-13 min after the last casual scene, never within 5 min of any.
constexpr int64_t kCasualGapMs = 9 * 60 * 1000;
constexpr int64_t kCasualSpreadMs = 4 * 60 * 1000;
constexpr int64_t kAnyGapMs = 5 * 60 * 1000;   // between the end of any chatter scene and the start of the next
constexpr int64_t kSoloMinMs = 10 * 60 * 1000;
constexpr int64_t kSoloMaxMs = 20 * 60 * 1000;
constexpr int64_t kSessionGapMs = 5000;       // no Tick this long: the session ended

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::minstd_rand g_rng{std::random_device{}()};
int Rand(int n) { return n > 1 ? static_cast<int>(g_rng() % static_cast<unsigned>(n)) : 0; }

int g_testEnv = -1;
int64_t Cd(int64_t ms) {
    if (g_testEnv < 0) {
        char* v = nullptr;
        size_t n = 0;
        g_testEnv = (_dupenv_s(&v, &n, "VOTVCOOP_CHATTER_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (g_testEnv) UE_LOGI("hero_chatter: VOTVCOOP_CHATTER_TEST=1 -- every cooldown is 10x shorter");
    }
    return g_testEnv ? ms / 10 : ms;
}

bool RowOn() { return CFG::ResolveFlag(coop::config_registry::rows::hero_chatter); }

// ---- the data (chatter.tsv and friends) ----
// Event: a world event's own script (VEG_*, PK_*, CELL_SECRET*: vegeta_drop; BUU_*: majin_buu -- each plays it through
// FindEventLine), never picked here.
enum class Kind : uint8_t { Banter, Group, Night, Signal, Rain, CellIn, CellOut, LowHp, Kill, Solo, Event };
struct Line {
    std::string scene, role, file, text;
    int order = 0;
    int durMs = 0;
};
struct Scene {
    std::string id;
    Kind kind = Kind::Banter;
    std::vector<std::string> roles;   // everyone in the scene, the lines with no take included
    std::vector<int> lines;           // into g_lines, by order
    int64_t lastAt = 0;               // 0: never
};
struct Role {
    std::string name;     // GOKU
    std::string prefix;   // goku_kakarot (a skin wears the role when its lowercase name starts with this)
};
std::vector<Line> g_lines;
std::vector<Scene> g_scenes;
std::vector<Role> g_roles;
fs::path g_dir;
bool g_loaded = false;
std::unordered_map<std::string, int64_t> g_lineLastAt;   // a solo's situational line ("GK_SOLO#3"): its own cooldown

// ---- once per save (Kam 12-11) ----
// Every scene the host starts is spent for that save, for good: a scene by its id ("GK_HJ_02", "NIGHT_01"), a solo
// line by "<id>#<order>" ("GK_SOLO#1"). Kept in <mod data dir>/hero_chatter_played.txt, one "<save slot, UTF-8>\t<key>"
// line each, keyed on save_transfer::HostSlot (perfect_cell_days.txt's key). A New Game with no slot yet keeps them in
// memory, and they go to the file once the slot is named. When every scene is spent the heroes stay quiet.
std::unordered_set<std::string> g_played;
std::wstring g_playedSlot;
bool g_playedRead = false;

std::wstring PlayedFile() {
    const std::wstring dir = ue_wrap::paths::ModDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\hero_chatter_played.txt";
}

std::vector<std::string> ReadPlayedLines() {
    std::vector<std::string> lines;
    const std::wstring path = PlayedFile();
    if (path.empty()) return lines;
    std::ifstream in(fs::path(path), std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(line);
    }
    return lines;
}

void StorePlayed() {
    const std::wstring path = PlayedFile();
    if (g_playedSlot.empty() || path.empty()) return;
    const std::string key = coop::text::ToUtf8(g_playedSlot) + "\t";
    std::string bytes;
    for (const std::string& l : ReadPlayedLines())
        if (l.compare(0, key.size(), key) != 0) bytes += l + "\n";
    std::vector<std::string> mine(g_played.begin(), g_played.end());
    std::sort(mine.begin(), mine.end());
    for (const std::string& m : mine) bytes += key + m + "\n";
    const coop::atomic_file::Result r = coop::atomic_file::Write(fs::path(path), bytes, coop::atomic_file::Mode::Replace,
                                                                 coop::atomic_file::Sync::ToDisk);
    if (!r.ok())
        UE_LOGW("hero_chatter: the played scenes were not kept on disk (%s)", coop::atomic_file::Describe(r).c_str());
}

// Host, every tick: the save slot named (or named anew) -- read that save's spent scenes. Coming from a New Game
// with no slot, the scenes it spent are kept and written under the new slot (its first save).
void TrackPlayedSlot() {
    const std::wstring& slot = coop::save_transfer::HostSlot();
    if (g_playedRead && slot == g_playedSlot) return;
    const bool carry = g_playedRead && g_playedSlot.empty() && !slot.empty();
    if (!carry) g_played.clear();
    g_playedSlot = slot;
    g_playedRead = true;
    if (slot.empty()) {
        UE_LOGI("hero_chatter: no save slot yet -- the played scenes are kept in memory");
        return;
    }
    const std::string key = coop::text::ToUtf8(slot) + "\t";
    for (const std::string& l : ReadPlayedLines())
        if (l.compare(0, key.size(), key) == 0 && l.size() > key.size()) g_played.insert(l.substr(key.size()));
    UE_LOGI("hero_chatter: save '%ls' has %d scene(s)/line(s) already played -- never again", slot.c_str(),
            static_cast<int>(g_played.size()));
    if (carry) StorePlayed();
}

bool Played(const std::string& key) { return g_played.count(key) != 0; }
void MarkPlayed(const std::string& key) {
    if (!g_played.insert(key).second) return;
    UE_LOGI("hero_chatter: %s played -- spent for this save (%d spent)", key.c_str(), static_cast<int>(g_played.size()));
    StorePlayed();
}

std::vector<std::string> SplitTab(const std::string& s) {
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t t = s.find('\t', at);
        out.push_back(s.substr(at, t == std::string::npos ? std::string::npos : t - at));
        if (t == std::string::npos) break;
        at = t + 1;
    }
    return out;
}

std::vector<std::vector<std::string>> ReadTsv(const fs::path& p) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream f(p, std::ios::binary);
    if (!f) return rows;
    std::string line;
    bool first = true;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {   // the header row (and a UTF-8 byte-order mark)
            first = false;
            continue;
        }
        if (line.empty()) continue;
        rows.push_back(SplitTab(line));
    }
    return rows;
}

std::string Upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}
std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
bool EndsWith(const std::string& s, const char* tail) {
    const size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// A clip name from the table: a bare file name of [A-Za-z0-9_.-] ending in .wav, never a path.
bool SafeFile(const std::string& f) {
    if (f.empty() || f.size() > 64 || !EndsWith(Lower(f), ".wav") || f.find("..") != std::string::npos) return false;
    for (char c : f)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
              c == '.'))
            return false;
    return true;
}

// The kind of a scene, from its name in chatter.tsv (the script's scene titles) only: NIGHT_*, SIGNAL_*, RAIN_*,
// CELL_01 (Cell arrives), CELL_02 (Cell leaves), LOWHP_*, KILL_*, *_SOLO (line 1 idle, 2 night, 3 kill, 4 hurt),
// GROUP_* (every speaker there); anything else is banter between its roles, in line order.
Kind KindOf(const std::string& id) {
    const std::string u = Upper(id);
    if (u.rfind("VEG_", 0) == 0) return Kind::Event;
    if (u.rfind("CELL_SECRET", 0) == 0) return Kind::Event;   // vegeta_drop's Cell secret (Kam 12-11)
    if (u.rfind("BUU_", 0) == 0) return Kind::Event;          // majin_buu's visit (Kam 12-11; BUU_VOICE_TEST too)
    if (u.rfind("EV_", 0) == 0) return Kind::Event;           // story_reactions' story-event lines (Kam 12-12)
    if (u.rfind("PK_", 0) == 0) return Kind::Event;           // vegeta_drop's Piccolo + Krillin visit (Kam 12-11)
    if (u.rfind("HJ_LOADER_", 0) == 0 || u.rfind("HJ_CLAP_", 0) == 0) return Kind::Event;   // hyperion_bots' lines (Kam 12-12)
    if (EndsWith(u, "_FIGHT")) return Kind::Event;            // scare_fights' GOKU_KRAMPUS_FIGHT etc. (Kam 12-12)
    if (u.rfind("TETO_", 0) == 0) return Kind::Event;         // teto_visit's lines (Kam 12-12)
    if (u.rfind("YAM_", 0) == 0 || u.rfind("YD_", 0) == 0) return Kind::Event;   // yamcha_visit's lines (Kam 12-12)
    if (u.rfind("SS_", 0) == 0) return Kind::Event;           // goku_kit's Super Saiyan lines (Kam 12-12)
    if (u.rfind("JT_", 0) == 0) return Kind::Event;           // jack_calls' ECHO calls, Real Jack calls Tim (Kam 12-12)
    if (u.rfind("NIGHT_", 0) == 0) return Kind::Night;
    if (u.rfind("SIGNAL_", 0) == 0) return Kind::Signal;
    if (u.rfind("RAIN_", 0) == 0) return Kind::Rain;
    if (u == "CELL_01") return Kind::CellIn;
    if (u == "CELL_02") return Kind::CellOut;
    if (u.rfind("LOWHP_", 0) == 0) return Kind::LowHp;
    if (u.rfind("KILL_", 0) == 0) return Kind::Kill;
    if (EndsWith(u, "_SOLO")) return Kind::Solo;
    if (u.rfind("GROUP_", 0) == 0) return Kind::Group;
    return Kind::Banter;
}

Scene* SceneById(const std::string& id) {
    for (Scene& s : g_scenes)
        if (s.id == id) return &s;
    return nullptr;
}
Scene& SceneFor(const std::string& id) {
    if (Scene* s = SceneById(id)) return *s;
    Scene s;
    s.id = id;
    s.kind = KindOf(id);
    g_scenes.push_back(std::move(s));
    return g_scenes.back();
}
void AddRole(Scene& s, const std::string& role) {
    if (!role.empty() && std::find(s.roles.begin(), s.roles.end(), role) == s.roles.end()) s.roles.push_back(role);
}

// The folder (LogicMods\<dir>\chatter, multivoid first) and its tables, once per session.
void LoadData() {
    g_loaded = true;
    g_lines.clear();
    g_scenes.clear();
    g_roles.clear();
    g_dir.clear();
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        const fs::path d = fs::path(dir) / L"chatter";
        std::error_code ec;
        if (fs::is_regular_file(d / L"chatter.tsv", ec) && !ec) { g_dir = d; break; }
    }
    if (g_dir.empty()) {
        UE_LOGI("hero_chatter: no chatter\\chatter.tsv in any LogicMods folder -- the heroes stay quiet");
        return;
    }
    for (const auto& r : ReadTsv(g_dir / L"chatter.tsv")) {
        if (r.size() < 6) continue;
        Line l;
        l.scene = r[0];
        l.order = std::atoi(r[1].c_str());
        l.role = Upper(r[2]);
        l.file = r[3];
        l.durMs = std::atoi(r[4].c_str());
        l.text = r[5];
        // An EV_ scene never goes on the wire by name (story_reactions sends "EV#<index>"): it may be longer. Nor do
        // hyperion_bots' HJ_LOADER_ / HJ_CLAP_ scenes (its JackShop Line carries the scene's index).
        const std::string upScene = Upper(l.scene);
        // Nor do the scare fights' *_FIGHT scenes (story_reactions sends them as "EV#<index>" too), nor teto_visit's
        // TETO_* scenes (its StoryEvent carries a scene id; TETO_HELLO_OTHER is 16 characters), nor yamcha_visit's
        // YAM_* / YD_* scenes (the same: a scene id on its StoryEvent), nor goku_kit's SS_* lines (its HeroCue carries
        // the scene's index and the line's order).
        const bool evScene = upScene.rfind("EV_", 0) == 0 || upScene.rfind("HJ_LOADER_", 0) == 0 ||
                             upScene.rfind("HJ_CLAP_", 0) == 0 || EndsWith(upScene, "_FIGHT") ||
                             upScene.rfind("TETO_", 0) == 0 || upScene.rfind("YAM_", 0) == 0 ||
                             upScene.rfind("YD_", 0) == 0 || upScene.rfind("SS_", 0) == 0 ||
                             upScene.rfind("JT_", 0) == 0 ||   // jack_calls' JT_* (its JackShop CallLine carries indexes)
                             // vegeta_drop's VEG_* / CELL_SECRET* (its Line cue carries a scene id + arc, and it looks
                             // VEG_MEET_<HERO>_<NN> up by name here): before this, the 16+ character ones (VEG_MEET_MIKU_01..,
                             // CELL_SECRET_REPLY) were all dropped at load -- 171 WARN lines a load in Kam's 12-12 log.
                             upScene.rfind("VEG_", 0) == 0 || upScene.rfind("CELL_SECRET", 0) == 0;
        // 40 s: Jack's JT_FIRST 9 runs 33.3 s, Goku's YAM_TALK_1 4 26.9 s (Kam's own lines); hero_voice's ChatLoad takes
        // chatter clips that long (its long-clip limit).
        if (l.scene.empty() || (l.scene.size() >= N::kHeroChatSceneMax && !evScene) || l.scene.size() > 48 || l.order < 1 || l.order > 255 ||
            l.role.empty() || !SafeFile(l.file) || l.durMs <= 0 || l.durMs > 40000) {
            UE_LOGW("hero_chatter: chatter.tsv row '%s' %s is malformed -- skipped", r[0].c_str(), r[1].c_str());
            continue;
        }
        g_lines.push_back(std::move(l));
    }
    for (int i = 0; i < static_cast<int>(g_lines.size()); ++i) {
        Scene& s = SceneFor(g_lines[i].scene);
        s.lines.push_back(i);
        AddRole(s, g_lines[i].role);
    }
    // A line with no take still puts its hero in the scene: Goku asking Link to spar needs Link there.
    for (const auto& r : ReadTsv(g_dir / L"missing.tsv"))
        if (r.size() >= 3)
            if (Scene* s = SceneById(r[0])) AddRole(*s, Upper(r[2]));
    for (Scene& s : g_scenes)
        std::sort(s.lines.begin(), s.lines.end(), [](int a, int b) { return g_lines[a].order < g_lines[b].order; });
    for (const auto& r : ReadTsv(g_dir / L"roles.tsv"))
        if (r.size() >= 2 && !r[0].empty() && !r[1].empty()) g_roles.push_back({Upper(r[0]), Lower(r[1])});
    if (g_roles.empty())   // the export's own table
        g_roles = {{"GOKU", "goku_kakarot"}, {"MIKU", "hatsune_miku"}, {"JACK", "bl2_handsomejack"}, {"LINK", "oot_link"}};
    // One clip now, so hero_voice opens its output before the first line is due (the rest load as they are cued).
    if (!g_lines.empty()) HV::ChatLoad(g_lines.front().file, (g_dir / fs::path(g_lines.front().file)).wstring());
    UE_LOGI("hero_chatter: %d line(s) in %d scene(s), %d hero role(s) from %ls", static_cast<int>(g_lines.size()),
            static_cast<int>(g_scenes.size()), static_cast<int>(g_roles.size()), g_dir.wstring().c_str());
}

const Line* FindLine(const std::string& scene, int order) {
    for (const Line& l : g_lines)
        if (l.order == order && l.scene == scene) return &l;
    return nullptr;
}

std::string RoleOfSkin(const std::string& skin) {
    if (skin.empty() || coop::skins::HeroFamily(skin).empty()) return {};
    const std::string low = Lower(skin);
    for (const Role& r : g_roles)
        if (low.rfind(r.prefix, 0) == 0) return r.name;
    return {};
}

std::string HeroName(const std::string& role) {
    if (role == "GOKU") return "Goku";
    if (role == "MIKU") return "Miku";
    if (role == "JACK") return "Handsome Jack";
    if (role == "LINK") return "Link";
    std::string n = Lower(role);
    if (!n.empty() && n[0] >= 'a' && n[0] <= 'z') n[0] = static_cast<char>(n[0] - 'a' + 'A');
    return n;
}

// ---- where the bodies are (both roles) ----
struct Pt { float x = 0, y = 0, z = 0; };
float Dist(const Pt& a, const Pt& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
bool PlaceOf(void* actor, Pt& out) {
    ue_wrap::FVector v{};
    if (!actor || !ue_wrap::engine::TryGetActorLocation(actor, v)) return false;
    if (!std::isfinite(v.X) || !std::isfinite(v.Y) || !std::isfinite(v.Z)) return false;
    out = {v.X, v.Y, v.Z};
    return true;
}
// Peer slot `slot`'s body here: this player's own, or that slot's puppet.
bool BodyAt(int slot, Pt& out) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) && PlaceOf(me, out);
    }
    if (slot < 0 || slot >= kMaxPeers) return false;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) && PlaceOf(a, out);
}

// The local body's health fraction: perfect_cell's read (save_health / save_maxHealth on the player class).
bool LocalHealthFrac(void* me, float& frac) {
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
    float hp = 0.f, mx = 0.f;
    std::memcpy(&hp, static_cast<const uint8_t*>(me) + s_h, sizeof(hp));
    std::memcpy(&mx, static_cast<const uint8_t*>(me) + s_m, sizeof(mx));
    if (!std::isfinite(hp) || !std::isfinite(mx) || !(mx > 0.f)) return false;
    frac = hp / mx;
    return true;
}

// ---- playing a line (both roles) ----
void PlayLine(const Line& l, int slot) {
    auto& reg = coop::players::Registry::Get();
    const bool local = slot == reg.LocalPeerId();
    const int ms = HV::ChatLoad(l.file, (g_dir / fs::path(l.file)).wstring());
    if (ms < 0) {
        UE_LOGW("hero_chatter: %s line %d has no playable clip (%s) -- skipped here", l.scene.c_str(), l.order,
                l.file.c_str());
        return;
    }
    const bool played = HV::ChatPlay(l.file, slot, local);
    // The subtitle: for the speaker and anyone within earshot.
    bool near = local;
    if (!near) {
        Pt me{}, them{};
        void* meA = reg.Local();
        near = meA && PlaceOf(meA, me) && BodyAt(slot, them) && Dist(me, them) <= kHearCm;
    }
    if (near) coop::chat_feed::Push(HeroName(l.role) + ": " + l.text, coop::chat_feed::Keep::Transient);
    UE_LOGI("hero_chatter: %s line %d by %s (slot %d)%s%s", l.scene.c_str(), l.order, l.role.c_str(), slot,
            played ? "" : " -- not heard here (hero voices off, or the output not ready)", near ? "" : ", too far to subtitle");
}

// ---- the host ----
struct Player {
    bool live = false;           // in the world, health above zero
    bool dead = false;           // health at zero (not merely gone)
    bool seen = false;
    std::string role;            // the hero role worn, or empty
    Pt at{};
    float frac = 1.f;
    int64_t lastHurtAt = 0;
    int64_t lastSpokeAt = 0;
    int64_t nextSoloAt = 0;      // 0: not armed yet
    bool lowSaid = false;        // under 25% already spoken for
};
Player g_p[kMaxPeers];

struct Step { int line; int slot; };
struct Conv {
    bool on = false;
    int scene = -1;
    bool banter = false;
    bool casual = false;   // banter, group or a solo's idle line: re-arms the casual clock when it ends
    std::vector<Step> steps;
    size_t next = 0;
    int64_t nextAt = 0;
};
Conv g_conv;

std::atomic<N::Session*> g_session{nullptr};
int64_t g_lastTickMs = 0;
int64_t g_nextCheck = 0, g_nextSample = 0;
int64_t g_nextCasualAt = 0;    // 0: armed at the first look; the next casual scene no sooner than this
int64_t g_lastAnyEnd = 0;      // the end of the last chatter scene of any kind
bool g_allSpentSaid = false;
int g_prevHour = -1;
int g_prevRain = -1;
int g_prevCell = -1, g_prevLeave = -1;
uint64_t g_prevCatches = UINT64_MAX;
std::unordered_map<uint32_t, Pt> g_npcNear;   // host Npc elements within kTrackCm of a player at the last read

bool IsHost() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->role() == N::Role::Host;
}

void Send(const Line* l, int slot, const std::string& scene, int order) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    N::HeroChatPayload p{};
    const std::string& id = l ? l->scene : scene;
    std::memcpy(p.scene, id.c_str(), std::min(id.size(), sizeof(p.scene) - 1));
    p.order = static_cast<uint8_t>(order);
    p.speaker = static_cast<uint8_t>(slot);
    s->SendReliable(N::ReliableKind::HeroChat, &p, sizeof(p));
}

int SlotOfRole(const std::string& role) {
    for (int i = 0; i < kMaxPeers; ++i)
        if (g_p[i].live && g_p[i].role == role) return i;
    return -1;
}
bool Alone(int slot) {
    for (int i = 0; i < kMaxPeers; ++i)
        if (i != slot && g_p[i].live && Dist(g_p[i].at, g_p[slot].at) <= kNearCm) return false;
    return true;
}
bool HeroRested(int slot, int64_t now) {
    return g_p[slot].lastSpokeAt == 0 || now - g_p[slot].lastSpokeAt >= Cd(kHeroCdMs);
}
bool SceneRested(const Scene& s, int64_t now) { return s.lastAt == 0 || now - s.lastAt >= Cd(kSceneCdMs); }
const Scene* SoloOf(const std::string& role) {
    for (const Scene& s : g_scenes)
        if (s.kind == Kind::Solo && !s.lines.empty() && g_lines[s.lines.front()].role == role) return &s;
    return nullptr;
}
// Every solo scene of `role`, in their order: <HERO>_SOLO first, then <HERO>_02_SOLO, _03_SOLO ... (shorter id first,
// then by name).
std::vector<const Scene*> SolosOf(const std::string& role) {
    std::vector<const Scene*> out;
    for (const Scene& s : g_scenes)
        if (s.kind == Kind::Solo && !s.lines.empty() && g_lines[s.lines.front()].role == role) out.push_back(&s);
    std::sort(out.begin(), out.end(), [](const Scene* a, const Scene* b) {
        return a->id.size() != b->id.size() ? a->id.size() < b->id.size() : a->id < b->id;
    });
    return out;
}
int SoloLine(const Scene& s, int order) {
    for (int li : s.lines)
        if (g_lines[li].order == order) return li;
    return -1;
}

// Nothing new within kAnyGapMs of the last scene's end (a situation keeps its own trigger, but waits this gap).
bool AnyGapOk(int64_t now) { return g_lastAnyEnd == 0 || now - g_lastAnyEnd >= Cd(kAnyGapMs); }

void Begin(Scene& s, std::vector<Step> steps, int64_t now, const char* why) {
    if (steps.empty()) return;
    s.lastAt = now;
    if (s.kind != Kind::Solo) MarkPlayed(s.id);   // a solo is spent line by line (TrySolo)
    g_conv = Conv{};
    g_conv.on = true;
    g_conv.scene = static_cast<int>(&s - g_scenes.data());
    g_conv.banter = s.kind == Kind::Banter || s.kind == Kind::Group;
    g_conv.casual = g_conv.banter || (s.kind == Kind::Solo && !steps.empty() && g_lines[steps.front().line].order == 1);
    g_conv.steps = std::move(steps);
    g_conv.nextAt = now;
    UE_LOGI("hero_chatter: scene %s begins (%s), %d line(s)", s.id.c_str(), why, static_cast<int>(g_conv.steps.size()));
}

// One line of `s` by a present hero who has rested: line `preferOrder` when its hero is here, else any. -1: none.
int PickLine(const Scene& s, int64_t now, int preferOrder, const std::vector<int>* allowedSlots = nullptr) {
    std::vector<int> ok;
    for (int li : s.lines) {
        const int slot = SlotOfRole(g_lines[li].role);
        if (slot < 0 || !HeroRested(slot, now)) continue;
        if (allowedSlots && std::find(allowedSlots->begin(), allowedSlots->end(), slot) == allowedSlots->end()) continue;
        if (g_lines[li].order == preferOrder) return li;
        ok.push_back(li);
    }
    return ok.empty() ? -1 : ok[Rand(static_cast<int>(ok.size()))];
}

// A solo hero's situational line (2 night, 3 kill, 4 hurt): its own 20 min cooldown. True when it began.
bool TrySolo(int slot, int order, int64_t now, const char* why) {
    if (slot < 0 || g_conv.on || !HeroRested(slot, now) || !AnyGapOk(now)) return false;
    // The hero's first solo scene whose line `order` is not spent yet (<HERO>_SOLO, then <HERO>_02_SOLO, ...).
    const Scene* so = nullptr;
    int li = -1;
    std::string key;
    for (const Scene* c : SolosOf(g_p[slot].role)) {
        const int cl = SoloLine(*c, order);
        if (cl < 0) continue;
        const std::string ck = c->id + "#" + std::to_string(order);
        if (Played(ck)) continue;   // once per save
        so = c;
        li = cl;
        key = ck;
        break;
    }
    if (!so) return false;
    if (order != 1) {   // the situational line's cooldown is the hero's, across all their solo scenes
        const std::string cdKey = g_p[slot].role + "#" + std::to_string(order);
        auto it = g_lineLastAt.find(cdKey);
        if (it != g_lineLastAt.end() && now - it->second < Cd(kSceneCdMs)) return false;
        g_lineLastAt[cdKey] = now;
    }
    Scene& s = g_scenes[static_cast<size_t>(so - g_scenes.data())];
    const int64_t keepLast = s.lastAt;   // a solo scene's own cooldown is the line's, not the scene's
    Begin(s, {{li, slot}}, now, why);
    s.lastAt = keepLast;
    MarkPlayed(key);
    return true;
}

// The rested scenes of `kind`, in a random order (each is tried in turn, not one random pick).
std::vector<Scene*> RestedOf(Kind kind, int64_t now) {
    std::vector<Scene*> cands;
    for (Scene& s : g_scenes)
        if (s.kind == kind && !s.lines.empty() && SceneRested(s, now) && !Played(s.id)) cands.push_back(&s);
    std::shuffle(cands.begin(), cands.end(), g_rng);
    return cands;
}

// A one-line situation scene (LowHp, Kill): one line by a hero who is here. True when it began.
bool TrySituation(Kind kind, int64_t now, const char* why, const std::vector<int>* allowedSlots = nullptr) {
    if (g_conv.on) {
        UE_LOGI("hero_chatter: %s while a conversation runs -- nothing said", why);
        return false;
    }
    if (!AnyGapOk(now)) {
        UE_LOGI("hero_chatter: %s within %llds of the last scene -- nothing said", why,
                static_cast<long long>(Cd(kAnyGapMs) / 1000));
        return false;
    }
    for (Scene* s : RestedOf(kind, now)) {
        const int li = PickLine(*s, now, 1, allowedSlots);
        if (li < 0) continue;
        Begin(*s, {{li, SlotOfRole(g_lines[li].role)}}, now, why);
        return true;
    }
    return false;
}

// A paired situation scene (Night, Signal, Rain, CellIn, CellOut), built like banter: every line, in order, whose
// hero is here, rested and within kNearCm of the scene's first such speaker; an absent hero's lines are skipped.
// `minSpeakers`: the distinct heroes it needs (Night: 2, else its solo line speaks). True when it began.
bool TryPaired(Kind kind, int64_t now, const char* why, int minSpeakers = 1) {
    if (g_conv.on) {
        UE_LOGI("hero_chatter: %s while a conversation runs -- nothing said", why);
        return false;
    }
    if (!AnyGapOk(now)) {
        UE_LOGI("hero_chatter: %s within %llds of the last scene -- nothing said", why,
                static_cast<long long>(Cd(kAnyGapMs) / 1000));
        return false;
    }
    for (Scene* s : RestedOf(kind, now)) {
        std::vector<Step> steps;
        std::vector<int> speakers;
        int anchor = -1;
        for (int li : s->lines) {
            const int slot = SlotOfRole(g_lines[li].role);
            if (slot < 0 || !HeroRested(slot, now)) continue;
            if (anchor < 0) anchor = slot;
            else if (Dist(g_p[slot].at, g_p[anchor].at) > kNearCm) continue;
            steps.push_back({li, slot});
            if (std::find(speakers.begin(), speakers.end(), slot) == speakers.end()) speakers.push_back(slot);
        }
        if (steps.empty() || static_cast<int>(speakers.size()) < minSpeakers) continue;
        Begin(*s, std::move(steps), now, why);
        return true;
    }
    return false;
}

void HostSample(int64_t now) {
    auto& reg = coop::players::Registry::Get();
    const int localSlot = reg.LocalPeerId();
    for (int i = 0; i < kMaxPeers; ++i) {
        Player& p = g_p[i];
        bool live = false;
        bool dead = false;
        float frac = 1.f;
        Pt at{};
        std::string skin;
        if (i == localSlot) {
            void* me = reg.Local();
            if (me && R::IsLive(me) && PlaceOf(me, at)) {
                if (!LocalHealthFrac(me, frac)) frac = 1.f;
                live = frac > 0.f;
                dead = !live;
                skin = coop::local_body::LocalSkinName();
            }
        } else {
            const coop::players::PuppetLife life = reg.LifeOf(static_cast<uint8_t>(i));
            dead = life == coop::players::PuppetLife::Dead;
            coop::RemotePlayer* rp = life == coop::players::PuppetLife::Alive ? reg.Puppet(static_cast<uint8_t>(i)) : nullptr;
            void* a = rp ? rp->GetActor() : nullptr;
            if (a && R::IsLive(a) && PlaceOf(a, at)) {
                frac = rp->GetHealth();
                live = frac > 0.f;
                dead = !live;
                skin = coop::player_handshake::SkinForSlot(i);
            }
        }
        if (!live) {
            const int64_t spoke = p.lastSpokeAt;
            p = Player{};
            p.lastSpokeAt = spoke;
            p.dead = dead;
            continue;
        }
        if (p.seen && frac < p.frac - 0.005f) p.lastHurtAt = now;
        const std::string role = RoleOfSkin(skin);
        if (role != p.role) p.nextSoloAt = 0;
        p.role = role;
        p.at = at;
        p.live = true;
        p.seen = true;
        // A hero who just fell under a quarter: a nearby hero speaks to them, or alone, their own hurt line.
        const bool low = frac < kLowHp;
        if (!low && frac >= kLowHpRearm) p.lowSaid = false;
        const bool wasHigh = p.frac >= kLowHp;
        p.frac = frac;
        if (low && !p.lowSaid && wasHigh) {
            p.lowSaid = true;
            std::vector<int> near;
            for (int j = 0; j < kMaxPeers; ++j)
                if (j != i && g_p[j].live && !g_p[j].role.empty() && Dist(g_p[j].at, at) <= kNearCm) near.push_back(j);
            if (!near.empty()) TrySituation(Kind::LowHp, now, "a player under 25% with a hero near", &near);
            else if (!p.role.empty() && Alone(i)) TrySolo(i, 4, now, "hurt alone");
        }
    }
}

// Night: the hour, read once a second, going from the day (06:00-19:59) to 20:00-23:59. A jump that lands there
// (a short sleep from the evening) still counts; one that lands past midnight (a sleep through the night) says nothing.
void HostNight(int64_t now) {
    int32_t h = 0, m = 0, d = 0;
    if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) return;
    const int prev = g_prevHour;
    g_prevHour = h;
    if (prev < 0 || !(prev >= 6 && prev < 20) || !(h >= 20)) return;
    if (TryPaired(Kind::Night, now, "nightfall", 2)) return;
    // No night scene has two heroes here: a hero says their own solo night line (one alone first).
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < kMaxPeers; ++i)
            if (g_p[i].live && !g_p[i].role.empty() && (pass == 1 || Alone(i)) && TrySolo(i, 2, now, "nightfall solo"))
                return;
}

void HostRain(int64_t now) {
    bool found = false;
    const bool rain = coop::weather_rain::ReadLocalIsRaining(&found);
    if (!found) return;
    const int prev = g_prevRain;
    g_prevRain = rain ? 1 : 0;
    if (prev == 0 && rain) TryPaired(Kind::Rain, now, "rain");
}

void HostSignal(int64_t now) {
    const uint64_t n = coop::signal_catch_sync::LocalCatchesRelayed() + coop::signal_catch_sync::AttributedCatchesRelayed();
    const uint64_t prev = g_prevCatches;
    g_prevCatches = n;
    if (prev != UINT64_MAX && n > prev) TryPaired(Kind::Signal, now, "a signal caught");
}

void HostCell(int64_t now) {
    const int on = coop::perfect_cell::Active() ? 1 : 0;
    const int leave = coop::perfect_cell::Leaving() ? 1 : 0;
    if (g_prevCell == 0 && on) TryPaired(Kind::CellIn, now, "Perfect Cell arrived");
    if (g_prevLeave == 0 && leave) TryPaired(Kind::CellOut, now, "Perfect Cell leaves");
    g_prevCell = on;
    g_prevLeave = leave;
}

// A kill witnessed: a host creature (an Npc element) that stood within 20 m of a player is gone, and where it was
// is within 15 m of one. A creature that walks out of range is dropped from the watch, not counted.
void HostKills(int64_t now) {
    std::vector<coop::element::Registry::ActorIdPair> pairs;
    coop::element::Registry::Get().SnapshotActorsByType(coop::element::ElementType::Npc, pairs);
    std::unordered_set<uint32_t> liveIds;
    std::unordered_map<uint32_t, Pt> near;
    for (const auto& pr : pairs) {
        if (pr.mirror || !pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        const uint32_t id = static_cast<uint32_t>(pr.id);
        liveIds.insert(id);
        Pt at{};
        if (!PlaceOf(pr.actor, at)) continue;
        for (int i = 0; i < kMaxPeers; ++i)
            if (g_p[i].live && Dist(g_p[i].at, at) <= kTrackCm) { near[id] = at; break; }
    }
    std::vector<Pt> gone;
    for (const auto& [id, at] : g_npcNear)
        if (!liveIds.count(id)) gone.push_back(at);
    g_npcNear = std::move(near);
    if (gone.empty() || static_cast<int>(gone.size()) > kMaxGoneAtOnce) return;
    for (const Pt& k : gone) {
        std::vector<int> heroes;
        int players = 0;
        for (int i = 0; i < kMaxPeers; ++i) {
            if (!g_p[i].live || Dist(g_p[i].at, k) > kNearCm) continue;
            ++players;
            if (!g_p[i].role.empty()) heroes.push_back(i);
        }
        if (heroes.empty()) continue;
        if (players >= 2) {
            if (TrySituation(Kind::Kill, now, "a kill witnessed", &heroes)) return;
        } else if (TrySolo(heroes.front(), 3, now, "a kill alone")) {
            return;
        }
    }
}

// The next casual scene: kCasualGapMs + up to kCasualSpreadMs after `from`, and logged.
void ArmCasual(int64_t from, int64_t now, const char* why) {
    g_nextCasualAt = from + Cd(kCasualGapMs) + Rand(static_cast<int>(Cd(kCasualSpreadMs)) + 1);
    UE_LOGI("hero_chatter: next casual scene no sooner than %llds from now (%s); any scene no sooner than %llds",
            static_cast<long long>((g_nextCasualAt - now) / 1000), why,
            static_cast<long long>(std::max<int64_t>(0, g_lastAnyEnd == 0 ? 0 : g_lastAnyEnd + Cd(kAnyGapMs) - now) / 1000));
}
bool CasualDue(int64_t now) { return !g_conv.on && g_nextCasualAt != 0 && now >= g_nextCasualAt && AnyGapOk(now); }

// Every casual scene and solo line this save has: spent. Logged once; the heroes then stay quiet (no loop).
void NoteAllSpent() {
    if (g_allSpentSaid) return;
    for (const Scene& s : g_scenes) {
        if (s.lines.empty() || s.kind == Kind::Event) continue;
        if (s.kind == Kind::Solo) {
            for (int li : s.lines)
                if (!Played(s.id + "#" + std::to_string(g_lines[li].order))) return;
        } else if (!Played(s.id)) {
            return;
        }
    }
    g_allSpentSaid = true;
    UE_LOGI("hero_chatter: every scene has played on this save -- the heroes stay quiet now");
}

void HostBanter(int64_t now) {
    if (!CasualDue(now)) return;
    std::vector<std::pair<Scene*, std::vector<int>>> ok;
    for (Scene& s : g_scenes) {
        if ((s.kind != Kind::Banter && s.kind != Kind::Group) || s.lines.empty() || s.roles.size() < 2 ||
            !SceneRested(s, now) || Played(s.id))
            continue;
        std::vector<int> slots;
        bool fits = true;
        for (const std::string& r : s.roles) {
            const int slot = SlotOfRole(r);
            if (slot < 0 || !HeroRested(slot, now) || (g_p[slot].lastHurtAt != 0 && now - g_p[slot].lastHurtAt < kCombatMs)) {
                fits = false;
                break;
            }
            slots.push_back(slot);
        }
        for (size_t a = 0; fits && a < slots.size(); ++a)
            for (size_t b = a + 1; fits && b < slots.size(); ++b)
                if (Dist(g_p[slots[a]].at, g_p[slots[b]].at) > kNearCm) fits = false;
        if (fits) ok.emplace_back(&s, slots);
    }
    if (ok.empty()) return;
    Scene& s = *ok[Rand(static_cast<int>(ok.size()))].first;
    std::vector<Step> steps;
    for (int li : s.lines) steps.push_back({li, SlotOfRole(g_lines[li].role)});
    Begin(s, std::move(steps), now, "heroes together");
}

void HostSolos(int64_t now) {
    for (int i = 0; i < kMaxPeers; ++i) {
        Player& p = g_p[i];
        if (!p.live || p.role.empty() || !SoloOf(p.role)) continue;
        if (p.nextSoloAt == 0) {
            p.nextSoloAt = now + Cd(kSoloMinMs) + Rand(static_cast<int>(Cd(kSoloMaxMs - kSoloMinMs)) + 1);
            continue;
        }
        if (now < p.nextSoloAt || !CasualDue(now) || !Alone(i)) continue;   // not alone: it waits until they are
        if (TrySolo(i, 1, now, "alone a while")) {
            p.nextSoloAt = now + Cd(kSoloMinMs) + Rand(static_cast<int>(Cd(kSoloMaxMs - kSoloMinMs)) + 1);
            return;
        }
    }
}

void EndConv(int64_t now, const char* why) {
    if (!g_conv.on) return;
    const bool casual = g_conv.casual;
    UE_LOGI("hero_chatter: scene %s ends (%s)",
            g_conv.scene >= 0 && g_conv.scene < static_cast<int>(g_scenes.size()) ? g_scenes[g_conv.scene].id.c_str() : "?",
            why);
    g_conv = Conv{};
    g_lastAnyEnd = now;
    if (casual) {
        ArmCasual(now, now, "a casual scene ended");
    } else {
        UE_LOGI("hero_chatter: next scene of any kind no sooner than %llds from now; next casual in %llds",
                static_cast<long long>(Cd(kAnyGapMs) / 1000),
                static_cast<long long>(std::max<int64_t>(Cd(kAnyGapMs), g_nextCasualAt - now) / 1000));
    }
    NoteAllSpent();
}

void HostRunConv(int64_t now) {
    if (!g_conv.on) return;
    // A speaker of this conversation died (or left the world): it ends here, and every peer's line stops.
    for (const Step& st : g_conv.steps) {
        if (st.slot >= 0 && st.slot < kMaxPeers && g_p[st.slot].dead) {
            HV::ChatStop();
            Send(nullptr, 0, g_scenes[g_conv.scene].id, 0);
            EndConv(now, "a speaker died");
            return;
        }
    }
    // Kam 12-12 "if Jack is talking it takes Priority": while a Jack call rings or runs, the scene's next line waits (a
    // situation that came up meanwhile begins and waits too), and goes on after the call.
    if (coop::jack_calls::HostCallBusy()) {
        if (g_conv.nextAt < now) g_conv.nextAt = now;
        return;
    }
    while (g_conv.on && now >= g_conv.nextAt) {
        if (g_conv.next >= g_conv.steps.size()) {
            EndConv(now, "played out");
            return;
        }
        const Step st = g_conv.steps[g_conv.next++];
        const Line& l = g_lines[st.line];
        // The speaker left, or took another skin: the line is skipped.
        if (st.slot < 0 || st.slot >= kMaxPeers || !g_p[st.slot].live || g_p[st.slot].role != l.role) {
            UE_LOGI("hero_chatter: %s line %d skipped -- %s is not here", l.scene.c_str(), l.order, l.role.c_str());
            continue;
        }
        std::error_code ec;
        if (!fs::is_regular_file(g_dir / fs::path(l.file), ec) || ec) {
            UE_LOGI("hero_chatter: %s line %d skipped -- no clip %s", l.scene.c_str(), l.order, l.file.c_str());
            continue;
        }
        g_p[st.slot].lastSpokeAt = now;
        Send(&l, st.slot, l.scene, l.order);
        if (RowOn()) PlayLine(l, st.slot);
        g_conv.nextAt = now + l.durMs + kLineGapMs;
    }
}

void ResetAll() {
    for (Player& p : g_p) p = Player{};
    g_conv = Conv{};
    g_nextCheck = g_nextSample = 0;
    g_nextCasualAt = 0;
    g_lastAnyEnd = 0;
    g_allSpentSaid = false;
    g_playedRead = false;   // the next world's save slot is read afresh (TrackPlayedSlot)
    g_prevHour = -1;
    g_prevRain = -1;
    g_prevCell = g_prevLeave = -1;
    g_prevCatches = UINT64_MAX;
    g_npcNear.clear();
    g_lineLastAt.clear();
    for (Scene& s : g_scenes) s.lastAt = 0;
    g_loaded = false;
}

}  // namespace

void SetSession(coop::net::Session* s) { g_session.store(s, std::memory_order_release); }

bool FindEventLine(const std::string& scene, int order, EventLine& out) {
    UE_ASSERT_GAME_THREAD("hero_chatter::FindEventLine");
    if (!g_loaded) LoadData();
    const Line* l = FindLine(scene, order);
    if (!l) return false;
    out.role = l->role;
    out.file = l->file;
    out.text = l->text;
    out.path = (g_dir / fs::path(l->file)).wstring();
    out.durMs = l->durMs;
    std::error_code ec;
    out.hasClip = fs::is_regular_file(g_dir / fs::path(l->file), ec) && !ec;
    return true;
}

void Tick() {
    UE_ASSERT_GAME_THREAD("hero_chatter::Tick");
    const int64_t now = NowMs();
    if (g_lastTickMs != 0 && now - g_lastTickMs > kSessionGapMs) ResetAll();
    g_lastTickMs = now;
    if (!g_loaded) LoadData();
    if (!IsHost() || g_lines.empty()) return;
    if (!coop::players::Registry::Get().Local()) return;   // no world in yet
    TrackPlayedSlot();
    if (now >= g_nextSample) {
        g_nextSample = now + kSampleMs;
        const bool on = RowOn();
        HostSample(now);   // the players are read with the row off too, so turning it on starts from the truth
        if (HV::StoryActive()) {
            // A story event (Vegeta's visit, Perfect Cell's) owns the voices (hero_voice's story priority): a running
            // scene stops on every peer (ChatStop never cuts the event's own lines) and no new one starts until it ends.
            if (g_conv.on) {
                HV::ChatStop();
                Send(nullptr, 0, g_scenes[g_conv.scene].id, 0);
                EndConv(now, "a story event");
            }
        } else if (on) {
            if (!coop::story_reactions::Busy()) {   // a story-event reaction plays first (the Jigsaw rule)
                HostNight(now);
                HostRain(now);
                HostSignal(now);
                HostCell(now);
                HostKills(now);
            }
        } else if (g_conv.on) {
            EndConv(now, "hero_chatter turned off");
        }
        if (g_nextCasualAt == 0) ArmCasual(now, now, "the world came in");   // the first casual scene waits one gap
    }
    if (now >= g_nextCheck) {
        g_nextCheck = now + kCheckMs;
        // Kam 12-12: a Jack call rings or runs -- no casual scene starts (it is due again after the call).
        if (RowOn() && !HV::StoryActive() && !coop::story_reactions::Busy() && !coop::jack_calls::HostCallBusy()) {
            HostBanter(now);
            HostSolos(now);
        }
    }
    HostRunConv(now);
}

void OnCue(const coop::net::HeroChatPayload& p) {
    UE_ASSERT_GAME_THREAD("hero_chatter::OnCue");
    if (coop::story_reactions::IsCue(p)) {   // a story-event reaction line ("EV#<scene>"): its own aside path
        coop::story_reactions::OnCue(p);
        return;
    }
    if (IsHost()) return;   // the host plays its own lines as it sends them
    if (p.order == 0) {
        HV::ChatStop();
        return;
    }
    if (!RowOn()) return;
    if (!g_loaded) LoadData();
    char id[N::kHeroChatSceneMax + 1] = {};
    std::memcpy(id, p.scene, N::kHeroChatSceneMax);
    const Line* l = FindLine(id, p.order);
    if (!l) {
        UE_LOGW("hero_chatter: the host's line %s %u is not in this chatter.tsv -- skipped", id,
                static_cast<unsigned>(p.order));
        return;
    }
    if (p.speaker >= kMaxPeers) return;
    PlayLine(*l, p.speaker);
}

bool Busy() { return IsHost() && g_conv.on; }

bool HostHero(int slot, std::string& role, float& x, float& y, float& z) {
    if (!IsHost() || slot < 0 || slot >= kMaxPeers) return false;
    const Player& p = g_p[slot];
    if (!p.live || p.role.empty()) return false;
    role = p.role;
    x = p.at.x;
    y = p.at.y;
    z = p.at.z;
    return true;
}

}  // namespace coop::hero_chatter
