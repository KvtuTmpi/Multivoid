// coop/player/jack_calls.cpp -- Real Jack calls Tim. See the header.
//
// Reused (Kam's template rule): hyperion_bots (its JackShop wire kind, its HJ_* rows read through hero_chatter's
// FindEventLine, Jack's own row on the speaker's machine through ChatPlaySelf and on the others' at his body through
// ChatPlay, the Loader itself -- now also the hunter), jack_echo_shop (the ECHO menu the answer lives in, its hero_voice
// world-channel UI sounds), story_once (per-save progress), teto_visit / yamcha_visit (the test env read once on the
// host), story_reactions (no line during a story event). JT_RANT reuses the call's own steps (pickup, line bed, Jack's
// row, hang-up) and PickRow's no-repeat pick.

#include "coop/player/jack_calls.h"

#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_echo_shop.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/hyperion_bots.h"
#include "coop/world/jack_actors.h"
#include "coop/world/story_once.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <random>
#include <string>

#ifndef VOTVCOOP_DEV_SSJ_BUTTON
#define VOTVCOOP_DEV_SSJ_BUTTON 0
#endif

namespace coop::jack_calls {

void HostReply(uint8_t slot, const coop::net::JackShopPayload& p);   // HOST: Tim's peer about its call
void ApplyFromHost(const coop::net::JackShopPayload& p);            // Tim's peer: a Ring / Loader end

namespace {

namespace N = coop::net;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace HV = coop::hero_voice;
using ue_wrap::FVector;
constexpr int kMaxPeers = coop::players::kMaxPeers;

// ---- the scenes (Fish "Jack calls Tim" -> hero_chatter\export_jack_tim_1 + _2 -> chatter.tsv) ----
// Appended only: a scene's index goes on the wire (CallLine's cue), so the older ones keep theirs.
const char* const kScenes[] = {"JT_FIRST",   "JT_RING",    "JT_CALL_1",      "JT_CALL_2",     "JT_CALL_3",
                               "JT_CALL_4",  "JT_MISSED",  "JT_LOADER_DEAD", "JT_LOADER_WIN", "JT_CALL_5",
                               "JT_CALL_6",  "JT_CALL_7",  "JT_CALL_8",      "JT_CALL_9",     "JT_CALL_10",
                               "JT_RANT"};
enum : uint8_t { kJtFirst = 0, kJtRing, kJtCall1, kJtCall2, kJtCall3, kJtCall4, kJtMissed, kJtDead, kJtWin,
                 kJtCall5, kJtCall6, kJtCall7, kJtCall8, kJtCall9, kJtCall10, kJtRant, kJtCount };
static_assert(sizeof(kScenes) / sizeof(kScenes[0]) == kJtCount, "a scene name per index");
constexpr int kCalls = 10;   // JT_CALL_1..10, cycled per save after JT_FIRST
// A Ring's `cue`: 0 JT_FIRST, 1-10 JT_CALL_N.
uint8_t SceneOfCue(uint8_t cue) {
    if (cue == 0) return kJtFirst;
    const int n = std::min<int>(cue, kCalls);
    return static_cast<uint8_t>(n <= 4 ? kJtCall1 + n - 1 : kJtCall5 + n - 5);
}

// ---- the ECHO's sounds (echo_fx, BL2's own; tools\make_call_fx.py), all in the mod effects group ----
// One-shots on Tim's peer, 2D, world channel 15: jt_echo.step<N>.wav, take N-1. 1-2 the ECHO open / close blips (kept,
// unused), 3 pickup (ECHO pickup + static burst), 4 hang-up (static cut + close blip), 5 missed / disconnect (three
// falling beeps), 6 dial-in blip (Jack cuts in mid-call).
constexpr const char* kBlipSfx = "jt_echo";
constexpr int kBlipChannel = 15;   // hero_voice's free world channel (7-13 are the shop's and the bots')
constexpr int kFxPickup = 2, kFxHangup = 3, kFxMissed = 4, kFxDial = 5;
constexpr int kFxFallbackMs[] = {640, 1070, 530, 1190, 1070, 250};
constexpr float kBlipGain = 0.8f;
constexpr float kDialGain = 0.6f;
constexpr float kJackGain = 0.9f;   // Jack's rows in Tim's ears
// Loops in one hero_voice kit lane on Tim's body (goku_kit holds 0-6): the ring (jt_ring_loop.wav, the beacon call
// tone every 2 s) while it rings -- his own ears unplaced, the others 3D at his body -- then the line bed
// (jt_line_loop.wav, ECHO static ~24 dB under Jack) from pickup to hang-up, his ears alone. Never both at once.
constexpr int kCallLane = 7;
constexpr const char* kRingLoop = "jt_ring_loop";
constexpr const char* kLineLoop = "jt_line_loop";
constexpr float kRingGain = 0.6f;
constexpr float kRingRangeCm = 1500.f;   // nearby players hear his ECHO buzz (silent at 15 m)
constexpr float kLineGain = 1.0f;        // the level is baked into the file

// ---- the timings (Kam 12-12) ----
constexpr int64_t kRingEveryMs = 8000;       // a JT_RING row of Jack's every ~8 s (the ring tone loops every 2 s)
constexpr int64_t kFirstRowMs = 4000;        // the ring alone (two rings) before his first JT_RING row
constexpr int64_t kRemoteRingMaxMs = 45000;  // the others' peers: a ring never told to stop ends by itself
constexpr int64_t kRingForMs = 30000;        // ~30 s, then missed
constexpr int64_t kGapMs = 250;              // between a call's steps
constexpr int64_t kWinLineMs = 3000;         // JT_LOADER_WIN, after the blast
constexpr float kHearCm = 3000.f;            // hero_chatter's: a subtitle within 30 m of the speaker
constexpr float kDefaultRangeCm = 4800.f;    // the voice range when the row cannot be read (SVC's 48 blocks)
// HOST
constexpr int64_t kMinAfterLoadMs = 120000;  // a call: never in the first 2 minutes after he loads in
// Kam 12-12 "turn jack back to normal ... like Yamchas Schedule" + "First one happens day 10" (yamcha_visit's window roll):
constexpr int32_t kFirstDay = 10;            // JT_FIRST: this game day (a save already past it: the next day it can)
constexpr int32_t kWindowDays = 7;           // then one JT_CALL_N per 7-day window from day 11, the chance rising daily
constexpr int32_t kTryForMin = 120;          // a JT_CALL_N's hour: tried for two game hours while Tim is not alone
// The game hour each call rings at, by its Ring `cue` (0 JT_FIRST, N JT_CALL_N), read from its own lines
// (hero_chatter\export_jack_tim_1 + _2 manifest.csv); 16:00 when nothing in them says when.
constexpr int32_t kCallHour[] = {
    16,   // JT_FIRST: "You land okay?" -- the drop-off check-in, afternoon (the default)
    16,   // JT_CALL_1: "feeling good today", how many signals so far -- the default
    14,   // JT_CALL_2: "just me and the... very quiet trees" -- out in the daylight
    19,   // JT_CALL_3: "a whole crowd at your base", "this place is haunted" -- the evening, everyone in
    3,    // JT_CALL_4: whispering, "something keeps walking around outside", "Night, Timothy" -- three in the morning
    11,   // JT_CALL_5: firing a guy out of an airlock mid-workday -- Jack's office morning
    16,   // JT_CALL_6: staring at a wall that should have a Vault Hunter's head -- the default
    13,   // JT_CALL_7: "having a GREAT day", strangled a guy from accounting -- daytime, midday
    17,   // JT_CALL_8: "the guy I didn't shoot today", where's my signal -- the end of his day
    16,   // JT_CALL_9: Butt Stallion -- the default
    16,   // JT_CALL_10: Tim asks him to stop the threats -- the default
};
constexpr int64_t kRetryMs = 60000;          // could not ring (busy, not alone): tried again after
constexpr int64_t kCheckMs = 2000;
constexpr int64_t kRingTimeoutMs = 60000;    // no answer nor miss from Tim's peer: dropped
constexpr int64_t kCallTimeoutMs = 300000;   // an answered call never said Done: dropped
constexpr int64_t kLoaderGraceMs = 10000;    // the Loader phase with no Loader out and no result: over (DEAD)
constexpr int64_t kTestFirstMs = 15000, kTestGapMs = 20000;
// Tim's peer: JT_RANT, Jack's one-off rant (no answer), while Tim is alone and no call rings or runs (Kam 12-12: "His quips
// are random but should be rare still"): a 30% roll per game day, never two days running, at a random hour.
constexpr int kRantPct = 30;
constexpr int32_t kRantHourFrom = 6, kRantHourTo = 24;
constexpr int64_t kTestRantMs = 60000;                          // test: one every ~60 s, between the calls

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
std::mt19937 g_rng{std::random_device{}()};
int64_t Roll(int64_t lo, int64_t hi) { return lo + static_cast<int64_t>(g_rng() % static_cast<uint32_t>(hi - lo + 1)); }

std::atomic<N::Session*> g_session{nullptr};
N::Session* Sess() { return g_session.load(std::memory_order_acquire); }
bool IsHost() {
    N::Session* s = Sess();
    return !s || !s->running() || s->role() == N::Role::Host;
}
uint8_t LocalSlot() { return coop::players::Registry::Get().LocalPeerId(); }

void* BodyOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) ? me : nullptr;
    }
    if (slot < 0 || slot >= kMaxPeers) return nullptr;
    if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}
