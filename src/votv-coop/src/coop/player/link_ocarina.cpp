// coop/player/link_ocarina.cpp -- Link's ocarina: the slot, the keys, the staff, the song match. See the header.
//
// Templates reused (Kam's template rule): miku_quirks (a hero quirk keyed on the skin prefix, ticked beside it, its
// updateSpeed post watch and RerunUpdateSpeed, a HUD getter read by ui/hud), hero_voice cues (a synced sound at the
// body), vegeta_drop / perfect_cell (one wire kind with an op byte, the host judging a client's request).

#include "coop/player/link_ocarina.h"

#include "coop/comms/chat_feed.h"
#include "coop/input/input_owner.h"
#include "coop/interactables/interactable_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hero_voice.h"
#include "coop/player/link_bag.h"
#include "coop/player/link_ocarina_host.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/skin_effects.h"
#include "coop/player/skin_registry.h"
#include "coop/session/player_handshake.h"
#include "coop/world/link_time_rewind.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/facts/function_row.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace coop::link_ocarina {
namespace {

namespace N  = coop::net;
namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;
using HV = coop::hero_voice::Event;

// miku_quirks and goku_quirks watch updateSpeed too; each watch has its own tag and one skin is worn at a time.
UE_FACT_FN(kRowSpeed, "link_ocarina", L"mainPlayer_C", L"updateSpeed", Declared);
constexpr int kTagSpeed = 0x4C4B5053;  // 'LKPS'

constexpr UINT kSlotKey = 'Q';           // Kam 12-11: Q takes it out and puts it away
constexpr float kFlashS = 1.2f;          // the matched notes flash this long, as OoT
// Kam 12-11: every song plays a burst of its real OoT track (ocmusic<song+1>) once its fanfare (ocsong<song+1>) is over.
// Fanfare lengths in ms (Suns, Storms, Epona, Zelda, Time, Saria, Healing) + a short beat.
constexpr int64_t kSongFanfareMs[7] = {5190, 5360, 7790, 10170, 10220, 6400, 6120};
constexpr int64_t kMusicBeatMs = 150;
// Kam 12-11b: the music is the song's own, so it follows every matched song, whatever the host's effect answers (Zelda's
// Lullaby with no door and the Song of Time with nothing to rewind used to stay silent). A new song replaces it.
// Saria's Song: Link glows soft green for as long as its music plays (the clip's own length; this table when the clip
// is not loaded here -- render_song_music.py's lengths).
constexpr int64_t kMusicFallbackMs[7] = {58774, 45695, 129553, 43783, 73960, 35071, 30065};

// --- songs: OoT's button patterns (decomp general.c), Healing from Majora's Mask --------------------------------------
constexpr Note A = Note::A, D = Note::CDown, Rt = Note::CRight, L = Note::CLeft, U = Note::CUp;
struct SongDef { uint8_t id; Note notes[6]; const char* name; };
constexpr SongDef kSongs[] = {
    {N::kLinkSongSuns,    {Rt, D, U, Rt, D, U}, "Sun's Song"},
    {N::kLinkSongStorms,  {A, D, U, A, D, U},   "Song of Storms"},
    {N::kLinkSongEpona,   {U, L, Rt, U, L, Rt}, "Epona's Song"},
    {N::kLinkSongZelda,   {L, U, Rt, L, U, Rt}, "Zelda's Lullaby"},
    {N::kLinkSongTime,    {Rt, A, D, Rt, A, D}, "Song of Time"},
    {N::kLinkSongSaria,   {D, Rt, L, D, Rt, L}, "Saria's Song"},
    {N::kLinkSongHealing, {L, Rt, D, L, Rt, D}, "Song of Healing"},
};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<N::Session*> g_session{nullptr};
std::atomic<bool> g_isLink{false};   // the window thread reads it to know whether Q is ours
std::atomic<bool> g_outFlag{false};  // the ocarina is out (window thread: whether the note keys are ours)

// The window thread's presses, drained by Tick. 0..4 a note, kActToggle, kActAway.
constexpr int kActToggle = 10, kActAway = 11;
std::mutex g_keyMu;
std::vector<int> g_keys;

// Game-thread state.
bool g_installed = false, g_watchSpeed = false;
bool g_wasLink = false;
bool g_out = false;
void* g_frozenPawn = nullptr;
Note g_buf[8] = {Note::None, Note::None, Note::None, Note::None, Note::None, Note::None, Note::None, Note::None};
int g_count = 0;
int g_matched = -1;
int64_t g_flashUntil = 0;
uint32_t g_seq = 0;
int64_t g_musicAt = 0;          // the song's OoT track burst is due (0: none)
int g_musicSong = 0;            // which song's track
int64_t g_glowUntil = 0;        // Saria's green glow is on until then (0: off)
void* g_glowPawn = nullptr;     // the body it is on
int64_t g_lastTick = 0;

// The HUD's copy, under its own lock (the render thread reads it).
std::mutex g_hudMu;
Hud g_hud;

std::mutex g_dirMu;
std::wstring g_uiDir;
bool g_dirTried = false;

// The movement component's MaxWalkSpeed, resolved from the live class as miku_quirks does.
void* g_cmCls = nullptr;
int32_t g_maxWalk = -1;

void* LocalMe() { return coop::players::Registry::Get().Local(); }

void RerunUpdateSpeed(void* me) {   // the game's own speed pick, so the freeze lands (or lifts) at once
    if (!me || !R::IsLive(me)) return;
    void* fn = R::FindFunction(R::ClassOf(me), L"updateSpeed");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (f.valid()) ue_wrap::Call(me, f);
}

// No walking while the ocarina is out (Kam 12-11): updateSpeed's pick is held at 0 for the own pawn.
void OnSpeedPost(const SG::Call& c) {
    if (!g_out) return;
    void* me = LocalMe();
    if (!me || c.object != me) return;
    void* cm = E::GetCharacterMovementComponent(me);
    if (!cm) return;
    if (R::ClassOf(cm) != g_cmCls) {
        g_cmCls = R::ClassOf(cm);
        g_maxWalk = R::FindPropertyOffset(g_cmCls, L"MaxWalkSpeed");
        UE_LOGI("link_ocarina: movement maxWalk=%d", g_maxWalk);
    }
    if (g_maxWalk < 0) return;
    *reinterpret_cast<float*>(static_cast<uint8_t*>(cm) + g_maxWalk) = 0.f;
}

void PublishHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    g_hud.slotShown = g_wasLink;
    g_hud.playing = g_out;
    for (int i = 0; i < 8; ++i) g_hud.notes[i] = g_buf[i];
    g_hud.count = g_count;
    const int64_t now = NowMs();
    g_hud.flash = g_flashUntil > now ? static_cast<float>(g_flashUntil - now) / (kFlashS * 1000.f) : 0.f;
    g_hud.song = g_matched;
}

