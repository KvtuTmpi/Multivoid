// coop/player/hero_passives.cpp -- see coop/player/hero_passives.h.

#include "coop/player/hero_passives.h"

#include "coop/config/config.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/roster_ledger.h"
#include "coop/player/skin_registry.h"

#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/drone.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/game_rules.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace coop::hero_passives {
namespace {

namespace V  = ue_wrap::vitals;
namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace sg = ue_wrap::script_gate;

UE_FACT_FN(kRowAddPoints, "hero_passives", L"lib_C", L"addPoints", Declared);
UE_FACT_FN(kRowBeginFly, "hero_passives", L"drone_C", L"beginFly", Declared);
constexpr int kTagAddPoints = 0x48505331;  // 'HPS1'
constexpr int kTagBeginFly  = 0x48505332;  // 'HPS2'

constexpr uint64_t kStepMs   = 100;
constexpr float    kSame     = 0.0005f;
constexpr float    kGokuFood = 2.0f;
constexpr int32_t  kJackSaleNum = 27, kJackSaleDen = 20;   // +35%
constexpr float    kMinRunSpeed = 50.f;   // as miku_quirks: leaning on sprint against a wall is not running

// Miku's hum: every 2-6 minutes, at a footstep's loudness for the creatures' hearing.
constexpr uint64_t kHumMinMs = 120000, kHumMaxMs = 360000;
constexpr float    kHumLoudness = 1.0f;
constexpr float    kHumMaxRangeCm = 0.0f;              // 0: the listener's own hearing range decides
constexpr uint64_t kPeerHumMinGapMs = 30000;           // a client's hum cues, taken at most this often per slot

// Jack's lonely sanity: alone is no other player's body within 15 m.
constexpr float kAloneCm = 1500.0f;
constexpr float kSanityFactor = 2.0f;
// A fall of the sanity value bigger than this in one 100 ms step is an event (a scare), not the drain: not doubled.
constexpr float kSanityMaxStepFall = 2.0f;
constexpr uint64_t kSanityRuleRecheckMs = 5000;

// The drone: a press is a seller only when a trip starts this soon after it; a trip ends when the drone parks.
constexpr uint64_t kPressFreshMs = 5000;
constexpr uint64_t kTripMaxMs = 15ull * 60ull * 1000ull;
// The drone parks a moment before its last credits land: they still count as its sale this long after.
constexpr uint64_t kTripGraceMs = 30ull * 1000ull;

std::atomic<coop::net::Session*> g_session{nullptr};
uint64_t g_nextMs = 0;
std::string g_saidFamily = "?";
std::minstd_rand g_rng{std::random_device{}()};

bool g_watchRegistered = false, g_watchSettled = false;
bool g_flyRegistered = false, g_flySettled = false;

// ---- the drone's seller (host) ----
int      g_pendingSeller = -1;     // the last press that may send the drone off; -1 none
uint64_t g_pendingAt = 0;
bool     g_pendingWasActive = false;
int      g_droneSeller = -1;       // the slot whose press started the current trip; -1 nobody (no bonus)
bool     g_tripOn = false;         // a drone trip is under way: a credit through the gamemode is its sale
uint64_t g_tripAt = 0;
uint64_t g_tripEndedAt = 0;         // the trip ended (the drone parked) here; 0 none, or its grace is over
bool     g_tripSawActive = false;
bool     g_lastActive = false;

int g_coinSeller = -1;                // a client's collect re-run on the host, while its dispatch runs
std::vector<std::wstring> g_saidCallers;   // unmatched positive credits' caller classes, each said once

// ---- Miku's hum ----
uint64_t g_humDueMs = 0;           // 0: not scheduled
uint64_t g_peerHumAt[coop::net::kMaxPeers] = {};

// ---- Jack's sanity ----
void*   g_sanCls = nullptr;
int32_t g_sanDrainOff = -1;        // a float drain multiplier on mainPlayer_C, if the class has one
int32_t g_sanValOff = -1;          // else the sanity value itself
int32_t g_sanMaxOff = -1;          // a float "...sanity...max..." member: the value's top, if the class has one
bool    g_sanInverted = false;     // the value is an insanity: it rises as the mind goes
bool    g_sanSaidMissing = false;
float   g_sanBase = 1.0f;          // the multiplier as the game has it
float   g_sanWritten = 0.f;        // what this module last wrote on the multiplier, while g_sanHaveWritten
bool    g_sanHaveWritten = false;
bool    g_sanHaveLast = false;
float   g_sanLast = 0.f;
int     g_sanRule = -1;            // the world's sanity rule: 1 on, 0 off, -1 the rules have no such rule
uint64_t g_sanRuleAt = 0;
bool    g_sanRuleSaid = false;
bool    g_wasAlone = false;

bool Near(float a, float b) { return std::fabs(a - b) < kSame; }

bool Enabled() { return coop::config::ResolveFlag(::coop::config_registry::rows::net_hero_passives); }

std::string LocalFamily() { return coop::skins::HeroFamily(coop::local_body::LocalSkinName()); }

bool IsClient() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->running() && s->role() == coop::net::Role::Client;
}