const std::string& SkinOfSlot(int slot) {
    return slot == LocalSlot() ? coop::local_body::LocalSkinName() : coop::player_handshake::SkinForSlot(slot);
}

float VoiceRangeCm() {
    const float r = coop::config::ResolveFloat(::coop::config_registry::rows::voice_distance_cm);
    return std::isfinite(r) && r > 100.f ? r : kDefaultRangeCm;
}
// The nearest other live player to slot `slot`'s body, cm (1e30: none, or no body).
float NearestOtherCm(int slot) {
    void* me = BodyOf(slot);
    FVector at{};
    if (!me || !E::TryGetActorLocation(me, at)) return 1e30f;
    float best = 1e30f;
    for (int i = 0; i < kMaxPeers; ++i) {
        if (i == slot) continue;
        void* o = BodyOf(i);
        FVector p{};
        if (!o || !E::TryGetActorLocation(o, p)) continue;
        best = std::min(best, std::sqrt((p.X - at.X) * (p.X - at.X) + (p.Y - at.Y) * (p.Y - at.Y) + (p.Z - at.Z) * (p.Z - at.Z)));
    }
    return best;
}

bool TestMode() {
#if VOTVCOOP_DEV_SSJ_BUTTON
    static int s = -1;
    if (s < 0) {
        char* v = nullptr;
        size_t n = 0;
        s = (_dupenv_s(&v, &n, "VOTVCOOP_JACKCALL_TEST") == 0 && v && v[0] == '1') ? 1 : 0;
        std::free(v);
        if (s) UE_LOGI("jack_calls: VOTVCOOP_JACKCALL_TEST=1 -- every call in order, 15 s after a Jack pick, 20 s apart; "
                       "a rant every ~60 s");
    }
    return s == 1;
#else
    return false;
#endif
}

void Send(const N::JackShopPayload& p, int toSlot) {   // toSlot -1: the host (a client) / everyone (the host)
    N::Session* s = Sess();
    if (!s || !s->connected()) return;
    if (toSlot >= 0 && s->role() == N::Role::Host) s->SendReliableToSlot(toSlot, N::ReliableKind::JackShop, &p, sizeof(p));
    else s->SendReliable(N::ReliableKind::JackShop, &p, sizeof(p));
}

