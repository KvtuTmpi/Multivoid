// coop/player/miku_quirks.cpp -- Miku's music box, wake alarm and PoPiPo run. See the header.

#include "coop/world/teto_visit.h"
#include "coop/player/miku_quirks.h"

#include "coop/comms/chat_feed.h"
#include "coop/player/hero_passives.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/skin_effects.h"
#include "ue_wrap/actors/sleep.h"
#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/daynightcycle.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace coop::miku_quirks {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;
namespace V  = ue_wrap::vitals;
using HV = coop::hero_voice::Event;

// goku_quirks watches updateSpeed too; the gate runs every watch on a call, each with its own tag, and only one skin
// is worn at a time, so the two multipliers never meet.
UE_FACT_FN(kRowSpeed, "miku_quirks", L"mainPlayer_C", L"updateSpeed", Declared);
constexpr int kTagSpeed = 0x4D4B5053;  // 'MKPS'

constexpr const char* kSkinPrefix = "hatsune_miku_";
constexpr const char* kTestSkin   = "hatsune_miku_diva01";

// Kam's run: 20 s of charge (the song's "WEEE" lands 20.0 s into the file), then 2x run until the song ends.
constexpr int64_t kChargeMs = 20000;
constexpr int64_t kSongMs   = 178800;
constexpr float   kRunMul   = 2.f;
// "Moving": a horizontal speed above this, so leaning on sprint against a wall is not running.
constexpr float   kMinRunSpeed = 50.f;
// A run survives a dip this short (a jump's landing, a doorway, one frame of a slow read), so only a real stop resets
// the bar. Anything longer is stopping.
constexpr int64_t kStopGraceMs = 350;

// After isSleep falls the nightmare's dream may still be on its way (the roll calls wakeup() and then createDream()),
// so the alarm waits this long for a dream to show before it rings.
constexpr int64_t kWakeConfirmMs = 1500;
// A client's rest is held at the normal rate (coop/player/sleep_rest), so its hours asleep are worked out as the
// native sleep would have run them: the game's x20.
constexpr float kSleepDilation = 20.f;
constexpr float kMinSleepHours = 1.f;

// Her powers cost sleep (Kam 12-12 "3 debuffs": "Miku loses Sleep when she uses her powers (Down to 10% and cant use her
// powers til its back up)"). The sleep meter (vitals Field::Sleep) is 0..100, 100 rested. A power's start costs its
// points (the PoPiPo run kRunStartSleep), the boost drains kBoostSleepPerS while it is on; neither takes her under
// kSleepFloor. At or under it she is too sleepy: every power refuses until the meter is over kSleepReady again.
constexpr float   kSleepFloor = 10.f;
constexpr float   kSleepReady = 30.f;
constexpr float   kRunStartSleep = 5.f;
constexpr float   kBoostSleepPerS = 2.f;
constexpr int64_t kBoostDrainStepMs = 250;   // the boost's drain is written this often
constexpr int64_t kSleepySayMs = 8000;       // the "Too sleepy" line, at most this often

bool g_installed = false;
bool g_watchSpeed = false;
bool g_tired = false;            // at the floor: her powers wait for kSleepReady
int64_t g_sleepySaidAt = 0;
int64_t g_drainAt = 0;           // the boost's drain was last written here (0: not boosting)

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool IsMiku() { return coop::local_body::LocalSkinName().rfind(kSkinPrefix, 0) == 0; }

// mainPlayer_C and CharacterMovementComponent member offsets, resolved once from the live classes.
struct Offs {
    void* cls = nullptr;
    int32_t deadByte = -1; uint8_t deadMask = 0;
    int32_t runByte = -1;  uint8_t runMask = 0;
    void* cmCls = nullptr;
    int32_t maxWalk = -1, moveMode = -1;
} g_o;