// input_run on the live pawn class, resolved once per class.
bool Sprinting(void* me) {
    static void* s_cls = nullptr;
    static int32_t s_runByte = -1, s_deadByte = -1;
    static uint8_t s_runMask = 0, s_deadMask = 0;
    void* cls = R::ClassOf(me);
    if (!cls) return false;
    if (cls != s_cls) {
        s_cls = cls;
        if (!R::FindBoolProperty(cls, L"input_run", s_runByte, s_runMask)) s_runByte = -1;
        if (!R::FindBoolProperty(cls, L"dead", s_deadByte, s_deadMask)) s_deadByte = -1;
    }
    const uint8_t* p = static_cast<const uint8_t*>(me);
    if (s_runByte < 0 || !(p[s_runByte] & s_runMask)) return false;
    if (s_deadByte >= 0 && (p[s_deadByte] & s_deadMask)) return false;
    const ue_wrap::FVector v = E::GetActorVelocity(me);
    return std::sqrt(v.X * v.X + v.Y * v.Y) > kMinRunSpeed;
}

bool ReadFlag(V::Field f) {
    float v = 0.f;
    return V::Read(f, &v) && v != 0.f;
}

std::string SkinOfSlot(int slot) {
    if (slot == 0) return coop::local_body::LocalSkinName();
    if (slot < 0 || slot >= coop::net::kMaxPeers) return {};
    return coop::roster_ledger::Get(slot).skin;
}