// ---- every peer: a JT row ----
int RowCount(uint8_t scene) {
    static int rows[kJtCount];
    static bool init = false;
    if (!init) {
        init = true;
        for (int& r : rows) r = -1;
    }
    if (scene >= kJtCount) return 0;
    if (rows[scene] < 0) {
        int n = 0;
        coop::hero_chatter::EventLine row;
        while (n < 64 && coop::hero_chatter::FindEventLine(kScenes[scene], n + 1, row)) ++n;
        rows[scene] = n;
        if (n == 0) UE_LOGW("jack_calls: chatter.tsv has no %s rows -- that part stays silent", kScenes[scene]);
    }
    return rows[scene];
}

void Subtitle(const std::string& who, const std::string& text) {
    if (!text.empty()) coop::chat_feed::Push(who + ": " + text, coop::chat_feed::Keep::Transient);
}

// Tim's own row at slot `slot`'s body, on a peer that is not his (the 3D side the others hear).
void PlayTimAt(uint8_t scene, int order, uint8_t slot) {
    if (scene >= kJtCount) return;
    coop::hero_chatter::EventLine row;
    if (!coop::hero_chatter::FindEventLine(kScenes[scene], order, row)) return;
    bool voiced = false;
    if (row.hasClip && HV::ChatLoad(row.file, row.path) > 0) voiced = HV::ChatPlay(row.file, slot, false);
    void* me = coop::jack_actors::WorldCtx();
    void* him = BodyOf(slot);
    FVector a{}, b{};
    if (me && him && E::TryGetActorLocation(me, a) && E::TryGetActorLocation(him, b) &&
        std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z)) <= kHearCm)
        Subtitle("Handsome Jack", row.text);   // the others think he is Jack
    UE_LOGI("jack_calls: slot %u's Tim says %s %d%s", static_cast<unsigned>(slot), kScenes[scene], order,
            voiced ? "" : " (subtitle only)");
}

// ---- the ring and the line bed (kit lane kCallLane) ----
bool g_ringOn = false;   // Tim's peer: his ECHO rings (the others were told)
bool g_lineOn = false;   // Tim's peer: the line bed runs
int64_t g_remoteRing[kMaxPeers] = {};   // the others' peers: slot's ECHO rings since (0: not)
uint32_t g_callId = 0;

bool PlayRingAt(int slot, bool local) {
    if (HV::KitLoad(kRingLoop) < 0) return false;
    return HV::KitPlay(kCallLane, local ? 0 : slot, local, kRingLoop, kRingGain, false, true, kRingRangeCm);
}
void SendRingFx(bool on) {
    N::JackShopPayload p{};
    p.op = N::kJackOpCallRingFx;
    p.slot = LocalSlot();
    p.result = on ? 1 : 0;
    p.seq = g_callId;
    Send(p, -1);   // the host's own to everyone; a client's to the host, which relays it
}
void StartRing() {
    PlayRingAt(0, true);   // not ready yet (clip, device): TickTim tries again
    g_ringOn = true;
    SendRingFx(true);
}
void StopRing() {
    if (!g_ringOn) return;
    g_ringOn = false;
    HV::KitStop(kCallLane, 0, true);
    SendRingFx(false);
}
void StartLine() {
    g_lineOn = true;
    if (HV::KitLoad(kLineLoop) >= 0) HV::KitPlay(kCallLane, 0, true, kLineLoop, kLineGain, false, true);
}
void StopLine() {
    if (!g_lineOn) return;
    g_lineOn = false;
    HV::KitStop(kCallLane, 0, true);
}
// The others' peers: slot `slot`'s ECHO rings at his body, or stops.
void RemoteRing(int slot, bool on) {
    if (slot < 0 || slot >= kMaxPeers || slot == LocalSlot()) return;
    if (on) {
        g_remoteRing[slot] = NowMs();
        PlayRingAt(slot, false);
    } else if (g_remoteRing[slot]) {
        g_remoteRing[slot] = 0;
        HV::KitStop(kCallLane, slot, false);
    }
}

// ---- Tim's peer: the steps of a ring or a call ----
enum : uint8_t { kStepBlip = 1, kStepRow = 2, kStepLine = 3 };
struct Step {
    uint8_t kind = 0;
    uint8_t scene = 0;   // kStepRow
    int order = 1;       // kStepRow; kStepBlip: the take; kStepLine: 1 the bed starts, 0 it stops
};
std::deque<Step> g_steps;
int64_t g_stepAt = 0;   // the next step may start

enum : uint8_t { kIdle = 0, kRinging, kInCall };
uint8_t g_phase = kIdle;
uint8_t g_callCue = 0;
uint8_t g_lead = 0;
int64_t g_ringStart = 0, g_nextPulse = 0;
int g_lastRing = 0, g_lastLead = 0;
int64_t g_winAt = 0;            // the Loader's after-line due (0: none): JT_LOADER_WIN or JT_LOADER_DEAD
uint8_t g_postScene = 0;        // which one (kJtWin / kJtDead)
bool g_wasJack = false;
bool g_rant = false;            // a JT_RANT plays (its steps are queued)
int g_lastRant = 0;
int32_t g_rantRollDay = -1;     // the game day the rant roll was made for
int32_t g_rantHour = -1;        // today's rant hour (-1: none today, or said)
int32_t g_lastRantDay = -100;   // the game day of the last rant (never two days running)
int64_t g_rantDueMs = 0;        // test: the next rant, NowMs (0: not set)
bool g_testSeen = false;        // a test ring reached this peer (the env is read on the host)
// A client: the host's CallState (any Tim's call rings or runs; JT_FIRST has played), and when it last came.
bool g_stBusy = false, g_stFirst = false;
int64_t g_stAt = 0;
constexpr int64_t kStateEveryMs = 10000, kStateStaleMs = 25000;
bool FirstDone();   // JT_FIRST has played in this save (the host's story_once, a client's CallState)