void ClearStaff() {
    for (Note& n : g_buf) n = Note::None;
    g_count = 0;
    g_matched = -1;
    g_flashUntil = 0;
}

void GlowOff(const char* why) {
    if (g_glowUntil == 0) return;
    g_glowUntil = 0;
    void* pawn = g_glowPawn;
    g_glowPawn = nullptr;
    coop::hero_voice::PlayEvent(HV::GlowOff);
    if (pawn && R::IsLive(pawn)) coop::skin_effects::SetLinkGlow(pawn, false);
    UE_LOGI("link_ocarina: Saria's glow off (%s)", why);
}

void GlowOn(int64_t now) {
    void* me = LocalMe();
    if (!me) return;
    int ms = coop::hero_voice::WorldClipMs(coop::local_body::LocalSkinName().c_str(), HV::OcMusic, N::kLinkSongSaria);
    if (ms <= 0) ms = static_cast<int>(kMusicFallbackMs[N::kLinkSongSaria]);
    if (g_glowPawn && g_glowPawn != me && R::IsLive(g_glowPawn)) coop::skin_effects::SetLinkGlow(g_glowPawn, false);
    g_glowPawn = me;
    g_glowUntil = now + ms;
    coop::skin_effects::SetLinkGlow(me, true);
    coop::hero_voice::PlayEvent(HV::GlowOn);
    UE_LOGI("link_ocarina: Saria's glow on for %d ms", ms);
}

