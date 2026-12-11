// coop/interactables/radio_link_sync.cpp -- see coop/interactables/radio_link_sync.h.
//
// Template: coop/interactables/tv_link_sync (the television's web video): the same openLink post watch, prop-key
// addressing, parked tracks for a joiner, catch-up seek and Custom Content check. What is the radio's own: a track
// is a file of each peer's radio folder named alone, and the radio picks its next track itself (`fin`), so the host
// alone picks: a client's pick, skip, pause or resume is a request to the host, and the host sends every peer what
// its own radio took, sequence-stamped per radio.

#include "coop/interactables/radio_link_sync.h"

#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/interactables/radio_songs.h"
#include "coop/items/radio_item.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "l10n/l10n.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/music_radio.h"
#include "ue_wrap/devices/tv.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/game_rules.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace coop::radio_link_sync {
namespace {

namespace SG = ue_wrap::script_gate;
namespace MR = ue_wrap::music_radio;
namespace TV = ue_wrap::tv;  // the struct_tv call and the player verbs, which serve the radio as well
namespace N  = coop::net;

UE_FACT_FN(kRowOpenLink, "radio_link_sync", L"prop_radio_internet_C", L"openLink", Declared);
UE_FACT_FN(kRowFin, "radio_link_sync", L"prop_radio_internet_C", L"fin", Declared);
UE_FACT_FN(kRowPlayClicked, "radio_link_sync", L"ui_radioInterface_C",
           L"BndEvt__umg_onlineRadio_Button_play_K2Node_ComponentBoundEvent_0_OnButtonClickedEvent__DelegateSignature", Declared);
UE_FACT_FN(kRowStopClicked, "radio_link_sync", L"ui_radioInterface_C",
           L"BndEvt__umg_onlineRadio_Button_stop_K2Node_ComponentBoundEvent_1_OnButtonClickedEvent__DelegateSignature", Declared);

constexpr int kTagOpenLink = 0x52444C00;   // 'RDL'
constexpr int kTagFin = 0x52444C01;
constexpr int kTagPlay = 0x52444C02;
constexpr int kTagStop = 0x52444C03;
constexpr uint8_t kHostSlot = 0;
constexpr uint64_t kParkMs = 180000;       // a joiner's world can take minutes to hold its radios
constexpr uint64_t kStepMs = 500;
constexpr uint64_t kControlEveryMs = 250;  // one pause or resume in this
constexpr uint64_t kCatchUpWaitMs = 60000;
constexpr uint32_t kCatchUpFromMs = 3000;
constexpr uint32_t kMaxPosMs = 24u * 3600u * 1000u;
constexpr size_t kMaxParked = 8;
constexpr uint64_t kLoadQuietMs = 10000;   // a client's radio opened this soon after its world loaded is the save's, not a pick
// HOST to one client: the host has no radio of that key, so the asker's request is void -- it drops what it asked for
// and stops its radio. Beside protocol.h's kRadioOp*; a peer that does not know it ignores it.
constexpr uint8_t kRadioOpNone = 4;

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
int  g_applying = 0;            // inside an openLink this module called itself: the watch sends nothing
bool g_saidRuleOff = false;
uint64_t g_nextStepMs = 0;
void* g_gmSeen = nullptr;       // the gamemode last seen: its change marks a world load
uint64_t g_gmSeenAt = 0;

struct Track {
    std::wstring key;
    std::wstring track;     // a file name of the radio folder
    uint32_t posMs = 0;
    uint64_t atMs = 0;      // when this peer learned `posMs`
    uint64_t untilMs = 0;
    uint32_t seq = 0;       // the host's sequence number (0 on the host itself)
    bool paused = false;    // parked: the host paused it since; catch-up: seek to `posMs` and pause, once it plays
};
std::vector<Track> g_parked;    // a track whose radio is not in this world yet
std::vector<Track> g_catchUp;   // a radio opened mid-song: it seeks once it plays
std::unordered_map<std::wstring, uint32_t> g_seq;      // HOST: radio key -> the last sequence number it sent
std::unordered_map<std::wstring, uint32_t> g_lastSeq;  // CLIENT: radio key -> the newest host sequence number taken
std::unordered_map<std::wstring, std::wstring> g_pending;  // CLIENT: radio key -> the track this peer asked the host for
std::unordered_map<std::wstring, bool> g_paused;  // radio key -> the host's last word on it: paused (true) or playing
std::unordered_map<std::wstring, uint8_t> g_pendingControl;  // CLIENT: radio key -> the pause or resume it asked for
std::unordered_map<std::wstring, uint64_t> g_lastControlMs;  // radio key -> when this peer last sent a press on it
std::unordered_set<std::wstring> g_hostNone;  // CLIENT: radio keys whose host's last word was 'none' (until a Play)
std::vector<std::wstring> g_saidMissing;  // the songs this player was told they lack, once each

bool On() {
    static const bool on = coop::config::ResolveFlag(::coop::config_registry::rows::radio_links);
    return on;
}

coop::net::Session* Connected() {
    auto* s = g_session.load(std::memory_order_acquire);
    return (s && s->running() && s->connected()) ? s : nullptr;
}

bool IsHost(const coop::net::Session* s) { return s && s->role() == N::Role::Host; }

void Say(const char* line) {
    UE_LOGI("radio_link: said to this player: %s", line);
    coop::chat_feed::Push(std::string(line), coop::chat_feed::Keep::Transient);
}

// A music radio, not a walkie: the walkie is this class, and must never take a song.
bool IsMusicRadio(void* obj) { return MR::IsRadio(obj) && !coop::radio_item::IsWalkie(obj); }

// A `fin` a Blueprint frame other than the radio itself called: its interface's skip button. The radio's own song end
// (OnEndReached) runs it with no such frame, or with the radio as the caller.
bool IsSkipPress(const SG::Call& call) { return call.callerObject && call.callerObject != call.object; }

std::wstring KeyOf(void* radio) {
    std::wstring key = ue_wrap::prop::GetInteractableKeyString(radio);
    return key == L"None" ? std::wstring() : key;
}

void* FindByKey(const std::wstring& key) {
    for (void* r : MR::FindAll())
        if (IsMusicRadio(r) && KeyOf(r) == key) return r;
    return nullptr;
}

uint32_t PosMsOf(double seconds) {
    if (!(seconds > 0.0)) return 0;
    const double ms = seconds * 1000.0;
    return ms >= static_cast<double>(kMaxPosMs) ? kMaxPosMs : static_cast<uint32_t>(ms);
}

std::wstring BaseName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool SameName(const std::wstring& a, const std::wstring& b) { return ::_wcsicmp(a.c_str(), b.c_str()) == 0; }

// How long this peer's world has been loaded: a new gamemode marks a load. Read each Tick, so the mark is the load's.
uint64_t SinceWorldLoadMs(uint64_t now) {
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (gm != g_gmSeen) {
        g_gmSeen = gm;
        g_gmSeenAt = now;
    }
    return now > g_gmSeenAt ? now - g_gmSeenAt : 0;
}

void DropCatchUp(const std::wstring& key) {
    for (size_t i = g_catchUp.size(); i-- > 0;)
        if (g_catchUp[i].key == key) g_catchUp.erase(g_catchUp.begin() + static_cast<std::ptrdiff_t>(i));
}

void DropParked(const std::wstring& key) {
    for (size_t i = g_parked.size(); i-- > 0;)
        if (g_parked[i].key == key) g_parked.erase(g_parked.begin() + static_cast<std::ptrdiff_t>(i));
}

// The host's word on a radio's play state, kept so a dropped press can be put back to it.
void NoteState(const std::wstring& key, uint8_t op) {
    if (op == N::kRadioOpPlay || op == N::kRadioOpResume)
        g_paused[key] = false;
    else if (op == N::kRadioOpPause || op == kRadioOpNone)
        g_paused[key] = true;
}

// A pause the radio's player could not take yet (it is still opening): Tick seeks it to `posMs` and pauses it once
// it plays.
void PendPause(const std::wstring& key, uint32_t posMs) {
    DropCatchUp(key);
    const uint64_t now = coop::net::NowMs();
    Track c;
    c.key = key;
    c.posMs = posMs;
    c.atMs = now;
    c.untilMs = now + kCatchUpWaitMs;
    c.paused = true;
    g_catchUp.push_back(std::move(c));
}

// What crosses for a track the radio was handed: its file's name. Empty when it cannot cross -- a web address
// never does.
std::wstring WireTrack(const std::wstring& link, bool isUrl) {
    if (isUrl) return std::wstring();
    const std::wstring name = BaseName(link);
    return coop::radio_songs::ValidName(name) ? name : std::wstring();
}

// What crosses for the track a radio holds now: empty when idle, a web stream or a file not of the pack.
std::wstring WireTrackOf(void* radio) {
    std::wstring name, link;
    bool isUrl = false;
    return TV::ReadCurrent(radio, &name, &link, &isUrl) ? WireTrack(link, isUrl) : std::wstring();
}

void Send(coop::net::Session* s, const std::wstring& key, uint8_t op, const std::wstring& track, uint32_t posMs,
          uint32_t seq, int onlySlot = -1) {
    N::RadioLinkPayload p{};
    N::WireKeyFromString(key, p.key);
    p.op = op;
    p.flags = 0;
    p.posMs = posMs;
    p.seq = seq;
    p.trackLen = static_cast<uint16_t>(track.size());
    for (size_t i = 0; i < track.size(); ++i) p.track[i] = static_cast<char>(track[i]);  // checked ASCII, in bounds
    if (onlySlot >= 0)
        s->SendReliableToSlot(onlySlot, N::ReliableKind::RadioLink, &p, sizeof(p));
    else
        s->SendReliable(N::ReliableKind::RadioLink, &p, sizeof(p));
}

// HOST: send what the host's radio did, under that radio's next sequence number: to every client, or to one.
void HostSend(coop::net::Session* s, const std::wstring& key, uint8_t op, const std::wstring& track, uint32_t posMs,
              int onlySlot = -1) {
    const uint32_t seq = ++g_seq[key];
    if (op != kRadioOpNone) NoteState(key, op);  // a 'none' goes to an asker of a radio the host lacks
    Send(s, key, op, track, posMs, seq, onlySlot);
}

// HOST: what the host's radio holds now, to one client (a joiner, or a client whose request the host could not take,
// so its radio comes back to the host's): its track and place, paused where the host's is. A radio with nothing the
// lane can name (idle, a web stream, a file not of the pack) sends 'none', so the client's own track stops.
void HostSendStateTo(coop::net::Session* s, void* radio, const std::wstring& key, int slot) {
    const std::wstring track = WireTrackOf(radio);
    const uint32_t posMs = PosMsOf(TV::PlayTime(radio));
    if (track.empty()) {
        HostSend(s, key, kRadioOpNone, std::wstring(), 0, slot);
        UE_LOGI("radio_link: key='%ls' nothing this lane names on the host's radio -> slot %d told 'none' (seq %u)",
                key.c_str(), slot, g_seq[key]);
        return;
    }
    const bool paused = TV::IsPlaying(radio) != 1;
    HostSend(s, key, N::kRadioOpPlay, track, posMs, slot);
    if (paused) HostSend(s, key, N::kRadioOpPause, std::wstring(), posMs, slot);
    UE_LOGI("radio_link: key='%ls' '%ls' at %.1fs%s -> slot %d (seq %u)", key.c_str(), track.c_str(),
            static_cast<double>(posMs) / 1000.0, paused ? ", paused" : "", slot, g_seq[key]);
}

// Play `t` on this peer's copy of the radio, through the radio's own openLink. True when the radio took it.
bool Apply(void* radio, const Track& t, const char* from) {
    if (ue_wrap::game_rules::ReadCustomContent() == 0) {
        UE_LOGW("radio_link: key='%ls' '%ls' not opened (%s) -- this save's Custom Content rule is off, and the game's "
                "radio plays no file without it", t.key.c_str(), t.track.c_str(), from);
        if (!g_saidRuleOff) {
            g_saidRuleOff = true;
            Say(l10n::T("Radio: a player's song was not played here. This save's Custom Content rule is off."));
        }
        return false;
    }
    const std::wstring link = coop::radio_songs::PathOf(t.track);
    if (link.empty()) {
        UE_LOGW("radio_link: key='%ls' '%ls' (%s) is not in this player's radio folder -- nothing is played",
                t.key.c_str(), t.track.c_str(), from);
        if (std::find(g_saidMissing.begin(), g_saidMissing.end(), t.track) == g_saidMissing.end()) {
            g_saidMissing.push_back(t.track);
            Say(l10n::T("Radio: another player is playing a song that is not in your radio folder."));
        }
        return false;
    }
    ++g_applying;
    const bool ran = TV::OpenLinkAs(radio, t.track, link, /*isUrl=*/false, /*pausePlayer=*/false);
    --g_applying;
    UE_LOGI("radio_link: key='%ls' '%ls' handed to the radio's openLink (%s): %d", t.key.c_str(), t.track.c_str(), from,
            ran ? 1 : 0);
    DropCatchUp(t.key);
    // Where the sender's radio is by now, not where it was when the message was sent: a track parked for its radio
    // has run on there meanwhile.
    const uint64_t now = coop::net::NowMs();
    const uint64_t since = now > t.atMs ? now - t.atMs : 0;
    if (ran && static_cast<uint64_t>(t.posMs) + since >= kCatchUpFromMs) {
        Track c = t;
        c.untilMs = now + kCatchUpWaitMs;
        g_catchUp.push_back(std::move(c));
    }
    return ran;
}

// CLIENT: a host-stamped track. The track this peer itself asked for and already plays is not opened again.
void ApplyStamped(void* radio, const Track& t, const char* from) {
    const auto pend = g_pending.find(t.key);
    if (pend != g_pending.end()) {
        const bool asked = SameName(pend->second, t.track);
        g_pending.erase(pend);
        std::wstring name, link;
        bool isUrl = false;
        if (asked && t.posMs < kCatchUpFromMs && TV::IsPlaying(radio) == 1 &&
            TV::ReadCurrent(radio, &name, &link, &isUrl) && !isUrl && SameName(BaseName(link), t.track)) {
            UE_LOGI("radio_link: key='%ls' the host took this peer's pick '%ls' (seq %u)", t.key.c_str(),
                    t.track.c_str(), t.seq);
            return;
        }
    }
    Apply(radio, t, from);
}

// CLIENT: the host's pause or resume on this peer's radio, from the host's `posMs` as it stood at `atMs`. Either one
// replaces a catch-up still waiting for that radio. A pause the player cannot take yet (it has not started) waits in
// Tick; a resume seeks to where the host's radio is by now. `echo`: the host's word answers this peer's own press. The
// pause still waits at the host's place when the radio is not plainly playing: a radio still opening reads as not
// playing, and nothing here tells it from one truly paused (a later press or host word drops the wait).
void ApplyControl(void* radio, const std::wstring& key, bool pause, uint32_t posMs, uint64_t atMs, uint32_t seq,
                  bool echo = false) {
    DropCatchUp(key);
    bool ran = false;
    if (pause) {
        const int was = TV::IsPlaying(radio);
        ran = TV::Pause(radio);
        if (!ran || was != 1) PendPause(key, posMs);
    } else {
        const uint64_t now = coop::net::NowMs();
        const uint64_t since = now > atMs ? now - atMs : 0;
        if (posMs > 0) TV::Seek(radio, (static_cast<double>(posMs) + static_cast<double>(since)) / 1000.0);
        ran = TV::Resume(radio);
        if (posMs > 0 && TV::IsPlaying(radio) != 1) {  // not started yet: Tick seeks it once it plays
            Track c;
            c.key = key;
            c.posMs = posMs;
            c.atMs = atMs;
            c.untilMs = now + kCatchUpWaitMs;
            g_catchUp.push_back(std::move(c));
        }
    }
    UE_LOGI("radio_link: key='%ls' %s from the host (seq %u%s): %d", key.c_str(), pause ? "pause" : "resume", seq,
            echo ? ", this peer's own press" : "", ran ? 1 : 0);
}

// This peer picks the radio's next track itself, by the radio's play mode, from the pack's songs in its own radio
// folder (never the player's own files: the other players do not have them), and plays it through the radio's
// openLink: on the host the post watch sends it. In a session the host's every `fin` (a song's end, or a skip,
// its own or a client's) comes here: the game's own pick can be a file the others lack, or land on another radio.
void NextHere(void* radio, const std::wstring& key) {
    std::wstring name, link;
    bool isUrl = false;
    if (!TV::ReadCurrent(radio, &name, &link, &isUrl)) return;
    if (isUrl) {  // the game loops a web stream
        TV::Seek(radio, 0.0);
        TV::Resume(radio);
        return;
    }
    const std::vector<std::wstring> list = coop::radio_songs::PackList();
    if (list.empty()) {
        UE_LOGI("radio_link: key='%ls' no pack song in this radio folder -- no next track", key.c_str());
        return;
    }
    const std::wstring cur = BaseName(link);
    int at = -1;
    for (size_t i = 0; i < list.size(); ++i)
        if (SameName(list[i], cur)) at = static_cast<int>(i);
    const int n = static_cast<int>(list.size());
    int pick = 0;
    switch (MR::PlayMode(radio)) {
    case 0:  // repeat
        pick = at >= 0 ? at : 0;
        break;
    case 2:  // random
    case 3: {  // shuffle
        static std::mt19937 rng{std::random_device{}()};
        pick = static_cast<int>(rng() % static_cast<unsigned>(n));
        if (n > 1 && pick == at) pick = (pick + 1) % n;
        break;
    }
    default:  // next
        pick = (at + 1) % n;
        break;
    }
    const std::wstring path = coop::radio_songs::PathOf(list[static_cast<size_t>(pick)]);
    if (path.empty()) return;
    const bool ran = TV::OpenLinkAs(radio, list[static_cast<size_t>(pick)], path, /*isUrl=*/false, /*pausePlayer=*/false);
    UE_LOGI("radio_link: key='%ls' next track picked here: '%ls' (mode %d): %d", key.c_str(),
            list[static_cast<size_t>(pick)].c_str(), MR::PlayMode(radio), ran ? 1 : 0);
}

// A radio was asked for a track by the game's own path (a row of its list, the skip button, or `fin`'s next pick).
// The host sends it to every peer, stamped; a client asks the host for it.
void OnOpenLinkPost(const SG::Call& call) {
    if (g_applying > 0 || !On() || !call.locals || !IsMusicRadio(call.object)) return;
    auto* s = Connected();
    if (!s) return;
    std::wstring link;
    bool isUrl = false;
    if (!TV::ReadOpenLinkArgs(call.function, call.locals, nullptr, &link, &isUrl)) return;
    const std::wstring key = KeyOf(call.object);
    if (key.empty()) return;
    if (ue_wrap::game_rules::ReadCustomContent() == 0) {
        UE_LOGI("radio_link: key='%ls' -- the game refused the track (Custom Content is off); nothing is sent", key.c_str());
        return;
    }
    const std::wstring track = WireTrack(link, isUrl);
    if (track.empty()) {
        UE_LOGI("radio_link: key='%ls' opened a track this lane does not send (%s)", key.c_str(),
                isUrl ? "a web address" : "not a plain file name");
        return;
    }
    if (IsHost(s)) {
        HostSend(s, key, N::kRadioOpPlay, track, 0);
        UE_LOGI("radio_link: key='%ls' opened '%ls' here -- sent (seq %u)", key.c_str(), track.c_str(), g_seq[key]);
        return;
    }
    // A client asks only for a pick made in the radio's interface: this radio is the one the interface drives, and a
    // Blueprint frame other than the radio itself made the call. A world's load opens its radios through no such
    // frame (or soon after the load): those are the save's, and the host's word replaces them.
    const uint64_t sinceLoad = SinceWorldLoadMs(coop::net::NowMs());
    const bool fromUi = MR::InterfaceRadio() == call.object && call.callerObject && call.callerObject != call.object;
    if (!fromUi || sinceLoad < kLoadQuietMs) {
        UE_LOGI("radio_link: key='%ls' opened '%ls' here, not from its interface (%.1fs after the world's load) -- not "
                "asked", key.c_str(), track.c_str(), static_cast<double>(sinceLoad) / 1000.0);
        return;
    }
    DropCatchUp(key);  // a seek or pause waiting for the old track must not land on this one
    g_pending[key] = track;
    Send(s, key, N::kRadioOpPlay, track, 0, 0);
    UE_LOGI("radio_link: key='%ls' opened '%ls' here -- asked the host", key.c_str(), track.c_str());
}

// A radio's song ended (OnEndReached), or its interface's skip button was pressed (a Blueprint caller). The host
// alone picks a radio's next track; a client waits for it, and its skip asks the host.
SG::Verdict OnFinPre(const SG::Call& call) {
    if (!On() || !IsMusicRadio(call.object)) return SG::Verdict::Run;
    auto* s = Connected();
    if (!s) return SG::Verdict::Run;  // no session, or the host is gone: the game's own radio
    const std::wstring key = KeyOf(call.object);
    if (key.empty()) return SG::Verdict::Run;
    std::wstring name, link;
    bool isUrl = false;
    if (TV::ReadCurrent(call.object, &name, &link, &isUrl) && isUrl) return SG::Verdict::Run;  // a stream loops here
    const bool skip = IsSkipPress(call);
    if (!IsHost(s)) {
        if (skip) {
            Send(s, key, N::kRadioOpSkip, std::wstring(), 0, 0);
            UE_LOGI("radio_link: key='%ls' skip pressed here -- asked the host", key.c_str());
        } else {
            UE_LOGI("radio_link: key='%ls' song ended here -- waiting for the host's next track", key.c_str());
        }
        return SG::Verdict::Cancel;
    }
    // The host, a song's end or its skip button alike: the game's pick is cancelled and the next track comes from the
    // pack's songs alone (every peer has those), by the radio's play mode; the post watch sends it.
    UE_LOGI("radio_link: key='%ls' %s on the host -- the host picks from the pack", key.c_str(),
            skip ? "skip pressed" : "song ended");
    NextHere(call.object, key);
    return SG::Verdict::Cancel;
}

void OnControl(const SG::Call& call, uint8_t op) {
    if (!On() || !call.object) return;
    void* radio = MR::RemoteRadio(call.object);
    auto* s = Connected();
    if (!s || !IsMusicRadio(radio)) return;
    const std::wstring key = KeyOf(radio);
    if (key.empty()) return;
    const uint64_t now = coop::net::NowMs();
    const auto last = g_lastControlMs.find(key);
    if (last != g_lastControlMs.end() && now - last->second < kControlEveryMs) {
        // Too soon to send: the press already acted here, so this radio goes back to the word it will hear next -- the
        // press this peer sent just before (still to be stamped), else the host's last word. With neither, the radio is
        // left as the press made it: nothing here knows what it was.
        bool paused = false;
        bool known = true;
        const auto asked = g_pendingControl.find(key);
        const auto word = g_paused.find(key);
        if (asked != g_pendingControl.end())
            paused = asked->second == N::kRadioOpPause;
        else if (word != g_paused.end())
            paused = word->second;
        else
            known = false;
        if (known) {
            const bool ran = paused ? TV::Pause(radio) : TV::Resume(radio);
            UE_LOGI("radio_link: key='%ls' press too soon after the last -- dropped, back to %s: %d", key.c_str(),
                    paused ? "paused" : "playing", ran ? 1 : 0);
        } else {
            UE_LOGI("radio_link: key='%ls' press too soon after the last -- dropped, no word on this radio yet",
                    key.c_str());
        }
        return;
    }
    g_lastControlMs[key] = now;
    const double at = TV::PlayTime(radio);
    if (IsHost(s)) {
        if (WireTrackOf(radio).empty()) {  // nothing this lane names: the clients' radios stop instead
            NoteState(key, op);  // the host's own radio took the press: a too-soon press goes back to it
            HostSend(s, key, kRadioOpNone, std::wstring(), 0);
            UE_LOGI("radio_link: key='%ls' %s here on a radio playing nothing this lane names -- sent 'none' (seq %u)",
                    key.c_str(), op == N::kRadioOpPause ? "pause" : "resume", g_seq[key]);
            return;
        }
        HostSend(s, key, op, std::wstring(), PosMsOf(at));
    } else {
        DropCatchUp(key);  // a pause or seek waiting for this radio must not undo the press
        g_pendingControl[key] = op;
        Send(s, key, op, std::wstring(), PosMsOf(at), 0);
    }
    UE_LOGI("radio_link: key='%ls' %s at %.1fs here -- %s", key.c_str(), op == N::kRadioOpPause ? "pause" : "resume", at,
            IsHost(s) ? "sent" : "asked the host");
}
void OnPlayClickedPost(const SG::Call& call) { OnControl(call, N::kRadioOpResume); }
void OnStopClickedPost(const SG::Call& call) { OnControl(call, N::kRadioOpPause); }

void Park(const Track& t) {
    DropParked(t.key);
    if (g_parked.size() >= kMaxParked) g_parked.erase(g_parked.begin());
    Track parked = t;
    parked.untilMs = coop::net::NowMs() + kParkMs;
    g_parked.push_back(std::move(parked));
    UE_LOGI("radio_link: key='%ls' track parked (no such radio here yet)", t.key.c_str());
}

// HOST: a client's request. The host's own radio takes it, and what it took goes to every peer; what it could not
// take sends the asker the host's radio back.
void OnRequest(coop::net::Session* s, const coop::net::RadioLinkPayload& p, const std::wstring& key, uint8_t senderSlot) {
    void* radio = FindByKey(key);
    if (!radio) {
        UE_LOGI("radio_link: key='%ls' slot %u's request -- no such radio on the host; told 'none'", key.c_str(),
                static_cast<unsigned>(senderSlot));
        HostSend(s, key, kRadioOpNone, std::wstring(), 0, senderSlot);
        return;
    }
    char from[24];
    std::snprintf(from, sizeof(from), "slot %u", static_cast<unsigned>(senderSlot));
    if (p.op == N::kRadioOpPause || p.op == N::kRadioOpResume) {
        if (WireTrackOf(radio).empty()) {  // the host's radio plays nothing this lane names: the asker's stops
            HostSend(s, key, kRadioOpNone, std::wstring(), 0, senderSlot);
            UE_LOGI("radio_link: key='%ls' %s from %s -- the host's radio plays nothing this lane names; told 'none' "
                    "(seq %u)", key.c_str(), p.op == N::kRadioOpPause ? "pause" : "resume", from, g_seq[key]);
            return;
        }
        const bool ran = p.op == N::kRadioOpPause ? TV::Pause(radio) : TV::Resume(radio);
        if (!ran) {  // the host's radio did not take it: the asker's radio comes back to the host's; nobody else hears
            UE_LOGI("radio_link: key='%ls' %s from %s not taken by the host's radio -- sent its state back",
                    key.c_str(), p.op == N::kRadioOpPause ? "pause" : "resume", from);
            HostSendStateTo(s, radio, key, senderSlot);
            return;
        }
        HostSend(s, key, p.op, std::wstring(), PosMsOf(TV::PlayTime(radio)));
        UE_LOGI("radio_link: key='%ls' %s from %s applied on the host -- sent (seq %u)", key.c_str(),
                p.op == N::kRadioOpPause ? "pause" : "resume", from, g_seq[key]);
        return;
    }
    if (p.op == N::kRadioOpSkip) {
        UE_LOGI("radio_link: key='%ls' skip from %s -- the host picks", key.c_str(), from);
        NextHere(radio, key);  // the post watch sends the pick
        return;
    }
    if (p.op != N::kRadioOpPlay || p.trackLen == 0 || p.trackLen > N::kRadioLinkMax) return;
    Track t;
    t.key = key;
    t.track.assign(p.trackLen, L'\0');
    for (size_t i = 0; i < p.trackLen; ++i) t.track[i] = static_cast<wchar_t>(static_cast<unsigned char>(p.track[i]));
    if (!coop::radio_songs::ValidName(t.track)) {
        UE_LOGW("radio_link: %s asked for a track this lane refuses (%u characters)", from,
                static_cast<unsigned>(p.trackLen));
        return;
    }
    t.atMs = coop::net::NowMs();
    if (Apply(radio, t, from)) {
        HostSend(s, key, N::kRadioOpPlay, t.track, 0);
        UE_LOGI("radio_link: key='%ls' '%ls' from %s applied on the host -- sent (seq %u)", key.c_str(), t.track.c_str(),
                from, g_seq[key]);
        return;
    }
    HostSendStateTo(s, radio, key, senderSlot);
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched) return;
    g_watched = true;
    const bool a = SG::WatchName(kRowOpenLink, kTagOpenLink, nullptr, &OnOpenLinkPost);
    const bool b = SG::WatchName(kRowFin, kTagFin, &OnFinPre, nullptr);
    const bool c = SG::WatchName(kRowPlayClicked, kTagPlay, nullptr, &OnPlayClickedPost);
    const bool d = SG::WatchName(kRowStopClicked, kTagStop, nullptr, &OnStopClickedPost);
    if (a && b && c && d)
        UE_LOGI("radio_link: the music radio's openLink and fin and its interface's play and stop are watched (%s)",
                On() ? "on" : "OFF by radio_links=0");
    else
        UE_LOGE("radio_link: a watch was refused (openLink %d, fin %d, play %d, stop %d) -- that part of a radio does "
                "not cross", a ? 1 : 0, b ? 1 : 0, c ? 1 : 0, d ? 1 : 0);
}