std::mutex g_bossMu;
Boss g_boss;

int PickRow(uint8_t scene, int avoid) {
    const int n = RowCount(scene);
    if (n <= 0) return 0;
    if (n == 1) return 1;
    int r = 0;
    do { r = static_cast<int>(Roll(1, n)); } while (r == avoid);
    return r;
}
void QueueBlip(int take) { g_steps.push_back(Step{kStepBlip, 0, take}); }
void QueueRow(uint8_t scene, int order) {
    if (order > 0) g_steps.push_back(Step{kStepRow, scene, order});
}
void QueueLine(bool on) { g_steps.push_back(Step{kStepLine, 0, on ? 1 : 0}); }
// A call's rows of `scene`, a dial-in blip before each Jack row that cuts in after one of Tim's.
void QueueScene(uint8_t scene) {
    bool timBefore = false;
    for (int o = 1, n = RowCount(scene); o <= n; ++o) {
        coop::hero_chatter::EventLine row;
        const bool tim = coop::hero_chatter::FindEventLine(kScenes[scene], o, row) && row.role == "TIM";
        if (!tim && timBefore) QueueBlip(kFxDial);
        QueueRow(scene, o);
        timBefore = tim;
    }
}

// Plays one step; returns its length in ms.
int64_t PlayStep(const Step& st) {
    if (st.kind == kStepLine) {
        if (st.order) StartLine();
        else StopLine();
        return 0;
    }
    if (st.kind == kStepBlip) {
        if (st.order == kFxHangup) StopLine();   // the static cut is the hang-up's own
        // `line` false: the mod effects group
        HV::WorldPlay(kBlipChannel, kBlipSfx, HV::Event::Step, st.order, true, 0.f, 0.f, 0.f,
                      st.order == kFxDial ? kDialGain : kBlipGain, 0, false);
        const int ms = HV::WorldClipMs(kBlipSfx, HV::Event::Step, st.order);
        const int n = static_cast<int>(sizeof(kFxFallbackMs) / sizeof(kFxFallbackMs[0]));
        return ms > 0 ? ms : kFxFallbackMs[st.order >= 0 && st.order < n ? st.order : 0];
    }
    coop::hero_chatter::EventLine row;
    if (!coop::hero_chatter::FindEventLine(kScenes[st.scene], st.order, row)) return 0;
    const int len = row.hasClip ? HV::ChatLoad(row.file, row.path) : -1;
    const bool tim = row.role == "TIM";
    bool voiced = false;
    if (len > 0) {
        if (tim) {   // his side: unplaced here, at his body for everyone else
            voiced = HV::ChatPlay(row.file, LocalSlot(), true);
        } else {     // Jack over the ECHO: Tim's ears alone
            voiced = HV::ChatPlaySelf(row.file, kJackGain);
        }
    }
    if (tim) {
        N::JackShopPayload p{};
        p.op = N::kJackOpCallLine;
        p.slot = LocalSlot();
        p.cue = st.scene;
        p.cueArg = static_cast<uint8_t>(st.order);
        p.seq = g_callId;
        Send(p, -1);   // the host's own to everyone; a client's to the host, which relays it
    }
    Subtitle(tim ? "Timothy" : "Handsome Jack (ECHO)", row.text);
    UE_LOGI("jack_calls: %s %d (%s)%s", kScenes[st.scene], st.order, row.role.c_str(), voiced ? "" : " (subtitle only)");
    return std::max(800, len > 0 ? len : row.durMs);
}

void TickSteps(int64_t now) {
    if (g_steps.empty() || now < g_stepAt) return;
    const Step st = g_steps.front();
    g_steps.pop_front();
    g_stepAt = now + PlayStep(st) + kGapMs;
}
bool StepsDone(int64_t now) { return g_steps.empty() && now >= g_stepAt; }

void Reply(uint8_t result) {
    N::JackShopPayload p{};
    p.op = N::kJackOpCallReply;
    p.slot = LocalSlot();
    p.result = result;
    p.seq = g_callId;
    p.cue = g_callCue;
    if (IsHost()) {
        HostReply(LocalSlot(), p);
        return;
    }
    Send(p, -1);
}

void StopLocal(const char* why) {
    if (g_phase == kIdle && g_steps.empty()) return;
    UE_LOGI("jack_calls: the ECHO %s stops (%s)", g_rant ? "rant" : "call", why);
    g_steps.clear();
    g_stepAt = 0;
    g_phase = kIdle;
    g_rant = false;
    HV::ChatStopAt();   // Jack's running row (the placed line's voice)
    StopRing();
    StopLine();
}

void OnRing(const N::JackShopPayload& p) {
    g_callId = p.seq;
    g_callCue = p.cue;
    g_lead = p.cueArg;
    if (p.flags) g_testSeen = true;
    const char* busy = nullptr;
    if (!jack_echo_shop::IsJackSkin(coop::local_body::LocalSkinName())) busy = "not Jack";
    else if (!coop::players::Registry::Get().Local()) busy = "no body";
    else if (HV::StoryActive()) busy = "a story event";
    else if (ue_wrap::sleep::IsSleeping()) busy = "asleep";
    else if (g_phase != kIdle) busy = "already on the ECHO";
    else if (g_rant) busy = "Jack's rant";
    if (busy) {
        UE_LOGI("jack_calls: call %u can't ring (%s)", p.seq, busy);
        Reply(N::kJackCallReplyBusy);
        return;
    }
    HV::WorldWarm(kBlipSfx);
    g_phase = kRinging;
    g_ringStart = NowMs();
    g_nextPulse = g_ringStart + kFirstRowMs;   // the ECHO buzzes a moment before Jack starts talking
    StartRing();
    UE_LOGI("jack_calls: call %u rings (%s, lead %u)%s", p.seq, kScenes[SceneOfCue(p.cue)], static_cast<unsigned>(p.cueArg),
            p.flags ? " [test]" : "");
    coop::chat_feed::Push("ECHO: incoming call from Handsome Jack. Answer it with The Boss in your ECHO (Q).",
                          coop::chat_feed::Keep::Transient);
}