void TakeOut() {
    if (g_out) return;
    g_out = true;
    g_outFlag.store(true, std::memory_order_release);
    ClearStaff();
    void* me = LocalMe();
    g_frozenPawn = me;
    RerunUpdateSpeed(me);
    UE_LOGI("link_ocarina: the ocarina is out");
}

void PutAway(const char* why) {
    if (!g_out) return;
    g_out = false;
    g_outFlag.store(false, std::memory_order_release);
    ClearStaff();
    void* pawn = g_frozenPawn;
    g_frozenPawn = nullptr;
    RerunUpdateSpeed(pawn);   // the walk speed is the game's again
    UE_LOGI("link_ocarina: the ocarina put away (%s)", why);
}

uint8_t LocalSlot() { return coop::players::Registry::Get().LocalPeerId(); }

bool IsHostHere() {
    N::Session* s = g_session.load(std::memory_order_acquire);
    return !s || !s->running() || s->role() == N::Role::Host;
}

// The door the player looks at, by the door lane's key (Zelda's Lullaby), or empty.
std::wstring LookedAtDoorKey(void* me) {
    for (void* a : {E::ReadMainPlayerHitActor(me), E::ReadMainPlayerLookAtActor(me)}) {
        if (!a || !R::IsLive(a) || !ue_wrap::door::IsDoor(a)) continue;
        std::wstring key = coop::interactable_sync::DoorKey(a);
        if (!key.empty()) return key;
    }
    return std::wstring();
}

void SendRequest(uint8_t song) {
    void* me = LocalMe();
    if (!me) return;
    ue_wrap::FVector p{};
    E::TryGetActorLocation(me, p);
    N::LinkOcarinaPayload pl{};
    pl.op = N::kLinkOpSongRequest;
    pl.song = song;
    pl.slot = LocalSlot();
    pl.x = p.X; pl.y = p.Y; pl.z = p.Z;
    pl.seq = ++g_seq;
    if (song == N::kLinkSongZelda) N::WireKeyFromString(LookedAtDoorKey(me), pl.door);
    if (IsHostHere()) {   // the host (or a game with no session) runs its own songs
        coop::link_ocarina_host::OnSongRequest(LocalSlot(), pl);
        return;
    }
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (s && s->connected()) s->SendReliable(N::ReliableKind::LinkOcarina, &pl, sizeof(pl));
}

void PlayNote(Note n) {
    if (g_flashUntil > NowMs()) return;   // the match flash plays out first, as OoT
    coop::hero_voice::PlayEventPick(HV::OcNote, static_cast<int>(n));
    if (g_count == 8) {
        for (int i = 1; i < 8; ++i) g_buf[i - 1] = g_buf[i];
        g_count = 7;
    }
    g_buf[g_count++] = n;
    if (g_count < 6) return;
    for (const SongDef& s : kSongs) {
        if (std::memcmp(g_buf + g_count - 6, s.notes, sizeof(s.notes)) != 0) continue;
        g_matched = s.id;
        g_flashUntil = NowMs() + static_cast<int64_t>(kFlashS * 1000.f);
        GlowOff("new song");                                  // the last song's music stops with its fanfare
        coop::hero_voice::PlayEventPick(HV::OcSong, s.id);   // the song's fanfare, for everyone near
        g_musicSong = s.id;
        g_musicAt = NowMs() + kSongFanfareMs[s.id < 7 ? s.id : 0] + kMusicBeatMs;
        UE_LOGI("link_ocarina: %s played", s.name);
        SendRequest(s.id);
        return;
    }
}