void OnLink(const coop::net::RadioLinkPayload& p, uint8_t senderSlot) {
    if (!On()) return;
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s) return;
    const std::wstring key = N::StringFromWireKey(p.key);
    if (key.empty() || p.posMs > kMaxPosMs) return;
    if (p.flags & N::kRadioFlagUrl) {
        UE_LOGW("radio_link: slot %u sent a web address -- web addresses do not cross; dropped",
                static_cast<unsigned>(senderSlot));
        return;
    }
    if (IsHost(s)) {
        if (senderSlot == kHostSlot || senderSlot >= N::kMaxPeers) return;
        OnRequest(s, p, key, senderSlot);
        return;
    }
    // A client takes the host's word alone, and only a newer one than it took last for that radio.
    if (senderSlot != kHostSlot || p.seq == 0) return;
    const auto last = g_lastSeq.find(key);
    if (last != g_lastSeq.end() && p.seq <= last->second) {
        UE_LOGI("radio_link: key='%ls' host seq %u is older than %u -- ignored", key.c_str(), p.seq, last->second);
        return;
    }
    g_lastSeq[key] = p.seq;
    if (p.op == N::kRadioOpResume && g_hostNone.count(key) != 0) {
        // The host's last word was 'none': a resume does not wake this radio (nor a parked stop) until a Play comes.
        const auto asked = g_pendingControl.find(key);
        if (asked != g_pendingControl.end() && asked->second == p.op) g_pendingControl.erase(asked);
        UE_LOGI("radio_link: key='%ls' resume from the host (seq %u) after its 'none' -- ignored until a track",
                key.c_str(), p.seq);
        return;
    }
    NoteState(key, p.op);
    if (p.op == kRadioOpNone) {  // the host's radio plays nothing this lane names, or it has no such radio: stop here
        g_hostNone.insert(key);
        g_pending.erase(key);
        g_pendingControl.erase(key);
        DropParked(key);
        DropCatchUp(key);
        Track none;  // a radio this world does not hold yet is stopped once it opens (a joiner's load-time track)
        none.key = key;
        none.atMs = coop::net::NowMs();
        none.seq = p.seq;
        none.paused = true;
        void* radio = FindByKey(key);
        UE_LOGI("radio_link: key='%ls' 'none' from the host (seq %u) -- request dropped, radio stopped%s", key.c_str(),
                p.seq, radio ? "" : " once it opens");
        if (radio)
            ApplyControl(radio, key, /*pause=*/true, 0, none.atMs, p.seq);
        else
            Park(none);
        return;
    }
    if (p.op == N::kRadioOpPause || p.op == N::kRadioOpResume) {
        const bool pause = p.op == N::kRadioOpPause;
        // The host's answer to this peer's own press: the press already acted on this radio here.
        const auto asked = g_pendingControl.find(key);
        const bool echo = asked != g_pendingControl.end() && asked->second == p.op;
        if (echo) g_pendingControl.erase(asked);
        // A track still parked for this radio takes the word with it (the latest wins), and plays it once it opens.
        for (Track& parked : g_parked) {
            if (parked.key != key) continue;
            parked.paused = pause;
            parked.posMs = p.posMs;
            parked.atMs = coop::net::NowMs();
            parked.seq = p.seq;
            UE_LOGI("radio_link: key='%ls' %s from the host (seq %u) -- kept on the parked track", key.c_str(),
                    pause ? "pause" : "resume", p.seq);
            return;
        }
        void* radio = FindByKey(key);
        if (!radio) return;
        ApplyControl(radio, key, pause, p.posMs, coop::net::NowMs(), p.seq, echo);
        return;
    }
    if (p.op != N::kRadioOpPlay || p.trackLen == 0 || p.trackLen > N::kRadioLinkMax) return;
    g_pendingControl.erase(key);  // a new track: a press asked for on the old one is spent
    Track t;
    t.key = key;
    t.track.assign(p.trackLen, L'\0');
    for (size_t i = 0; i < p.trackLen; ++i) t.track[i] = static_cast<wchar_t>(static_cast<unsigned char>(p.track[i]));
    if (!coop::radio_songs::ValidName(t.track)) {
        UE_LOGW("radio_link: the host sent a track this lane refuses (%u characters)", static_cast<unsigned>(p.trackLen));
        return;
    }
    g_hostNone.erase(key);  // a track again: the host's resumes count once more
    t.posMs = p.posMs;
    t.atMs = coop::net::NowMs();
    t.seq = p.seq;
    if (void* radio = FindByKey(key)) {
        DropParked(key);  // an older track parked for it is spent
        ApplyStamped(radio, t, "host");
        return;
    }
    Park(t);
}