// JT_RANT: Jack leaves Tim a one-off rant now and then -- the pickup, the line bed under his row, the hang-up; 2D,
// Tim's ears alone, no answer. Only once JT_FIRST has played, while Tim is alone (nobody within the voice range), no
// call rings or runs and no story event or sleep. One roll a game day (kRantPct, none the day after a rant) for a random
// hour; from that hour it waits, for the rest of that day, until he is alone and free. Test (a test ring seen here, or
// the env on the host): every ~60 s between the calls, no alone rule (as the test rings).
void TickRant(int64_t now, bool jack, bool body) {
    if (g_rant) {
        if (StepsDone(now)) g_rant = false;
        return;
    }
    const bool test = g_testSeen || TestMode();
    const bool busy = g_phase != kIdle || !g_steps.empty() || g_winAt != 0;
    if (!jack || !body || HV::StoryActive() || ue_wrap::sleep::IsSleeping() || (busy && !test)) return;
    if (busy || now < g_stepAt) return;
    int32_t day = -1;
    if (test) {
        if (!g_rantDueMs) g_rantDueMs = now + kTestRantMs;
        if (now < g_rantDueMs) return;
    } else {
        if (!FirstDone()) return;
        int32_t h = 0, m = 0;
        if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, day)) return;
        if (day != g_rantRollDay) {   // a new day (or a load): today's roll
            g_rantRollDay = day;
            g_rantHour = -1;
            const bool yesterday = g_lastRantDay == day - 1;
            if (!yesterday && Roll(1, 100) <= kRantPct)
                g_rantHour = static_cast<int32_t>(Roll(kRantHourFrom, kRantHourTo - 1));
            UE_LOGI("jack_calls: day %d -- %s", day,
                    yesterday ? "no rant (one yesterday)" : g_rantHour >= 0 ? "Jack rants today" : "no rant today");
        }
        if (g_rantHour < 0 || h < g_rantHour) return;
        if (NearestOtherCm(LocalSlot()) < VoiceRangeCm()) return;   // someone near: when he is alone again (today)
    }
    const int row = PickRow(kJtRant, g_lastRant);
    if (row <= 0) {   // no JT_RANT rows: nothing to say
        g_rantHour = -1;
        g_rantDueMs = now + kTestRantMs;
        return;
    }
    g_lastRant = row;
    g_rantHour = -1;
    if (day >= 0) g_lastRantDay = day;
    g_rantDueMs = now + kTestRantMs;
    g_rant = true;
    HV::WorldWarm(kBlipSfx);
    QueueBlip(kFxPickup);
    QueueLine(true);
    QueueRow(kJtRant, row);
    QueueBlip(kFxHangup);
    UE_LOGI("jack_calls: Jack rants (%s %d)%s", kScenes[kJtRant], row, test ? " [test]" : "");
}

void TickTim(int64_t now) {
    const bool jack = jack_echo_shop::IsJackSkin(coop::local_body::LocalSkinName());
    if (jack != g_wasJack) {
        g_wasJack = jack;
        if (jack) HV::WorldWarm(kBlipSfx);
    }
    const bool body = coop::players::Registry::Get().Local() != nullptr;
    if (g_rant && (!jack || !body || HV::StoryActive() || ue_wrap::sleep::IsSleeping()))
        StopLocal(!jack ? "not Jack" : !body ? "no body" : HV::StoryActive() ? "a story event" : "asleep");
    if (g_phase != kIdle && (!jack || !body || HV::StoryActive() || ue_wrap::sleep::IsSleeping())) {
        const bool wasRinging = g_phase == kRinging;
        StopLocal(!jack ? "not Jack" : !body ? "no body" : HV::StoryActive() ? "a story event" : "asleep");
        Reply(wasRinging ? N::kJackCallReplyBusy : N::kJackCallReplyDone);
    }
    TickSteps(now);
    TickRant(now, jack, body);
    // the loops start before their clip or the device is ready: tried again until they sound
    if (g_ringOn && g_phase == kRinging && !HV::KitPlaying(kCallLane, 0, true)) PlayRingAt(0, true);
    if (g_lineOn && !HV::KitPlaying(kCallLane, 0, true) && HV::KitLoad(kLineLoop) >= 0)
        HV::KitPlay(kCallLane, 0, true, kLineLoop, kLineGain, false, true);
    for (int i = 0; i < kMaxPeers; ++i) {   // the others' rings at their bodies
        if (!g_remoteRing[i]) continue;
        if (now - g_remoteRing[i] > kRemoteRingMaxMs || !BodyOf(i)) RemoteRing(i, false);
        else if (!HV::KitPlaying(kCallLane, i, false)) PlayRingAt(i, false);
    }
    if (g_phase == kRinging && StepsDone(now)) {
        if (now - g_ringStart >= kRingForMs) {   // missed: the disconnect tone, Jack's line, then the Loader (the host's)
            g_phase = kIdle;
            StopRing();
            QueueBlip(kFxMissed);
            QueueLine(true);
            QueueRow(kJtMissed, PickRow(kJtMissed, 0));
            QueueBlip(kFxHangup);
            UE_LOGI("jack_calls: call %u missed", g_callId);
            Reply(N::kJackCallReplyMissed);
        } else if (now >= g_nextPulse) {
            g_nextPulse = now + kRingEveryMs;
            g_lastRing = PickRow(kJtRing, g_lastRing);
            QueueRow(kJtRing, g_lastRing);
        }
    }
    if (g_phase == kInCall && StepsDone(now)) {
        g_phase = kIdle;
        UE_LOGI("jack_calls: call %u ends", g_callId);
        Reply(N::kJackCallReplyDone);
    }
    if (g_winAt && now >= g_winAt && g_phase == kIdle && StepsDone(now) && jack && !HV::StoryActive()) {
        g_winAt = 0;
        QueueBlip(kFxPickup);   // Jack's line opens on its own: no ring
        QueueLine(true);
        const uint8_t sc = g_postScene ? g_postScene : kJtWin;
        g_lastLead = PickRow(sc, 0);
        QueueRow(sc, g_lastLead);
        QueueBlip(kFxHangup);
    }
    Boss b;
    b.ringing = g_phase == kRinging;
    b.inCall = g_phase == kInCall;
    const float range = VoiceRangeCm();
    b.rangeM = static_cast<int>(range / 100.f + 0.5f);
    b.canAnswer = b.ringing && NearestOtherCm(LocalSlot()) >= range;
    std::lock_guard<std::mutex> lk(g_bossMu);
    g_boss = b;
}