const char* RefusalText(uint8_t r) {
    switch (r) {
    case N::kLinkResultNotLink:  return "only Link can play it";
    case N::kLinkResultCooldown: return "it needs a moment before it can be played again";
    case N::kLinkResultTooFar:   return "the host doesn't see you there";
    case N::kLinkResultRidden:   return "someone is riding the ATV";
    case N::kLinkResultNothing:  return "nothing answered the song";
    default:                     return "it didn't work";
    }
}

void FindUiDir() {
    if (g_dirTried) return;
    g_dirTried = true;
    std::wstring found;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        const std::wstring d = dir + L"\\link_ocarina\\";
        std::error_code ec;
        if (std::filesystem::exists(d + L"staff_bg@4x.png", ec)) { found = d; break; }
    }
    if (found.empty()) UE_LOGW("link_ocarina: no link_ocarina\\staff_bg@4x.png under LogicMods -- the staff draws plain");
    std::lock_guard<std::mutex> lk(g_dirMu);
    g_uiDir = found;
}

}  // namespace

bool IsLinkSkin(const std::string& skin) { return !skin.empty() && coop::skins::HeroFamily(skin) == "link"; }

const char* SongName(int song) {
    for (const SongDef& s : kSongs)
        if (s.id == song) return s.name;
    return "";
}

std::wstring UiDir() {
    std::lock_guard<std::mutex> lk(g_dirMu);
    return g_uiDir;
}

void Install(N::Session* s) {
    g_session.store(s, std::memory_order_release);
    coop::link_ocarina_host::SetSession(s);
}

void Tick() {
    if (!g_installed) {
        if (!g_watchSpeed) g_watchSpeed = SG::WatchName(kRowSpeed, kTagSpeed, nullptr, &OnSpeedPost);
        g_installed = g_watchSpeed;
    }
    const int64_t now = NowMs();
    g_lastTick = now;
    const bool link = IsLinkSkin(coop::local_body::LocalSkinName());
    g_isLink.store(link, std::memory_order_release);
    if (link != g_wasLink) {   // the hero swap edge (no callback exists: polled, as hero_passives does)
        g_wasLink = link;
        if (!link) PutAway("hero swapped");
        UE_LOGI("link_ocarina: the locked ocarina slot %s", link ? "is shown (Link)" : "is gone");
        if (link) FindUiDir();
    }
    std::vector<int> keys;
    {
        std::lock_guard<std::mutex> lk(g_keyMu);
        keys.swap(g_keys);
    }
    for (int k : keys) {
        if (!link) break;
        if (k == kActToggle) { if (g_out) PutAway("Q"); else TakeOut(); }
        else if (k == kActAway) PutAway("Esc");
        else if (g_out && k >= 0 && k <= 4) PlayNote(static_cast<Note>(k));
    }
    if (g_out) {
        void* me = LocalMe();
        if (!me) PutAway("no body");
        else if (me != g_frozenPawn) { g_frozenPawn = me; RerunUpdateSpeed(me); }   // a new pawn: freeze it too
    }
    if (g_flashUntil != 0 && g_flashUntil <= now) {   // the flash is over: the staff starts clean, as OoT
        ClearStaff();
    }
    if (g_musicAt != 0 && now >= g_musicAt) {
        g_musicAt = 0;
        if (link) {
            coop::hero_voice::PlayEventPick(HV::OcMusic, g_musicSong);
            if (g_musicSong == N::kLinkSongSaria) GlowOn(now);
        }
    }
    if (g_glowUntil != 0) {
        if (!link) GlowOff("hero swapped");
        else if (now >= g_glowUntil) GlowOff("music over");
        else if (void* me = LocalMe(); me && me != g_glowPawn) {   // a new pawn: the glow moves to it
            if (g_glowPawn && R::IsLive(g_glowPawn)) coop::skin_effects::SetLinkGlow(g_glowPawn, false);
            g_glowPawn = me;
            coop::skin_effects::SetLinkGlow(me, true);
        }
    }
    if (!link) g_musicAt = 0;   // a swap before the music: none
    PublishHud();
    coop::link_bag::Tick(link);
    if (IsHostHere()) {
        // The Song of Time's history runs on the host while any player in the session is a Link.
        bool anyLink = link;
        for (int slot = 0; !anyLink && slot < coop::players::kMaxPeers; ++slot)
            if (slot != LocalSlot() && IsLinkSkin(coop::player_handshake::SkinForSlot(slot))) anyLink = true;
        coop::link_time_rewind::Tick(anyLink);
    }
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    if (msg != WM_KEYDOWN || !g_isLink.load(std::memory_order_acquire)) return false;
    const bool repeat = (lParam & (1 << 30)) != 0;
    const bool out = g_outFlag.load(std::memory_order_acquire);
    int act = -1;
    if (wParam == kSlotKey) act = kActToggle;
    else if (out) {
        switch (wParam) {
        case VK_ESCAPE: act = kActAway; break;
        case VK_SPACE:  act = static_cast<int>(Note::A); break;
        case VK_DOWN:   act = static_cast<int>(Note::CDown); break;
        case VK_RIGHT:  act = static_cast<int>(Note::CRight); break;
        case VK_LEFT:   act = static_cast<int>(Note::CLeft); break;
        case VK_UP:     act = static_cast<int>(Note::CUp); break;
        default: break;
        }
    }
    if (act < 0) return false;
    if (!coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam))) return false;   // the console or chat
    if (!repeat) {
        std::lock_guard<std::mutex> lk(g_keyMu);
        if (g_keys.size() < 32) g_keys.push_back(act);
    }
    return true;   // a held key's repeats are swallowed too
}