bool Resolve(void* player) {
    void* cls = R::ClassOf(player);
    if (!cls) return false;
    if (g_o.cls != cls) {
        Offs o;
        o.cls = cls;
        R::FindBoolProperty(cls, L"dead", o.deadByte, o.deadMask);
        R::FindBoolProperty(cls, L"input_run", o.runByte, o.runMask);
        UE_LOGI("miku_quirks: mainPlayer_C dead=%d run=%d", o.deadByte, o.runByte);
        g_o = o;
    }
    void* cm = E::GetCharacterMovementComponent(player);
    if (cm && R::ClassOf(cm) != g_o.cmCls) {
        g_o.cmCls = R::ClassOf(cm);
        g_o.maxWalk = R::FindPropertyOffset(g_o.cmCls, L"MaxWalkSpeed");
        g_o.moveMode = R::FindPropertyOffset(g_o.cmCls, L"MovementMode");
        UE_LOGI("miku_quirks: movement maxWalk=%d mode=%d", g_o.maxWalk, g_o.moveMode);
    }
    return true;
}

bool GetBit(void* p, int32_t byte, uint8_t mask) { return p && byte >= 0 && (static_cast<uint8_t*>(p)[byte] & mask) != 0; }
float* FloatAt(void* p, int32_t off) { return p && off >= 0 ? reinterpret_cast<float*>(static_cast<uint8_t*>(p) + off) : nullptr; }

// --- her powers' sleep cost ----------------------------------------------------------------------------------------
float SleepNow() {
    float v = 0.f;
    return V::Read(V::Field::Sleep, &v) && std::isfinite(v) ? v : -1.f;
}

void SaySleepy(int64_t now) {
    if (g_sleepySaidAt != 0 && now - g_sleepySaidAt < kSleepySayMs) return;
    g_sleepySaidAt = now;
    coop::chat_feed::Push("Miku: Too sleepy... (her powers are back once her sleep is over 30%)",
                          coop::chat_feed::Keep::Transient);
}

// Ready: not too sleepy. The meter at or under the floor (her powers or the day did it) makes her tired; over
// kSleepReady rests her again. An unread meter keeps what was known.
bool Ready() {
    if (!coop::hero_passives::RuleOn()) { g_tired = false; return true; }
    const float sl = SleepNow();
    if (sl < 0.f) return !g_tired;
    const bool was = g_tired;
    if (sl <= kSleepFloor + 0.01f) g_tired = true;
    else if (sl > kSleepReady) g_tired = false;
    if (g_tired != was)
        UE_LOGI("miku_quirks: sleep %.1f -- %s", static_cast<double>(sl),
                g_tired ? "too sleepy, her powers wait for 30" : "rested, her powers are back");
    return !g_tired;
}

// `pts` of sleep off, never under the floor. False (nothing taken) when she is too sleepy.
bool TakeSleep(float pts) {
    if (!Ready()) return false;
    if (!coop::hero_passives::RuleOn() || !(pts > 0.f)) return true;
    const float sl = SleepNow();
    if (sl < 0.f) return true;   // an unread meter costs nothing
    const float to = (std::max)(kSleepFloor, sl - pts);
    if (to < sl) V::Write(V::Field::Sleep, to);
    if (to <= kSleepFloor + 0.01f && !g_tired) {
        g_tired = true;
        UE_LOGI("miku_quirks: her powers took her sleep to %.1f -- too sleepy, they wait for 30", static_cast<double>(to));
    }
    return true;
}

// --- the test's levers (VOTVCOOP_MIKU_TEST only) ------------------------------------------------------------------
bool  g_testForceRun = false;    // counts as running whatever the input and the speed say
int   g_testSleep = -1;          // -1 the game's own flag; 0 awake, 1 asleep
float g_testHoursBonus = 0.f;    // added to the hours slept, so a short forced sleep can qualify
int   g_alarms = 0;              // alarms rung, for the test log