// ---- HOST: the schedule, per Jack player ----
enum : uint8_t { kHIdle = 0, kHRinging, kHCall, kHLoader };
struct HostTim {
    bool jack = false;
    int64_t since = 0;        // became a Jack in the world
    uint8_t phase = kHIdle;
    int64_t phaseAt = 0;
    uint32_t callId = 0;
    uint8_t cue = 0;
    uint8_t lead = N::kJackCallLeadNone;
    int64_t notBefore = 0;    // the next ring is not tried before
    int64_t nextCheck = 0;
    int testIdx = 0;
};
HostTim g_tim[kMaxPeers];
uint32_t g_callSeq = 0;
int g_callCount = -1;   // per save: answered JT_CALL_N so far (story_once keys jt_call_1..)

int CallCount() {
    if (g_callCount < 0) {
        g_callCount = 0;
        while (g_callCount < 4096 && coop::story_once::Done(("jt_call_" + std::to_string(g_callCount + 1)).c_str())) ++g_callCount;
    }
    return g_callCount;
}
// The next big call's Ring `cue`: 0 JT_FIRST, then 1..10 JT_CALL_N in order, cycling.
uint8_t NextCue() {
    return !coop::story_once::Done("jt_first") ? 0 : static_cast<uint8_t>(CallCount() % kCalls + 1);
}
int32_t g_rollDay = -1;     // the game day today's window roll was made for
bool g_rollHit = false;     // today is the window's call day
// A JT_CALL_N's 7-day window (day 11 on), and the day within it.
int32_t WindowOf(int32_t day) { return (day - kFirstDay - 1) / kWindowDays; }
int32_t WindowDay(int32_t day) { return (day - kFirstDay - 1) % kWindowDays; }
// The host's CallState: sent on a change and every kStateEveryMs.
bool g_sentBusy = false, g_sentFirst = false, g_hostFirst = false;
int64_t g_stateNext = 0, g_firstReadAt = 0;

void SendToSlot(uint8_t slot, const N::JackShopPayload& p) {
    if (slot == LocalSlot()) {
        ApplyFromHost(p);
        return;
    }
    Send(p, slot);
}

// The schedule (Kam 12-12, yamcha_visit's window roll): JT_FIRST on day kFirstDay from its hour, tried all that day
// (a missed one: the next day); then one JT_CALL_N per kWindowDays window from the day after, one roll a day with the
// chance (day in the window + 1) / kWindowDays -- certain on its last day -- ringing from the call's own hour for
// kTryForMin game minutes. Not alone then: HostTick tries again every check within that span.
bool RingDue(HostTim& t, int64_t now, bool test) {
    if (now < t.notBefore) return false;
    if (test) return true;
    if (now - t.since < kMinAfterLoadMs) return false;
    int32_t h = 0, m = 0, day = 0;
    if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, day)) return false;
    const int32_t cur = h * 60 + m;
    if (!coop::story_once::Done("jt_first")) {
        if (day < kFirstDay || coop::story_once::Done(("jt_day_" + std::to_string(day)).c_str())) return false;
        return cur >= kCallHour[0] * 60;
    }
    if (day <= kFirstDay) return false;
    const int32_t w = WindowOf(day);
    if (coop::story_once::Done(("jt_win_" + std::to_string(w)).c_str())) return false;
    if (g_rollDay != day) {
        g_rollDay = day;
        const int pct = (WindowDay(day) + 1) * 100 / kWindowDays;
        g_rollHit = Roll(1, 100) <= pct;
        UE_LOGI("jack_calls: HOST day %d (window %d, %d%%) -- %s", day, w, pct,
                g_rollHit ? "Jack calls today" : "no call today");
    }
    if (!g_rollHit) return false;
    const int32_t at = kCallHour[NextCue()] * 60;
    return cur >= at && cur < at + kTryForMin;
}

void HostRing(uint8_t slot, HostTim& t, int64_t now, bool test) {
    t.callId = ++g_callSeq;
    if (test) t.cue = static_cast<uint8_t>(t.testIdx % (kCalls + 1));
    else t.cue = NextCue();
    t.phase = kHRinging;
    t.phaseAt = now;
    N::JackShopPayload p{};
    p.op = N::kJackOpCallRing;
    p.slot = slot;
    p.seq = t.callId;
    p.cue = t.cue;
    p.cueArg = t.lead;
    p.flags = test ? 1 : 0;
    UE_LOGI("jack_calls: HOST rings slot %u: call %u (%s, lead %u)%s", static_cast<unsigned>(slot), t.callId,
            kScenes[SceneOfCue(t.cue)], static_cast<unsigned>(t.lead), test ? " [test]" : "");
    SendToSlot(slot, p);
}

// A call happened (answered or missed): no other ring that game day, and a JT_CALL_N spends its window, in this save.
void MarkDay(uint8_t cue) {
    int32_t h = 0, m = 0, day = 0;
    if (!ue_wrap::daynightcycle::ReadTimeZ(h, m, day)) return;
    coop::story_once::Mark(("jt_day_" + std::to_string(day)).c_str());
    if (cue != 0 && day > kFirstDay) coop::story_once::Mark(("jt_win_" + std::to_string(WindowOf(day))).c_str());
}