void Tick() {
    const uint64_t now = coop::net::NowMs();
    if (On()) SinceWorldLoadMs(now);  // marks a world's load as it happens
    if (g_parked.empty() && g_catchUp.empty()) return;
    if (now < g_nextStepMs) return;
    g_nextStepMs = now + kStepMs;
    for (size_t i = g_parked.size(); i-- > 0;) {
        const Track parked = g_parked[i];
        const auto last = g_lastSeq.find(parked.key);
        if (last != g_lastSeq.end() && parked.seq < last->second) {  // the host has said newer since
            g_parked.erase(g_parked.begin() + static_cast<std::ptrdiff_t>(i));
            UE_LOGI("radio_link: key='%ls' parked '%ls' (seq %u) is older than %u -- dropped", parked.key.c_str(),
                    parked.track.c_str(), parked.seq, last->second);
            continue;
        }
        void* radio = FindByKey(parked.key);
        if (radio || now > parked.untilMs) g_parked.erase(g_parked.begin() + static_cast<std::ptrdiff_t>(i));
        if (!radio) continue;
        if (!parked.track.empty()) ApplyStamped(radio, parked, "parked");  // empty: the host's 'none', a stop alone
        if (parked.paused) ApplyControl(radio, parked.key, /*pause=*/true, parked.posMs, parked.atMs, parked.seq);
    }
    // A radio opened mid-song seeks to where the host's radio is by now, once its own player has started.
    for (size_t i = g_catchUp.size(); i-- > 0;) {
        const Track c = g_catchUp[i];
        void* radio = FindByKey(c.key);
        const bool playing = radio && TV::IsPlaying(radio) == 1 && TV::PlayTime(radio) >= 0.0;
        if (!playing && radio && now <= c.untilMs) continue;
        g_catchUp.erase(g_catchUp.begin() + static_cast<std::ptrdiff_t>(i));
        if (!playing) continue;
        if (c.paused) {  // the host paused it while it opened: to the host's place, and paused
            const bool sought = TV::Seek(radio, static_cast<double>(c.posMs) / 1000.0);
            const bool ran = TV::Pause(radio);
            UE_LOGI("radio_link: key='%ls' paused once playing, at %.1fs: seek %d, pause %d", c.key.c_str(),
                    static_cast<double>(c.posMs) / 1000.0, sought ? 1 : 0, ran ? 1 : 0);
            continue;
        }
        const double length = TV::Duration(radio);
        const double target = (static_cast<double>(c.posMs) + static_cast<double>(now - c.atMs)) / 1000.0;
        if (length > 1.0 && target >= length) continue;  // that song is over there by now; the host's next comes
        const bool ran = TV::Seek(radio, target);
        UE_LOGI("radio_link: key='%ls' joined mid-song -- seek to %.1fs of %.1fs: %d", c.key.c_str(), target, length,
                ran ? 1 : 0);
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!On() || !IsHost(s)) return;
    // What each music radio of the host's world holds now, read from the radio (nothing is remembered between
    // sessions): its track and place, paused where the host's is paused, and 'none' for a radio the host has idle, so
    // the track a joiner's own save opened on it stops.
    for (void* radio : MR::FindAll()) {
        if (!IsMusicRadio(radio)) continue;
        const std::wstring key = KeyOf(radio);
        if (key.empty()) continue;
        HostSendStateTo(s, radio, key, slot);
    }
}

void OnDisconnect() {
    g_parked.clear();
    g_catchUp.clear();
    g_seq.clear();
    g_lastSeq.clear();
    g_pending.clear();
    g_paused.clear();
    g_pendingControl.clear();
    g_lastControlMs.clear();
    g_hostNone.clear();
    g_saidMissing.clear();
    g_saidRuleOff = false;
    g_nextStepMs = 0;
}

}  // namespace coop::radio_link_sync