// --- running ------------------------------------------------------------------------------------------------------
// Sprint held, moving, on her feet or in the air of a jump (a jump mid-run is not a stop), and alive. EMovementMode:
// 1 walking, 3 falling.
bool RunningNow(void* me) {
    if (g_testForceRun) return true;
    if (GetBit(me, g_o.deadByte, g_o.deadMask)) return false;
    if (!GetBit(me, g_o.runByte, g_o.runMask)) return false;
    void* cm = E::GetCharacterMovementComponent(me);
    if (cm && g_o.moveMode >= 0) {
        const uint8_t mode = static_cast<uint8_t*>(cm)[g_o.moveMode];
        if (mode != 1 && mode != 3) return false;
    }
    const ue_wrap::FVector v = E::GetActorVelocity(me);
    return std::sqrt(v.X * v.X + v.Y * v.Y) > kMinRunSpeed;
}

// The day NUMBER (timeZ.Z), as goku_quirks reads it for his daily save.
int GameDay() {
    int32_t h = 0, m = 0, d = 0;
    if (ue_wrap::daynightcycle::ReadTimeZ(h, m, d)) return d;
    if (ue_wrap::daynightcycle::ReadSavedTime(h, m, d)) return d;
    return -1;
}

bool g_running = false;
int64_t g_runAt = 0;
int64_t g_lastRunSeen = 0;
bool g_boosted = false;
void* g_boostPawn = nullptr;
int g_usedDay = -1000;          // the in-game day whose song she ran to the end
bool g_spentSaid = false;        // the refusal is logged once per run attempt, not per frame

std::atomic<uint32_t> g_hud{0};  // bit 31 show, bit 30 boosted, low 16 bits the fill (0..65535)

void PublishHud(bool show, float frac, bool boosted) {
    const float f = std::clamp(frac, 0.f, 1.f);
    const uint32_t v = (show ? 0x80000000u : 0u) | (boosted ? 0x40000000u : 0u) |
                       static_cast<uint32_t>(f * 65535.f + 0.5f);
    g_hud.store(v, std::memory_order_release);
}

void RerunUpdateSpeed(void* me) {   // the game's own speed pick, so the boost on or off lands at once
    static void* fn = nullptr;
    if (!fn) fn = R::FindFunction(R::ClassOf(me), L"updateSpeed");
    if (!fn) return;
    ue_wrap::ParamFrame f(fn);
    if (f.valid()) ue_wrap::Call(me, f);
}

// updateSpeed sets MaxWalkSpeed from the game's own rules (sprint, agility, hunger); the boost doubles what it set,
// only while she sprints, so walking stays as it is.
void OnSpeedPost(const SG::Call& c) {
    void* me = coop::players::Registry::Get().Local();
    if (!g_boosted || !me || c.object != me) return;
    if (!g_testForceRun && !GetBit(me, g_o.runByte, g_o.runMask)) return;
    if (float* w = FloatAt(E::GetCharacterMovementComponent(me), g_o.maxWalk)) *w *= kRunMul;
}

void BoostOn(void* me) {
    if (g_boosted) return;
    g_boosted = true;
    g_boostPawn = me;
    RerunUpdateSpeed(me);
    coop::skin_effects::SetMikuGlow(me, true);
    coop::hero_voice::PlayEvent(HV::GlowOn);
    UE_LOGI("miku_quirks: WEEE -- 2x run and the blue glow on");
}

void BoostOff(void* me) {
    if (!g_boosted) return;
    g_boosted = false;
    void* pawn = g_boostPawn;
    g_boostPawn = nullptr;
    coop::hero_voice::PlayEvent(HV::GlowOff);
    if (pawn && R::IsLive(pawn)) coop::skin_effects::SetMikuGlow(pawn, false);
    // Only the pawn the boost was on is re-run: a newer pawn never had it.
    if (me && me == pawn && R::IsLive(me)) RerunUpdateSpeed(me);
    UE_LOGI("miku_quirks: boost and glow off");
}