// ---- the creatures' hearing ----------------------------------------------------------------------------------
// AActor::MakeNoise on the body (PawnSensing's noise emitter, and AIPerception where the engine routes it there) and
// UAISense_Hearing::ReportNoiseEvent (AIPerception's hearing directly). The host's (or the lone player's) world is
// where the creatures think, so only it makes the noise.
void MakeNoiseAt(void* body) {
    if (!body || !R::IsLive(body)) return;
    ue_wrap::FVector at{};
    if (!E::TryGetActorLocation(body, at)) return;
    static void* s_makeNoise = nullptr;
    static void* s_report = nullptr;
    static void* s_hearingCdo = nullptr;
    static bool  s_said = false;
    if (!s_makeNoise)
        if (void* actorCls = R::FindClass(L"Actor")) s_makeNoise = R::FindFunction(actorCls, L"MakeNoise");
    if (!s_report || !s_hearingCdo || !R::IsLive(s_hearingCdo)) {
        s_hearingCdo = R::FindClassDefaultObject(L"AISense_Hearing");
        if (void* hc = R::FindClass(L"AISense_Hearing")) s_report = R::FindFunction(hc, L"ReportNoiseEvent");
    }
    bool made = false, reported = false;
    if (s_makeNoise) {
        ue_wrap::ParamFrame f(s_makeNoise);
        if (f.valid() && f.Set<float>(L"Loudness", kHumLoudness) && f.Set<void*>(L"NoiseInstigator", body) &&
            f.Set<ue_wrap::FVector>(L"NoiseLocation", at) && f.Set<float>(L"MaxRange", kHumMaxRangeCm))
            made = ue_wrap::Call(body, f);
    }
    if (s_report && s_hearingCdo) {
        ue_wrap::ParamFrame f(s_report);
        if (f.valid() && f.Set<void*>(L"WorldContextObject", body) && f.Set<ue_wrap::FVector>(L"NoiseLocation", at) &&
            f.Set<float>(L"Loudness", kHumLoudness) && f.Set<void*>(L"Instigator", body) &&
            f.Set<float>(L"MaxRange", kHumMaxRangeCm))
            reported = ue_wrap::Call(s_hearingCdo, f);
    }
    if (!s_said || (!made && !reported)) {
        s_said = true;
        UE_LOGI("hero_passives: Miku's hum is a noise at (%.0f, %.0f, %.0f): MakeNoise %s, ReportNoiseEvent %s",
                static_cast<double>(at.X), static_cast<double>(at.Y), static_cast<double>(at.Z),
                made ? "ok" : (s_makeNoise ? "failed" : "not found"),
                reported ? "ok" : (s_report && s_hearingCdo ? "failed" : "not found"));
    }
}

// ---- Miku's hum (her own machine decides; the cue carries it to everyone) -----------------------------------
uint64_t NextHumIn() {
    return kHumMinMs + static_cast<uint64_t>(g_rng() % static_cast<unsigned>(kHumMaxMs - kHumMinMs + 1));
}

void TickMikuHum(void* me, uint64_t now) {
    if (g_humDueMs == 0) { g_humDueMs = now + NextHumIn(); return; }
    if (now < g_humDueMs) return;
    // Not over her own song (she runs), her music box (asleep), a dead body or a sprint: held until she is quiet.
    if (Sprinting(me) || coop::hero_voice::LocalSongGain() >= 0.f || coop::hero_voice::LocalSleepLoopOn() ||
        ReadFlag(V::Field::Sleeping) || ReadFlag(V::Field::Dead))
        return;
    coop::hero_voice::PlayEvent(coop::hero_voice::Event::Hum);
    if (!IsClient()) MakeNoiseAt(me);   // a client's hum reaches the host as its cue (OnPeerHum)
    g_humDueMs = now + NextHumIn();
    UE_LOGI("hero_passives: Miku hums (the next in %llu s)",
            static_cast<unsigned long long>((g_humDueMs - now) / 1000));
}