// The CallState to every peer: on a change, and every kStateEveryMs (a joiner learns it).
void HostState(int64_t now) {
    if (now >= g_firstReadAt) {
        g_firstReadAt = now + 2000;
        g_hostFirst = coop::story_once::Done("jt_first");
    }
    const bool busy = HostCallBusy();
    if (busy == g_sentBusy && g_hostFirst == g_sentFirst && now < g_stateNext) return;
    if (busy != g_sentBusy) UE_LOGI("jack_calls: HOST a call %s -- the other lines %s", busy ? "is on" : "is over",
                                    busy ? "wait" : "go on");
    g_sentBusy = busy;
    g_sentFirst = g_hostFirst;
    g_stateNext = now + kStateEveryMs;
    N::JackShopPayload p{};
    p.op = N::kJackOpCallState;
    p.result = busy ? 1 : 0;
    p.cue = g_hostFirst ? 1 : 0;
    Send(p, -1);
}

void HostTick(int64_t now) {
    const bool test = TestMode();
    const bool world = coop::jack_actors::WorldCtx() != nullptr;
    for (int i = 0; i < kMaxPeers; ++i) {
        HostTim& t = g_tim[i];
        const bool jack = world && BodyOf(i) && jack_echo_shop::IsJackSkin(SkinOfSlot(i));
        if (jack != t.jack) {
            if (jack) {
                const uint8_t lead = t.lead;
                const bool loader = t.phase == kHLoader;
                const int testIdx = t.testIdx;   // a respawn picks the test calls up where they were
                t = HostTim{};
                t.jack = true;
                t.since = now;
                t.lead = lead;
                t.testIdx = testIdx;
                if (loader) { t.phase = kHLoader; t.phaseAt = now; }
                if (test) t.notBefore = now + kTestFirstMs;
                UE_LOGI("jack_calls: HOST slot %d is a Jack -- %s", i,
                        test ? "the test calls start in 15 s"
                             : !coop::story_once::Done("jt_first") ? "his first call on game day 10"
                                                                   : "one call a 7-day window");
            } else {
                t.jack = false;   // down, gone or another hero: no ring; a Loader out stays out (its end is still heard)
                if (t.phase == kHRinging || t.phase == kHCall) t.phase = kHIdle;
            }
        }
        if (!t.jack) continue;
        switch (t.phase) {
        case kHRinging:
            if (now - t.phaseAt > kRingTimeoutMs) { t.phase = kHIdle; t.notBefore = now + kRetryMs; }
            continue;
        case kHCall:
            if (now - t.phaseAt > kCallTimeoutMs) t.phase = kHIdle;
            continue;
        case kHLoader:
            if (!coop::hyperion_bots::HunterOut(static_cast<uint8_t>(i)) && now - t.phaseAt > kLoaderGraceMs) {
                UE_LOGI("jack_calls: HOST slot %d's Loader is gone without an end -- DEAD", i);
                HostLoaderEnded(static_cast<uint8_t>(i), N::kJackCallLeadDead);
            }
            continue;
        default: break;
        }
        if (now < t.nextCheck) continue;
        t.nextCheck = now + kCheckMs;
        if (!RingDue(t, now, test)) continue;
        if (HV::StoryActive() || ue_wrap::sleep::IsSleeping()) continue;
        if (HostCallBusy()) continue;   // another Tim's call: one at a time
        if (!test && NearestOtherCm(i) < VoiceRangeCm()) continue;   // Tim must be alone when it starts
        HostRing(static_cast<uint8_t>(i), t, now, test);
    }
}

}  // namespace

// HOST: Tim's peer answers about call `p.seq`.
void HostReply(uint8_t slot, const N::JackShopPayload& p) {
    if (slot >= kMaxPeers) return;
    HostTim& t = g_tim[slot];
    if (p.seq != t.callId) return;
    const int64_t now = NowMs();
    const bool test = TestMode();
    switch (p.result) {
    case N::kJackCallReplyAnswered:
        if (t.phase != kHRinging) return;
        t.phase = kHCall;
        t.phaseAt = now;
        t.lead = N::kJackCallLeadNone;
        if (!test) {
            MarkDay(t.cue);
            if (t.cue == 0) {
                coop::story_once::Mark("jt_first");
            } else {
                const int n = CallCount();
                coop::story_once::Mark(("jt_call_" + std::to_string(n + 1)).c_str());
                g_callCount = n + 1;
            }
        }
        UE_LOGI("jack_calls: HOST slot %u answered call %u", static_cast<unsigned>(slot), t.callId);
        return;
    case N::kJackCallReplyMissed:
        if (t.phase != kHRinging) return;
        UE_LOGI("jack_calls: HOST slot %u missed call %u -- the EXP-Loader", static_cast<unsigned>(slot), t.callId);
        if (!test) MarkDay(t.cue);
        if (coop::hyperion_bots::HostSendHunter(slot) != 0) {
            t.phase = kHLoader;
            t.phaseAt = now;
        } else {
            t.phase = kHIdle;
            t.notBefore = now + (test ? kTestGapMs : kRetryMs);
        }
        return;
    case N::kJackCallReplyBusy:
        if (t.phase != kHRinging) return;
        t.phase = kHIdle;
        t.notBefore = now + (test ? kTestGapMs : kRetryMs);   // the day is not used up: tried again
        return;
    case N::kJackCallReplyDone:
        if (t.phase != kHCall && t.phase != kHRinging) return;
        t.phase = kHIdle;
        if (test) {
            ++t.testIdx;
            t.notBefore = now + kTestGapMs;
        }
        UE_LOGI("jack_calls: HOST slot %u's call %u is over", static_cast<unsigned>(slot), t.callId);
        return;
    default:
        return;
    }
}