void StartRun(int64_t now) {
    if (coop::teto_visit::Singing()) {   // Kam 12-12: no PoPiPo over Teto's duet
        static int64_t s_said = 0;
        if (now - s_said > 10000) { s_said = now; UE_LOGI("miku_quirks: run -- Teto's song is on, no PoPiPo"); }
        return;
    }
    const int day = GameDay();
    if (day >= 0 && day == g_usedDay) {   // today's song is spent (a day that did not read never refuses)
        if (!g_spentSaid) { g_spentSaid = true; UE_LOGI("miku_quirks: run -- today's song (day %d) is spent", day); }
        return;
    }
    if (!Ready()) { SaySleepy(now); return; }   // too sleepy for PoPiPo; plain running costs nothing (Kam 12-13)
    g_running = true;
    g_runAt = now;
    coop::hero_voice::PlayEvent(HV::Song);
    UE_LOGI("miku_quirks: running -- PoPiPo from the start, bar charging (day %d)", day);
}

// `playedOut`: the song ran to its end, which spends the day and needs no stop (it has ended on every peer by itself).
void EndRun(void* me, const char* why, bool playedOut) {
    if (!g_running) return;
    g_running = false;
    if (!playedOut) coop::hero_voice::PlayEvent(HV::SongStop);
    BoostOff(me);
    if (playedOut) {
        const int day = GameDay();
        if (day >= 0) g_usedDay = day;   // a day that did not read spends nothing
    }
    UE_LOGI("miku_quirks: run over (%s) after %.1f s%s", why, static_cast<double>(NowMs() - g_runAt) / 1000.0,
            playedOut ? " -- the song played out: no more today" : "");
}

void TickRun(void* me, bool miku, int64_t now) {
    if (!miku) { EndRun(me, "skin changed", false); PublishHud(false, 0.f, false); return; }
    const bool raw = RunningNow(me);
    if (raw) g_lastRunSeen = now;
    else g_spentSaid = false;   // a new attempt may say it again
    bool asleep = false;
    float s = 0.f;
    if (g_testSleep >= 0) asleep = g_testSleep == 1;
    else if (V::Read(V::Field::Sleeping, &s)) asleep = s != 0.f;
    const bool dead = GetBit(me, g_o.deadByte, g_o.deadMask);
    const bool running = !dead && !asleep && (raw || (g_running && now - g_lastRunSeen < kStopGraceMs));
    if (!g_running && running && raw) StartRun(now);
    else if (g_running && coop::teto_visit::Singing()) EndRun(me, "Teto's song", false);
    else if (g_running && !running) EndRun(me, dead ? "died" : asleep ? "asleep" : "stopped", false);
    if (!g_running) { PublishHud(false, 0.f, false); return; }
    const int64_t t = now - g_runAt;
    if (t >= kSongMs) { EndRun(me, "song done", true); PublishHud(false, 0.f, false); return; }
    if (!g_boosted && t >= kChargeMs) {   // the power itself: its start cost lands when the boost kicks in
        if (TakeSleep(kRunStartSleep)) BoostOn(me);
        else { SaySleepy(now); EndRun(me, "too sleepy", false); PublishHud(false, 0.f, false); return; }
    }
    if (!g_boosted) g_drainAt = 0;
    else if (g_drainAt == 0) g_drainAt = now;
    else if (now - g_drainAt >= kBoostDrainStepMs) {   // the boost drains her sleep while it is on
        const float pts = kBoostSleepPerS * static_cast<float>(now - g_drainAt) / 1000.f;
        g_drainAt = now;
        if (!TakeSleep(pts) || g_tired) {
            SaySleepy(now);
            EndRun(me, "too sleepy", false);
            PublishHud(false, 0.f, false);
            return;
        }
    }
    if (g_boosted) {
        // A new pawn mid-boost (respawn, level change): it has neither the glow nor the faster speed yet.
        // The old pawn, if it is still live, loses its glow first.
        if (me != g_boostPawn) {
            if (g_boostPawn && R::IsLive(g_boostPawn)) coop::skin_effects::SetMikuGlow(g_boostPawn, false);
            g_boostPawn = me;
            RerunUpdateSpeed(me);
        }
        coop::skin_effects::SetMikuGlow(me, true);   // nothing happens while the light is live
    }
    PublishHud(true, static_cast<float>(t) / static_cast<float>(kChargeMs), g_boosted);
}