// ---- Jack's lonely sanity -------------------------------------------------------------------------------------
std::wstring LowerW(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// The sanity fields of the pawn's class, found by name once per class: every member whose name holds "sanity" is
// logged, a float "...sanity...drain..." is the multiplier, else the value is the float named exactly "sanity" or
// "insanity" (the live one), or only when neither exists "save_sanity"/"save_insanity". No other member is ever
// taken for the value; with none, the debuff logs and does nothing.
void ResolveSanity(void* me) {
    void* cls = R::ClassOf(me);
    if (!cls || cls == g_sanCls) return;
    g_sanCls = cls;
    g_sanDrainOff = g_sanValOff = g_sanMaxOff = -1;
    g_sanInverted = false;
    g_sanHaveWritten = false;
    g_sanHaveLast = false;
    std::wstring drainName, valName;
    int valRank = 0;
    std::string seen;
    for (void* c = cls; c; c = R::SuperStructOf(c)) {
        for (const R::StructFieldInfo& fi : R::EnumerateStructFields(c)) {
            const std::wstring low = LowerW(fi.name);
            if (low.find(L"sanity") == std::wstring::npos) continue;
            int32_t off = -1;
            std::wstring type;
            if (!R::PropertyOffsetAndClass(c, fi.name.c_str(), off, type)) continue;
            if (seen.size() < 400) {
                if (!seen.empty()) seen += ", ";
                for (const wchar_t ch : fi.name) seen.push_back(ch < 0x80 ? static_cast<char>(ch) : '?');
                seen.push_back(':');
                for (const wchar_t ch : type) seen.push_back(ch < 0x80 ? static_cast<char>(ch) : '?');
            }
            if (type != L"FloatProperty" || off < 0) continue;
            if (low.find(L"drain") != std::wstring::npos) {
                if (g_sanDrainOff < 0) { g_sanDrainOff = off; drainName = fi.name; }
                continue;
            }
            if (low.find(L"max") != std::wstring::npos) {
                if (g_sanMaxOff < 0) g_sanMaxOff = off;
                continue;
            }
            const int rank = low == L"sanity" || low == L"insanity" ? 2
                           : low == L"save_sanity" || low == L"save_insanity" ? 1 : 0;
            if (rank > valRank) { valRank = rank; g_sanValOff = off; valName = fi.name; }
        }
    }
    if (g_sanDrainOff >= 0) {
        g_sanInverted = false;
        UE_LOGI("hero_passives: Jack's sanity -- the drain multiplier is %ls (sanity members: %s)", drainName.c_str(),
                seen.empty() ? "none" : seen.c_str());
    } else if (g_sanValOff >= 0) {
        g_sanInverted = LowerW(valName).find(L"insanity") != std::wstring::npos;
        UE_LOGI("hero_passives: Jack's sanity -- no drain multiplier; %ls's falls are doubled%s (sanity members: %s)",
                valName.c_str(), g_sanInverted ? " (an insanity: its rises)" : "", seen.c_str());
    } else if (!g_sanSaidMissing) {
        g_sanSaidMissing = true;
        UE_LOGW("hero_passives: the player class has no float 'sanity'/'insanity' member (%s) -- Jack's lonely debuff does nothing",
                seen.empty() ? "no member named sanity" : seen.c_str());
    }
}

// The world's "Enable sanity system" rule: a bool rule whose name holds "sanity". 1 on, 0 off, -1 no such rule.
int SanityRule(uint64_t now) {
    if (g_sanRuleAt != 0 && now - g_sanRuleAt < kSanityRuleRecheckMs) return g_sanRule;
    g_sanRuleAt = now;
    ue_wrap::game_rules::Snapshot snap;
    if (!ue_wrap::game_rules::ReadLocal(snap)) return g_sanRule;
    int rule = -1;
    std::string key;
    for (const auto& r : snap.fields) {
        if (r.kind != ue_wrap::game_rules::Kind::Bool) continue;
        std::string low = r.key;
        for (char& ch : low) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        if (low.find("sanity") == std::string::npos) continue;
        rule = r.bval ? 1 : 0;
        key = r.key;
        break;
    }
    if (!g_sanRuleSaid || rule != g_sanRule) {
        g_sanRuleSaid = true;
        if (rule < 0) UE_LOGI("hero_passives: the world rules have no sanity rule -- Jack's lonely debuff follows the player's own sanity");
        else UE_LOGI("hero_passives: the world's sanity rule (%s) is %s", key.c_str(), rule ? "on" : "off");
    }
    g_sanRule = rule;
    return rule;
}

bool Alone(void* me) {
    ue_wrap::FVector at{};
    if (!E::TryGetActorLocation(me, at)) return false;
    void* bodies[coop::net::kMaxPeers + 1];
    const int n = coop::players::Registry::Get().LiveBodies(bodies, static_cast<int>(std::size(bodies)));
    for (int i = 0; i < n; ++i) {
        if (!bodies[i] || bodies[i] == me) continue;
        ue_wrap::FVector o{};
        if (!E::TryGetActorLocation(bodies[i], o)) continue;
        const float dx = o.X - at.X, dy = o.Y - at.Y, dz = o.Z - at.Z;
        if (dx * dx + dy * dy + dz * dz < kAloneCm * kAloneCm) return false;
    }
    return true;
}

float* SanityAt(void* me, int32_t off) { return reinterpret_cast<float*>(static_cast<uint8_t*>(me) + off); }

// The multiplier back to the game's, when this module's write is still the one there.
void ReleaseSanity(void* me) {
    if (me && g_sanDrainOff >= 0 && g_sanHaveWritten && R::ClassOf(me) == g_sanCls) {
        float* m = SanityAt(me, g_sanDrainOff);
        if (Near(*m, g_sanWritten)) *m = g_sanBase;
    }
    g_sanHaveWritten = false;
    g_sanHaveLast = false;
}

void TickJackSanity(void* me, uint64_t now) {
    ResolveSanity(me);
    if (g_sanDrainOff < 0 && g_sanValOff < 0) return;
    const bool ruleOn = SanityRule(now) != 0;
    const bool alone = ruleOn && !ReadFlag(V::Field::Dead) && Alone(me);
    if (alone != g_wasAlone) {
        g_wasAlone = alone;
        UE_LOGI("hero_passives: Handsome Jack is %s -- sanity drains %s", alone ? "alone" : "with company",
                alone ? "2x" : "at the game's rate");
    }
    if (g_sanDrainOff >= 0) {
        float* m = SanityAt(me, g_sanDrainOff);
        const float cur = *m;
        if (!std::isfinite(cur)) return;
        if (!g_sanHaveWritten || !Near(cur, g_sanWritten)) g_sanBase = cur;   // the game's (or an effect's) value
        const float want = alone ? g_sanBase * kSanityFactor : g_sanBase;
        if (!Near(cur, want)) *m = want;
        g_sanHaveWritten = alone;
        if (alone) g_sanWritten = want;
        return;
    }
    float* v = SanityAt(me, g_sanValOff);
    const float cur = *v;
    if (!std::isfinite(cur)) { g_sanHaveLast = false; return; }
    float next = cur;
    if (alone && g_sanHaveLast) {
        const float fall = g_sanInverted ? cur - g_sanLast : g_sanLast - cur;
        if (fall > 0.f && fall <= kSanityMaxStepFall) {
            next = g_sanInverted ? cur + fall : cur - fall;
            if (!g_sanInverted && next < 0.f) next = 0.f;
            if (g_sanInverted && g_sanMaxOff >= 0) {   // an insanity stops at its top, when the class says where
                const float top = *SanityAt(me, g_sanMaxOff);
                if (std::isfinite(top) && top > 0.f && next > top) next = top > cur ? top : cur;
            }
            *v = next;
        }
    }
    g_sanLast = next;
    g_sanHaveLast = true;
}

// ---- Jack's sale bonus (host or alone) -----------------------------------------------------------------------
// lib_C::addPoints(add, __WorldContext) is the game's one credit: saveSlot.points += add. A sale reaches it from the
// drone (directly, or through mainGamemode_C::AddPoints, a forwarder into it) on the leg back from its sell location,
// and from a baocoin's collect. The caller frame's object names which; the seller slot is the press that started the
// drone's trip or the coin's collector.
void SayCaller(const std::wstring& cls, int32_t add) {
    for (const std::wstring& c : g_saidCallers)
        if (c == cls) return;
    if (g_saidCallers.size() >= 24) return;
    g_saidCallers.push_back(cls);
    UE_LOGI("hero_passives: a credit of %d came from %ls -- not a sale this module knows", add,
            cls.empty() ? L"(no script caller)" : cls.c_str());
}

sg::Verdict OnAddPointsPre(const sg::Call& call) {
    if (!call.locals || IsClient() || !Enabled()) return sg::Verdict::Run;
    static void*   s_fn = nullptr;
    static int32_t s_addOff = -1;
    if (call.function != s_fn) {
        s_fn = call.function;
        s_addOff = R::FindParamOffset(call.function, L"add");
        if (s_addOff < 0) UE_LOGW("hero_passives: lib_C::addPoints has no 'add' parameter -- Jack's sale bonus off");
    }
    if (s_addOff < 0) return sg::Verdict::Run;
    int32_t* add = reinterpret_cast<int32_t*>(call.locals + s_addOff);
    if (*add <= 0) return sg::Verdict::Run;
    const std::wstring cls = call.callerObject ? R::ClassNameOf(call.callerObject) : std::wstring();
    int slot;
    const char* what;
    const bool tripCounts = g_tripOn || (g_tripEndedAt != 0 && coop::net::NowMs() - g_tripEndedAt <= kTripGraceMs);
    if (cls == L"drone_C") {
        if (!tripCounts) { SayCaller(cls, *add); return sg::Verdict::Run; }
        slot = g_droneSeller;
        what = "drone sale";
    }
    else if (cls == L"mainGamemode_C" && tripCounts && !R::InCoopDispatch()) {
        slot = g_droneSeller;
        what = "drone sale (through the gamemode)";
    }
    else if (cls == L"baocoin_C") { slot = g_coinSeller >= 0 ? g_coinSeller : 0; what = "baocoin"; }
    else { SayCaller(cls, *add); return sg::Verdict::Run; }
    if (slot < 0 || coop::skins::HeroFamily(SkinOfSlot(slot)) != "handsomejack") return sg::Verdict::Run;

    const int32_t was = *add;
    const int64_t want = (static_cast<int64_t>(was) * kJackSaleNum + kJackSaleDen / 2) / kJackSaleDen;
    *add = want > INT32_MAX ? INT32_MAX : static_cast<int32_t>(want);
    UE_LOGI("hero_passives: Handsome Jack's %s (slot %d): %d -> %d points (+35%%)", what, slot, was, *add);
    return sg::Verdict::Run;
}

// A trip really started: the pending press (if it is fresh) is the seller, else nobody is.
void CommitTrip(const char* why) {
    const uint64_t now = coop::net::NowMs();
    const bool fresh = g_pendingSeller >= 0 && now - g_pendingAt <= kPressFreshMs;
    if (g_tripOn && !fresh) {   // a second start signal of the trip under way (beginFly, then take-off): same seller
        g_pendingSeller = -1;
        g_tripAt = now;
        return;
    }
    g_droneSeller = fresh ? g_pendingSeller : -1;
    g_pendingSeller = -1;
    g_tripOn = true;
    g_tripAt = now;
    g_tripEndedAt = 0;
    g_tripSawActive = false;
    if (fresh) UE_LOGI("hero_passives: the drone's trip started (%s) -- its sale is slot %d's", why, g_droneSeller);
    else UE_LOGI("hero_passives: the drone's trip started (%s) with no press -- its sale is nobody's", why);
}

void OnBeginFlyPost(const sg::Call&) {
    if (IsClient()) return;
    CommitTrip("beginFly");
}

void TickDrone(uint64_t now) {
    void* drone = ue_wrap::drone::Find();
    const bool active = drone && ue_wrap::drone::IsActive(drone);
    if (g_pendingSeller >= 0) {
        if (now - g_pendingAt > kPressFreshMs) {
            UE_LOGI("hero_passives: slot %d's drone press started no trip -- not a seller", g_pendingSeller);
            g_pendingSeller = -1;
        } else if (active && !g_pendingWasActive) {
            CommitTrip("took off");
        }
    }
    if (g_tripOn) {
        if (active) g_tripSawActive = true;
        if ((g_tripSawActive && !active && g_lastActive) || now - g_tripAt > kTripMaxMs) {
            g_tripOn = false;
            g_tripEndedAt = now;
            UE_LOGI("hero_passives: the drone's trip ended");
        }
    } else if (g_tripEndedAt != 0 && now - g_tripEndedAt > kTripGraceMs) {
        g_tripEndedAt = 0;   // the parked drone's last credits are in: the seller is nobody again
        g_droneSeller = -1;
    }
    g_lastActive = active;
}

void DriveWatches() {
    if (g_watchSettled && g_flySettled) return;
    sg::ResolvePendingNames();
    if (!g_watchSettled) {
        if (!g_watchRegistered) {
            g_watchRegistered = sg::WatchName(kRowAddPoints, kTagAddPoints, &OnAddPointsPre, nullptr);
            if (!g_watchRegistered) {
                g_watchSettled = true;
                UE_LOGE("hero_passives: the gate took no watch on lib_C::addPoints -- Jack's sale bonus off");
            }
        }
        if (g_watchRegistered && sg::NameWatchSettled(kRowAddPoints, kTagAddPoints)) {
            g_watchSettled = true;
            if (sg::NameWatchLive(kRowAddPoints, kTagAddPoints)) UE_LOGI("hero_passives: the addPoints watch is live");
            else UE_LOGE("hero_passives: the addPoints watch settled dead -- Jack's sale bonus off");
        }
    }
    if (!g_flySettled) {
        if (!g_flyRegistered) {
            g_flyRegistered = sg::WatchName(kRowBeginFly, kTagBeginFly, nullptr, &OnBeginFlyPost);
            if (!g_flyRegistered) {
                g_flySettled = true;
                UE_LOGW("hero_passives: the gate took no watch on drone_C::beginFly -- a trip starts on take-off alone");
            }
        }
        if (g_flyRegistered && sg::NameWatchSettled(kRowBeginFly, kTagBeginFly)) {
            g_flySettled = true;
            if (sg::NameWatchLive(kRowBeginFly, kTagBeginFly)) UE_LOGI("hero_passives: the beginFly watch is live");
            else UE_LOGW("hero_passives: the beginFly watch settled dead -- a trip starts on take-off alone");
        }
    }
}

}  // namespace