// Tim's peer: a Ring or a Loader end from the host (or the host's own, straight in).
void ApplyFromHost(const N::JackShopPayload& p) {
    if (p.op == N::kJackOpCallRing) {
        OnRing(p);
    } else if (p.op == N::kJackOpCallLoader) {
        UE_LOGI("jack_calls: the Loader ended (%s)", p.result == N::kJackCallLeadWin ? "WIN: it got him" : "DEAD: he lived");
        // Kam 12-12: Jack's Loader line is its own ECHO message right after the Loader ends (it got him, or he
        // killed it), never the opening of the next answered call.
        g_postScene = p.result == N::kJackCallLeadWin ? kJtWin : kJtDead;
        g_winAt = NowMs() + kWinLineMs;
    }
}

void SetSession(N::Session* s) { g_session.store(s, std::memory_order_release); }

void Tick() {
    const int64_t now = NowMs();
    TickTim(now);
    if (IsHost()) {
        HostTick(now);
        HostState(now);
    }
}

void OnDisconnect() {
    // A host whose last client left keeps its own calls (the session lives on); clients' slots are dropped by HostTick.
    if (N::Session* s = Sess(); s && s->running() && s->role() == N::Role::Host) return;
    StopLocal("the session ended");
    for (int i = 0; i < kMaxPeers; ++i) RemoteRing(i, false);
    g_winAt = 0;
    g_testSeen = false;
    g_rantRollDay = g_rantHour = -1;
    g_lastRantDay = -100;
    g_rantDueMs = 0;
    for (HostTim& t : g_tim) t = HostTim{};
    g_callCount = -1;
    g_rollDay = -1;
    g_rollHit = false;
    g_stBusy = g_stFirst = false;
    g_stAt = 0;
    g_sentBusy = g_sentFirst = g_hostFirst = false;
    g_stateNext = g_firstReadAt = 0;
    std::lock_guard<std::mutex> lk(g_bossMu);
    g_boss = Boss{};
}

void OnReliable(const N::JackShopPayload& p, int senderSlot) {
    if (senderSlot < 0 || senderSlot >= kMaxPeers) return;
    const bool host = IsHost();
    switch (p.op) {
    case N::kJackOpCallRing:
    case N::kJackOpCallLoader:
        if (!host) ApplyFromHost(p);
        return;
    case N::kJackOpCallReply:
        if (host) HostReply(static_cast<uint8_t>(senderSlot), p);
        return;
    case N::kJackOpCallLine:
        if (host) {   // a Jack's own row: judged (his slot, a call on), played at his body here, then relayed
            const HostTim& t = g_tim[senderSlot];
            if (!t.jack || t.phase != kHCall || p.cue >= kJtCount) return;
            N::JackShopPayload out = p;
            out.slot = static_cast<uint8_t>(senderSlot);
            PlayTimAt(out.cue, out.cueArg, out.slot);
            Send(out, -1);
        } else if (p.slot != LocalSlot()) {
            PlayTimAt(p.cue, p.cueArg, p.slot);
        }
        return;
    case N::kJackOpCallRingFx:
        if (host) {   // a Jack's ECHO rings or stops: judged (his slot; a start only while his call rings), then relayed
            const HostTim& t = g_tim[senderSlot];
            if (p.result && (!t.jack || t.phase != kHRinging || p.seq != t.callId)) return;
            N::JackShopPayload out = p;
            out.slot = static_cast<uint8_t>(senderSlot);
            RemoteRing(out.slot, out.result != 0);
            Send(out, -1);
        } else if (p.slot != LocalSlot()) {
            RemoteRing(p.slot, p.result != 0);
        }
        return;
    case N::kJackOpCallState:
        if (!host) {
            g_stBusy = p.result != 0;
            g_stFirst = p.cue != 0;
            g_stAt = NowMs();
        }
        return;
    default:
        return;
    }
}

bool HostCallBusy() {
    for (const HostTim& t : g_tim)
        if (t.phase == kHRinging || t.phase == kHCall) return true;
    return false;
}

bool CallBusy() {
    if (IsHost()) return HostCallBusy();
    if (g_phase != kIdle) return true;   // this peer's own call
    return g_stBusy && NowMs() - g_stAt < kStateStaleMs;
}

namespace {
bool FirstDone() {
    return IsHost() ? g_hostFirst : g_stFirst;   // the host's: story_once, read every 2 s (HostState)
}
}  // namespace

void HostLoaderEnded(uint8_t target, uint8_t lead) {
    if (target >= kMaxPeers) return;
    HostTim& t = g_tim[target];
    t.lead = lead;
    if (t.phase == kHLoader) t.phase = kHIdle;
    t.notBefore = NowMs() + (TestMode() ? kTestGapMs : kRetryMs);
    N::JackShopPayload p{};
    p.op = N::kJackOpCallLoader;
    p.slot = target;
    p.result = lead;
    UE_LOGI("jack_calls: HOST slot %u's Loader ended -- %s", static_cast<unsigned>(target),
            lead == N::kJackCallLeadWin ? "WIN" : "DEAD");
    SendToSlot(target, p);
}

Boss GetBoss() {
    std::lock_guard<std::mutex> lk(g_bossMu);
    return g_boss;
}

bool Answer() {
    if (g_phase != kRinging) return false;
    const float range = VoiceRangeCm();
    if (NearestOtherCm(LocalSlot()) < range) return false;
    g_steps.clear();
    g_stepAt = 0;
    HV::ChatStopAt();   // the ring line
    StopRing();
    g_phase = kInCall;
    QueueBlip(kFxPickup);
    QueueLine(true);
    const uint8_t scene = SceneOfCue(g_callCue);
    QueueScene(scene);
    QueueBlip(kFxHangup);
    UE_LOGI("jack_calls: call %u answered -- %s", g_callId, kScenes[scene]);
    Reply(N::kJackCallReplyAnswered);
    return true;
}

}  // namespace coop::jack_calls