// --- sleeping -----------------------------------------------------------------------------------------------------
enum class Rest { Awake, Asleep, WakePending };
Rest g_rest = Rest::Awake;
int64_t g_sleepAt = 0, g_wakeAt = 0, g_dilationAt = 0;
float g_startTotal = 0.f, g_lastTotal = 0.f;
// The clock read at the rest's start and at least once since; the hours by the clock need both.
bool g_haveStart = false, g_haveEnd = false, g_sawDilation = false;
// The cycle's rates, read while asleep (the last good read wins): realtime mode, and the rate the cycle adds at.
bool g_ratesRead = false, g_realtime = false;
float g_rate = 1.f;
float g_hoursSlept = 0.f;

// The cycle's rates, as daynightcycle.h has the tick add them: diffMult * settingMultiplayer * sleepingTimeDilation
// (the same product sleep_drill checks), a dilation not read counting as 1.
void ReadSleepRates() {
    ue_wrap::daynightcycle::Rates r;
    if (!ue_wrap::daynightcycle::ReadRates(r)) return;
    g_ratesRead = true;
    g_realtime = r.realtime;
    if (r.diffMult > 0.f && r.settingMultiplayer > 0.f)
        g_rate = r.diffMult * r.settingMultiplayer * (r.sleepingTimeDilation > 0.f ? r.sleepingTimeDilation : 1.f);
}

// In-game hours from the sleep's start to its end. The host (and single player) runs the native x20, so its world
// clock has the answer; a connected client's clock is the host's at the normal rate (sleep_rest holds its dilation at
// 1), so for it the real seconds asleep are run through the game's own rate at x20. The global dilation tells the two
// apart: above 1 while asleep only where the native speed-up runs. In realtime mode the clock is the machine's own,
// so an hour asleep is an hour.
float HoursSlept() {
    float maxTime = 0.f;
    if (!ue_wrap::daynightcycle::ReadMaxTime(maxTime) || !(maxTime > 0.f)) return g_testHoursBonus;
    const float hourUnits = maxTime / 24.f;
    const bool haveClock = g_haveStart && g_haveEnd;
    const float clockHours = haveClock ? (g_lastTotal - g_startTotal) / hourUnits : 0.f;
    const float realS = static_cast<float>(g_wakeAt - g_sleepAt) / 1000.f;
    if (!g_ratesRead) ReadSleepRates();   // never read while asleep (a rest of one frame): try once now
    float realHours = 0.f;
    float h = 0.f;
    if (g_realtime) {
        realHours = realS / 3600.f;
        h = realHours;
    } else {
        realHours = realS * kSleepDilation * g_rate / hourUnits;
        h = !haveClock ? realHours : g_sawDilation ? clockHours : std::max(clockHours, realHours);
    }
    UE_LOGI("miku_quirks: slept %.1f real s -> clock %.2f h (read %d), rate %.2f h (x%.2f, realtime %d), dilation seen "
            "%d -> %.2f h (+%.2f test)", static_cast<double>(realS), static_cast<double>(clockHours), haveClock ? 1 : 0,
            static_cast<double>(realHours), static_cast<double>(g_rate), g_realtime ? 1 : 0, g_sawDilation ? 1 : 0,
            static_cast<double>(h), static_cast<double>(g_testHoursBonus));
    return h + g_testHoursBonus;
}

bool ReadClockInto(float& total) {
    float t = 0.f, day = 0.f, scale = 0.f;
    if (!ue_wrap::daynightcycle::ReadClock(t, day, scale)) return false;
    total = t;
    return true;
}