bool RuleOn() { return Enabled(); }

// The local sanity ticker's live value (mainGamemode_C.obj_tickerInsanity -> sanity), or null.
float* LiveSanity() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (!gm || !R::IsLive(gm)) return nullptr;
    static void* s_gmCls = nullptr;
    static int32_t s_tickerOff = -1;
    static void* s_tickerCls = nullptr;
    static int32_t s_valOff = -1;
    if (void* c = R::ClassOf(gm); c != s_gmCls) {
        s_gmCls = c;
        s_tickerOff = c ? R::FindPropertyOffset(c, L"obj_tickerInsanity") : -1;
        if (s_tickerOff < 0) UE_LOGW("hero_passives: mainGamemode_C.obj_tickerInsanity did not resolve -- no sanity changes");
    }
    if (s_tickerOff < 0) return nullptr;
    void* ticker = *reinterpret_cast<void**>(static_cast<uint8_t*>(gm) + s_tickerOff);
    if (!ticker || !R::IsLive(ticker)) return nullptr;
    if (void* c = R::ClassOf(ticker); c != s_tickerCls) {
        s_tickerCls = c;
        s_valOff = c ? R::FindPropertyOffset(c, L"sanity") : -1;
        if (s_valOff < 0) UE_LOGW("hero_passives: the sanity ticker has no 'sanity' float -- no sanity changes");
    }
    if (s_valOff < 0) return nullptr;
    float* v = SanityAt(ticker, s_valOff);
    return std::isfinite(*v) ? v : nullptr;
}