void OnReliable(const N::LinkOcarinaPayload& p, int senderSlot) {
    if (senderSlot < 0 || senderSlot >= coop::players::kMaxPeers) return;
    N::Session* s = g_session.load(std::memory_order_acquire);
    const bool host = s && s->role() == N::Role::Host;
    switch (p.op) {
    case N::kLinkOpSongRequest:
        if (host) coop::link_ocarina_host::OnSongRequest(static_cast<uint8_t>(senderSlot), p);
        break;
    case N::kLinkOpSongResult:
        if (!host) OnResult(p);
        break;
    case N::kLinkOpHeal:
        if (!host) coop::link_ocarina_host::ApplyHealLocally(p.amount);
        break;
    default:
        break;
    }
}

void OnResult(const N::LinkOcarinaPayload& p) {
    UE_LOGI("link_ocarina: slot %u's %s -> result %u", (unsigned)p.slot, SongName(p.song), (unsigned)p.result);
    if (p.slot != LocalSlot()) return;   // another Link's song: its sounds come as that body's cues
    if (p.result == N::kLinkResultOk) {
        coop::hero_voice::PlayEventPick(HV::OcSparkle, 0);   // the music was queued at the match (PlayNote)
        return;
    }
    coop::hero_voice::PlayEventPick(HV::OcError, 0);
    std::string line = std::string(SongName(p.song)) + ": " + RefusalText(p.result);
    if (p.result == N::kLinkResultCooldown && p.amount > 0.f)
        line += " (" + std::to_string(static_cast<int>(p.amount + 0.99f)) + " s)";
    coop::chat_feed::Push(line, coop::chat_feed::Keep::Transient);
}

void OnDisconnect() {
    PutAway("disconnect");
    g_musicAt = 0;
    GlowOff("disconnect");
    {
        std::lock_guard<std::mutex> lk(g_keyMu);
        g_keys.clear();
    }
    coop::link_ocarina_host::OnDisconnect();
    coop::link_time_rewind::OnDisconnect();
}

Hud GetHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    return g_hud;
}

}  // namespace coop::link_ocarina