void TickSleep(bool miku, int64_t now) {
    float sl = 0.f, dr = 0.f;
    bool sleeping = false, dreaming = false;
    if (g_testSleep >= 0) {
        sleeping = g_testSleep == 1;
    } else {
        if (!V::Read(V::Field::Sleeping, &sl)) return;   // no gamemode yet: nothing to tell
        sleeping = sl != 0.f;
        dreaming = V::Read(V::Field::Dreaming, &dr) && dr != 0.f;
    }
    switch (g_rest) {
    case Rest::Awake:
        // The rising edge into a real rest; a nightmare is not one.
        if (miku && sleeping && !dreaming) {
            g_rest = Rest::Asleep;
            g_sleepAt = now;
            g_dilationAt = 0;
            g_haveEnd = false;
            g_sawDilation = false;
            g_ratesRead = false;
            g_realtime = false;
            g_rate = 1.f;
            g_haveStart = ReadClockInto(g_startTotal);
            g_lastTotal = g_startTotal;
            ReadSleepRates();
            coop::hero_voice::PlayEvent(HV::SleepLoop);
            UE_LOGI("miku_quirks: asleep -- the music box at 20%%");
        }
        break;
    case Rest::Asleep:
        if (!miku || dreaming) {
            coop::hero_voice::PlayEvent(HV::SleepStop);
            g_rest = Rest::Awake;
            UE_LOGI("miku_quirks: rest ended without a wake (%s) -- no alarm", !miku ? "skin changed" : "a nightmare");
            break;
        }
        if (sleeping) {
            if (ReadClockInto(g_lastTotal)) g_haveEnd = true;
            if (now - g_dilationAt >= 1000) {   // reflected calls: once a second is plenty
                g_dilationAt = now;
                if (g_testSleep < 0 && ue_wrap::sleep::GetGlobalTimeDilation() > 1.5f) g_sawDilation = true;
                ReadSleepRates();   // while asleep, as the rest runs, not only at the wake
            }
            break;
        }
        // The falling edge: the music box stops now; the alarm waits to see whether a dream follows.
        coop::hero_voice::PlayEvent(HV::SleepStop);
        g_wakeAt = now;
        g_hoursSlept = HoursSlept();
        g_rest = Rest::WakePending;
        break;
    case Rest::WakePending:
        if (dreaming) {
            g_rest = Rest::Awake;
            UE_LOGI("miku_quirks: woke into a nightmare -- no alarm");
        } else if (sleeping) {
            g_rest = Rest::Awake;   // straight back to bed: the next rising edge starts a new rest
        } else if (now - g_wakeAt >= kWakeConfirmMs) {
            g_rest = Rest::Awake;
            if (miku && g_hoursSlept >= kMinSleepHours) {
                coop::hero_voice::PlayEvent(HV::Wake);
                ++g_alarms;
                UE_LOGI("miku_quirks: woke after %.2f in-game h -- the Miku alarm", static_cast<double>(g_hoursSlept));
            } else {
                UE_LOGI("miku_quirks: woke after %.2f in-game h -- under an hour, no alarm",
                        static_cast<double>(g_hoursSlept));
            }
        }
        break;
    }
}

}  // namespace

void Install() {
    if (!g_watchSpeed) g_watchSpeed = SG::WatchName(kRowSpeed, kTagSpeed, nullptr, &OnSpeedPost);
    g_installed = g_watchSpeed;
    static int s_logged = 0;
    if (!g_installed && s_logged++ == 0) UE_LOGW("miku_quirks: the script gate refused the updateSpeed watch -- retried");
}

bool PowerReady() { return Ready(); }

bool PowerCost(float points) {
    if (TakeSleep(points)) return true;
    SaySleepy(NowMs());
    return false;
}

Hud GetHud() {
    const uint32_t v = g_hud.load(std::memory_order_acquire);
    Hud h;
    h.show = (v & 0x80000000u) != 0;
    h.boosted = (v & 0x40000000u) != 0;
    h.frac = static_cast<float>(v & 0xFFFFu) / 65535.f;
    return h;
}