bool ReadSanity(float& out) {
    float* v = LiveSanity();
    if (!v) return false;
    out = *v;
    return true;
}

bool AddSanity(float delta) {
    if (!std::isfinite(delta) || delta == 0.f) return false;
    float* v = LiveSanity();
    if (!v) return false;
    const float was = *v;
    *v = std::clamp(was + delta, 0.f, 1.f);   // the ticker's own fclamp(sanity, 0, 1): 1 is sane
    static uint64_t s_smallSaidAt = 0;   // the Loader's small steps: logged once a minute
    const uint64_t now = coop::net::NowMs();
    if (std::fabs(delta) >= 0.05f || s_smallSaidAt == 0 || now - s_smallSaidAt >= 60000) {
        if (std::fabs(delta) < 0.05f) s_smallSaidAt = now;
        UE_LOGI("hero_passives: sanity %+.3f: %.3f -> %.3f", static_cast<double>(delta), static_cast<double>(was),
                static_cast<double>(*v));
    }
    return true;
}

float FoodFactor() {
    if (!Enabled()) return 1.0f;
    return LocalFamily() == "goku" ? kGokuFood : 1.0f;
}

void Tick(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    DriveWatches();
    const uint64_t now = coop::net::NowMs();
    if (now < g_nextMs) return;
    g_nextMs = now + kStepMs;
    const bool on = Enabled();
    if (on && !IsClient()) TickDrone(now);
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me)) return;
    const std::string family = on ? LocalFamily() : std::string();
    if (family != g_saidFamily) {
        if (g_saidFamily == "handsomejack") { ReleaseSanity(me); g_wasAlone = false; }
        if (g_saidFamily == "miku") g_humDueMs = 0;
        g_saidFamily = family;
        if (family == "goku") UE_LOGI("hero_passives: Goku -- hunger drains 2x");
        else if (family == "miku") UE_LOGI("hero_passives: Miku -- she hums at random, and creatures hear it");
        else if (family == "handsomejack")
            UE_LOGI("hero_passives: Handsome Jack -- +35%% on his sales (host), sanity 2x while alone");
        else UE_LOGI("hero_passives: no hero passive on this player%s", on ? "" : " (net.hero_passives off)");
    }
    if (family == "miku") TickMikuHum(me, now);
    else if (family == "handsomejack") TickJackSanity(me, now);
}

void OnDisconnect() {
    void* me = coop::players::Registry::Get().Local();
    ReleaseSanity(me && R::IsLive(me) ? me : nullptr);
    g_wasAlone = false;
    g_nextMs = 0;
    g_saidFamily = "?";
    g_humDueMs = 0;
    for (uint64_t& t : g_peerHumAt) t = 0;
    g_pendingSeller = -1;
    g_droneSeller = -1;
    g_tripOn = false;
    g_tripEndedAt = 0;
    g_lastActive = false;
    g_coinSeller = -1;
    g_sanRuleAt = 0;
    g_session.store(nullptr, std::memory_order_release);
}

void NoteDronePress(uint8_t slot) {
    void* drone = ue_wrap::drone::Find();
    g_pendingSeller = slot;
    g_pendingAt = coop::net::NowMs();
    g_pendingWasActive = drone && ue_wrap::drone::IsActive(drone);
}

CoinSellerScope::CoinSellerScope(uint8_t slot) { g_coinSeller = slot; }
CoinSellerScope::~CoinSellerScope() { g_coinSeller = -1; }

void OnPeerHum(uint8_t slot) {
    if (slot == 0 || slot >= coop::net::kMaxPeers || IsClient() || !Enabled()) return;
    if (coop::skins::HeroFamily(SkinOfSlot(slot)) != "miku") return;
    const uint64_t now = coop::net::NowMs();
    if (g_peerHumAt[slot] != 0 && now - g_peerHumAt[slot] < kPeerHumMinGapMs) return;
    g_peerHumAt[slot] = now;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    if (rp) MakeNoiseAt(rp->GetActor());
}

}  // namespace coop::hero_passives