namespace {

// VOTVCOOP_MIKU_TEST=1: puts on Miku at 80 s, forces a 25 s run (bar, song ramp, the WEEE boost and glow at 20 s),
// logs every 2 s, stops and logs the reset; then two forced sleeps, a short one (no alarm expected) and one given an
// extra in-game hour (the alarm expected). Times are real seconds from the first Tick, so frame rate does not move them.
void TestStep(void* me, int64_t now) {
    static int s_on = -1;
    static int64_t s_t0 = 0;
    static int s_done = 0;   // the one-shot steps already taken
    static int64_t s_lastLog = 0;
    if (s_on < 0) { const char* e = std::getenv("VOTVCOOP_MIKU_TEST"); s_on = (e && e[0] == '1') ? 1 : 0; s_t0 = now; }
    if (!s_on) return;
    const int64_t t = now - s_t0;
    auto step = [&](int bit, int64_t at) {
        if (t < at || (s_done & (1 << bit))) return false;
        s_done |= 1 << bit;
        return true;
    };
    auto state = [&](const char* tag) {
        const Hud h = GetHud();
        float* w = FloatAt(E::GetCharacterMovementComponent(me), g_o.maxWalk);
        // The song's ramp level: the own voice carries it times the own body's 0.8, taken back off here, so the run
        // reads up to 0.20 over the first 20 s and 0.40 from the WEEE. -1 is no song voice.
        const float g = coop::hero_voice::LocalSongGain();
        const float songRamp = g < 0.f ? g : g / 0.8f;
        UE_LOGI("miku_test: %s t=%.1f skin=%s running=%d bar=%.2f (show %d) songGain=%.3f boosted=%d maxWalk=%.0f "
                "glow=%d sleepLoop=%d alarms=%d", tag, static_cast<double>(t) / 1000.0,
                coop::local_body::LocalSkinName().c_str(), g_running ? 1 : 0, static_cast<double>(h.frac),
                h.show ? 1 : 0, static_cast<double>(songRamp), g_boosted ? 1 : 0,
                w ? static_cast<double>(*w) : -1.0, coop::skin_effects::HasMikuGlow(me) ? 1 : 0,
                coop::hero_voice::LocalSleepLoopOn() ? 1 : 0, g_alarms);
    };
    if (step(0, 80000)) { coop::local_body::RequestSkin(kTestSkin, false); UE_LOGI("miku_test: put on %s", kTestSkin); }
    if (step(1, 85000)) { g_testForceRun = true; UE_LOGI("miku_test: forced run on"); }
    if (t >= 85000 && t < 110000 && now - s_lastLog >= 2000) {
        s_lastLog = now;
        state("run (expect songGain rising to 0.20 by 20 s, then 0.40 with boosted=1 glow=1)");
    }
    if (step(2, 110000)) { g_testForceRun = false; UE_LOGI("miku_test: forced run off"); }
    if (step(3, 111500)) state("after stop (expect running=0 bar hidden songGain=-1 boosted=0 glow=0)");
    // Kept to 2 s: a client-style estimate counts it at x20, and a longer one may already be an in-game hour.
    if (step(4, 115000)) { g_testSleep = 1; UE_LOGI("miku_test: forced sleep 1 (2 s, no bonus)"); }
    if (step(5, 116000)) state("asleep 1 (expect sleepLoop=1)");
    if (step(6, 117000)) { g_testSleep = 0; UE_LOGI("miku_test: forced wake 1"); }
    if (step(7, 119500)) state("after wake 1 (expect sleepLoop=0, alarms=0 unless the slept line says >= 1 h)");
    if (step(8, 125000)) { g_testSleep = 1; g_testHoursBonus = 1.f; UE_LOGI("miku_test: forced sleep 2 (+1 h)"); }
    if (step(9, 127000)) state("asleep 2 (expect sleepLoop=1)");
    if (step(10, 130000)) { g_testSleep = 0; UE_LOGI("miku_test: forced wake 2"); }
    if (step(11, 132500)) state("after wake 2 (expect alarms=1)");
    if (step(12, 134000)) {
        g_testSleep = -1;
        g_testHoursBonus = 0.f;
        UE_LOGI("miku_test: TEST DONE");
    }
}

}  // namespace

void Tick() {
    static int s_retry = 0;
    if (!g_installed && (s_retry++ % 600) == 0) Install();
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me) || !Resolve(me)) { PublishHud(false, 0.f, false); return; }
    const int64_t now = NowMs();
    TestStep(me, now);
    const bool miku = IsMiku();
    TickRun(me, miku, now);
    TickSleep(miku, now);
}

}  // namespace coop::miku_quirks
