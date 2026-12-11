// coop/interactables/atv_part_intent.cpp -- see coop/interactables/atv_part_intent.h for the design.

#include "coop/interactables/atv_part_intent.h"

#include "coop/element/intent_authority.h"
#include "coop/interactables/atv_sync.h"
#include "coop/interactables/atv_sync_internal.h"  // the row's expressed baseline, reseeded after the host's change
#include "coop/net/intent_bucket.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hand_item.h"  // the sender's tool and part; this peer's own hand actor
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/net_pump.h"  // IsInAnnouncedWorld: an ATV of a world still loading is not asked about
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/atv_condition.h"
#include "ue_wrap/devices/atv_parts.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_pawn.h"  // DestroyActor
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <string>

namespace coop::atv_part_intent {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace AC = ue_wrap::atv_condition;
namespace AP = ue_wrap::atv_parts;
namespace sg = ue_wrap::script_gate;
namespace op = coop::net::atv_part;

// The four bodies of ATV_C that change which parts it carries.
UE_FACT_FN(kRowUnscrewPanel, "atv_part_intent", L"ATV_C", L"unscrewPanel", Declared);
UE_FACT_FN(kRowPutTire, "atv_part_intent", L"ATV_C", L"putTire", Declared);
UE_FACT_FN(kRowPlayerUsedOn, "atv_part_intent", L"ATV_C", L"playerUsedOn", Declared);
UE_FACT_FN(kRowActionOptionIndex, "atv_part_intent", L"ATV_C", L"actionOptionIndex", Declared);
// The bodies that put fuel or health into the ATV: a held gas can's pour and a held toolbox's fix. Their changes are
// accumulators the host streams while it syncs, so on a client they run (the player sees and hears them) and the
// change is asked of the host. (ATV_C.wallFixer_fix is the base stub returning false; the welder and the duct tape
// never reach ATV_C.)
UE_FACT_FN(kRowGascanFuel, "atv_part_intent", L"ATV_C", L"gascanFuel", Declared);
UE_FACT_FN(kRowToolboxFix, "atv_part_intent", L"ATV_C", L"toolboxFix", Declared);
constexpr int kTagPart = 0x41545650;  // 'ATVP'

constexpr int      kWheels = 4;
constexpr uint8_t  kActionTakeSpare = 7;   // the radial option that hands out the spare
constexpr float    kReachUU = 400.0f;      // the seat's and a pry's reach; the authority adds the ATV's bounds
constexpr float    kBesideCm = 70.0f;      // a part given to a sender is born this far ahead of its puppet
constexpr float    kBesideUpCm = 20.0f;
constexpr uint64_t kRepeatMs = 700;        // a second ask of one unbolt or spare take inside this is not sent
constexpr coop::net::IntentBudget kBudget{6.0f, 2.0f};

constexpr const wchar_t* kWheelClass   = L"prop_atvWheel_C";
constexpr const wchar_t* kBatteryClass = L"prop_atvcarbattery_C";
constexpr const wchar_t* kCanClass     = L"prop_gascan_C";
constexpr const wchar_t* kToolboxClass = L"prop_toolbox_C";
constexpr coop::net::IntentBudget kAddBudget{6.0f, 4.0f};   // refuel and repair asks, apart from the part work

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watchAsked = false;
Stats g_stats{};

// HOST, per sender: its budget, and the hand state (hand_item::StatesApplied + 1) its last judged fit,
// stow or insert stood on. One hand state gives one part.
coop::net::IntentBucket g_buckets[coop::net::kMaxPeers];
coop::net::IntentBucket g_addBuckets[coop::net::kMaxPeers];
uint32_t g_partTakenAt[coop::net::kMaxPeers] = {};

// CLIENT: the last unbolt or spare take asked, so a body the game re-runs every tick asks once.
struct LastAsk {
    std::wstring key;
    uint8_t  what = 0xFF;
    uint8_t  index = 0;
    uint64_t ms = 0;
};
LastAsk g_lastAsk;

const char* OpName(uint8_t o) {
    switch (o) {
    case op::kRemoveWheel:   return "unbolt a wheel";
    case op::kRemoveBattery: return "unbolt the battery";
    case op::kFitWheel:      return "fit a wheel";
    case op::kStowSpare:     return "stow the spare";
    case op::kInsertBattery: return "put a battery in";
    case op::kTakeSpare:     return "take the spare";
    case op::kAddFuel:       return "add fuel";
    case op::kAddHealth:     return "repair";
    default:                 return "?";
    }
}

bool TakesHeldPart(uint8_t o) { return o == op::kFitWheel || o == op::kStowSpare || o == op::kInsertBattery; }

int8_t ClampI8(int32_t v) { return static_cast<int8_t>(v < -128 ? -128 : v > 127 ? 127 : v); }
float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- CLIENT: the bodies cancelled and asked of the host ----------------------------------------

coop::net::Session* ClientSession() {
    auto* s = g_session.load(std::memory_order_acquire);
    return (s && s->running() && s->connected() && s->role() == coop::net::Role::Client) ? s : nullptr;
}

// An ATV of this client's announced world whose key the wire can carry, with both layouts resolved.
bool Askable(const sg::Call& c, std::wstring& key) {
    if (!c.object || !ue_wrap::atv::IsAtv(c.object) || !AP::Resolve()) return false;
    if (!AC::Resolved() && !AC::Resolve()) return false;
    if (!coop::net_pump::IsInAnnouncedWorld(c.object)) return false;
    key = ue_wrap::atv::GetKeyString(c.object);
    return coop::atv_sync::AnnounceableAtvKey(key);
}

template <class T>
bool Param(const sg::Call& c, const wchar_t* name, T& out) {
    const int32_t off = c.locals ? R::FindParamOffset(c.function, name) : -1;
    if (off < 0) return false;
    out = *reinterpret_cast<const T*>(c.locals + off);
    return true;
}

// One intent to the host. False when the session refused the send, said.
bool Ask(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index, const AP::Wheel* wheel,
         float charge) {
    coop::net::AtvPartIntentPayload p{};
    coop::net::WireKeyFromString(key, p.key);
    p.op = what;
    p.index = index;
    if (wheel) {
        p.durability = wheel->durability;
        p.dirt = wheel->dirt;
        p.fixes = ClampI8(wheel->fixes);
    } else {
        p.durability = charge;
    }
    if (!s.SendReliable(coop::net::ReliableKind::AtvPartIntent, &p, sizeof(p))) {
        UE_LOGW("atv_part: the ask to %s on '%ls' was not sent (the session refused it); the ATV stays as the "
                "host has it", OpName(what), key.c_str());
        return false;
    }
    ++g_stats.asked;
    UE_LOGI("atv_part: CLIENT asked the host to %s on '%ls' (index %u)", OpName(what), key.c_str(), index);
    return true;
}

// An unbolt or a spare take, asked once per kRepeatMs.
void AskOnce(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index) {
    const uint64_t now = coop::atv_sync::NowMs();
    if (g_lastAsk.what == what && g_lastAsk.index == index && g_lastAsk.key == key && now - g_lastAsk.ms < kRepeatMs)
        return;
    if (Ask(s, key, what, index, nullptr, 0.0f)) g_lastAsk = LastAsk{key, what, index, now};
}

// The wrench's last step. A looked-at wheel and, with neither a wheel nor a socket looked at, a fitted
// battery leave through the host; the body's own resetUnscrew, which a cancelled body does not reach,
// is run here so the progress bar and its timer end. A socket's fit goes on to putTire, watched below.
sg::Verdict OnUnscrewPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    AP::Look look{};
    if (!s || !Askable(c, key) || !AP::ReadLook(c.object, look)) return sg::Verdict::Run;
    uint8_t what = op::kRemoveWheel;
    if (look.tire < 0) {
        float battery = -1.0f;
        if (look.socket >= 0 || !AC::ReadBattery(c.object, battery) || battery < 0.0f) return sg::Verdict::Run;
        what = op::kRemoveBattery;
    } else if (look.tire >= kWheels) {
        return sg::Verdict::Run;
    }
    AskOnce(*s, key, what, what == op::kRemoveWheel ? static_cast<uint8_t>(look.tire) : uint8_t{0});
    AP::ResetUnscrew(c.object);
    return sg::Verdict::Cancel;
}

// The held part leaves this client's hand as the body would take it, once its ask is on the wire.
sg::Verdict GiveHeldPart(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index, void* held,
                         const AP::Wheel* wheel, float charge) {
    if (Ask(s, key, what, index, wheel, charge)) E::DestroyActor(held);
    return sg::Verdict::Cancel;
}

// putTire(index, wheelObject): the wheel in this client's hand into an empty socket. An occupied
// socket and a bad index run, for the body's own hint.
sg::Verdict OnPutTirePre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    int32_t index = -1;
    void* wheel = nullptr;
    AC::Snapshot snap;
    AP::Wheel w{};
    if (!s || !Askable(c, key) || !Param(c, L"index", index) || !Param(c, L"wheelObject", wheel))
        return sg::Verdict::Run;
    if (index < 0 || index >= kWheels || !wheel || !R::IsLive(wheel) || !AP::ReadWheel(wheel, w))
        return sg::Verdict::Run;
    if (!AC::Read(c.object, snap) || (snap.mask & (1u << index)) != 0) return sg::Verdict::Run;
    if (!coop::hand_item::IsLocalHandViewActor(wheel)) {
        UE_LOGW("atv_part: putTire on '%ls' with a wheel that is not this client's hand item -- the body runs here "
                "alone", key.c_str());
        return sg::Verdict::Run;
    }
    return GiveHeldPart(*s, key, op::kFitWheel, static_cast<uint8_t>(index), wheel, &w, 0.0f);
}

// playerUsedOn: of its branches, a held wheel on the spare box of an ATV with no spare, and a held
// battery on an ATV with none. The trunk, an upgrade, a wheel on a socket (putTire above), the tools
// (unscrewPanel above) and every hint run.
sg::Verdict OnPlayerUsedOnPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    AP::Look look{};
    void* player = nullptr;
    if (!s || !Askable(c, key) || !AP::ReadLook(c.object, look) || look.container) return sg::Verdict::Run;
    if (!Param(c, L"player", player) || player != coop::players::Registry::Get().Local()) return sg::Verdict::Run;
    void* held = coop::hand_item::LocalHandActor();
    if (!held || !R::IsLive(held)) return sg::Verdict::Run;
    AC::Snapshot snap;
    if (!AC::Read(c.object, snap)) return sg::Verdict::Run;
    AP::Wheel w{};
    if (AP::ReadWheel(held, w)) {
        if (!look.spareBox || snap.hasSpare) return sg::Verdict::Run;
        return GiveHeldPart(*s, key, op::kStowSpare, 0, held, &w, 0.0f);
    }
    float charge = 0.0f;
    if (AP::ReadBatteryCharge(held, charge)) {
        if (snap.battery >= 0.0f) return sg::Verdict::Run;
        return GiveHeldPart(*s, key, op::kInsertBattery, 0, held, nullptr, charge);
    }
    return sg::Verdict::Run;
}

// actionOptionIndex: the spare's take. An empty box runs, for the body's own hint.
sg::Verdict OnActionPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    uint8_t action = 0;
    AC::Snapshot snap;
    if (!s || !Askable(c, key) || !Param(c, L"action", action) || action != kActionTakeSpare)
        return sg::Verdict::Run;
    if (!AC::Read(c.object, snap) || !snap.hasSpare) return sg::Verdict::Run;
    AskOnce(*s, key, op::kTakeSpare, 0);
    return sg::Verdict::Cancel;
}

// ---- CLIENT: refuel and repair -- the copy's body runs; the change is asked of the host -------------
//
// gascanFuel(gascan, Player) with this client's player: the fuel it gained is asked as kAddFuel. A can that only
// falls into the fuel box (its BeginOverlap runs fuelUp with no player) is left to the host's own copy of that can.
// toolboxFix(toolbox) on a client's copy comes from this player's own held toolbox (a held item is no world prop): a
// fix that took (health raised; the body sets it to 100) is asked as kAddHealth, which the host runs as the same fix.
// While this client syncs the ATV its own stream carries both. While another client syncs it the ask waits (the
// syncer's stream would overwrite the host's copy) and is sent once the host syncs again, or dropped after kGainHoldMs.

constexpr uint64_t kGainFlushMs = 600;     // at most one ask of each kind per 0.6 s: under the host's add budget
constexpr uint64_t kGainHoldMs = 60000;
struct Gain {
    std::wstring key;
    float fuel = 0.0f;
    bool fix = false;
    uint64_t firstMs = 0;
};
Gain g_gain;                       // the one ATV a player can be pouring into or fixing at a time
float g_fuelBefore = 0.0f, g_healthBefore = 0.0f;
void* g_pourObj = nullptr;
void* g_fixObj = nullptr;
unsigned long long g_gainCarried = 0, g_gainDropped = 0;

// Whose stream writes the ATV now: 0 the host, the local slot this client, else another client.
uint8_t SyncerOf(const std::wstring& key) {
    const auto* e = coop::atv_sync::FindEntry(key);
    return e ? e->syncerSlot : 0;
}

void FlushGain(bool force) {
    if (g_gain.key.empty()) return;
    auto* s = ClientSession();
    if (!s) { g_gain = Gain{}; return; }
    const uint64_t now = coop::atv_sync::NowMs();
    if (!force && now - g_gain.firstMs < kGainFlushMs) return;
    const uint8_t syncer = SyncerOf(g_gain.key);
    if (syncer != 0) {
        if (now - g_gain.firstMs < kGainHoldMs && !force) return;   // another client syncs it: wait for the host
        ++g_gainDropped;
        UE_LOGW("atv_part: CLIENT's refuel %.1f / repair %d on '%ls' dropped -- slot %u kept syncing the ATV for %llus "
                "(x%llu)", g_gain.fuel, g_gain.fix ? 1 : 0, g_gain.key.c_str(), static_cast<unsigned>(syncer),
                static_cast<unsigned long long>(kGainHoldMs / 1000), g_gainDropped);
        g_gain = Gain{};
        return;
    }
    if (g_gain.fuel > 0.0f) Ask(*s, g_gain.key, op::kAddFuel, 0, nullptr, g_gain.fuel);
    if (g_gain.fix) Ask(*s, g_gain.key, op::kAddHealth, 0, nullptr, 100.0f);
    // Whatever the host answers, its next block must re-express health on this copy: the local fix advanced the
    // actor but not the expressed baseline, so a refused fix's revert would otherwise run no updHealth.
    if (auto* e = coop::atv_sync::FindEntryMutable(g_gain.key)) e->condExpressed.health = -1000.0f;
    g_gain = Gain{};
}

void NoteGain(const std::wstring& key, float fuel, bool fix) {
    const uint8_t syncer = SyncerOf(key);
    if (syncer != 0 && syncer == coop::players::Registry::Get().LocalPeerId()) {
        if (++g_gainCarried == 1 || g_gainCarried % 50 == 0)
            UE_LOGI("atv_part: CLIENT refuel %.1f / repair %d on '%ls' -- this client syncs it, its own stream carries "
                    "it (x%llu)", fuel, fix ? 1 : 0, key.c_str(), g_gainCarried);
        return;
    }
    if (!g_gain.key.empty() && g_gain.key != key) FlushGain(true);
    if (g_gain.key.empty()) { g_gain.key = key; g_gain.firstMs = coop::atv_sync::NowMs(); }
    g_gain.fuel += fuel;
    g_gain.fix = g_gain.fix || fix;
}

sg::Verdict OnGascanFuelPre(const sg::Call& c) {
    g_pourObj = nullptr;
    std::wstring key;
    AC::Snapshot snap;
    void* player = nullptr;
    if (!ClientSession() || !Askable(c, key) || !Param(c, L"player", player) ||
        player != coop::players::Registry::Get().Local() || !AC::Read(c.object, snap))
        return sg::Verdict::Run;
    g_pourObj = c.object;
    g_fuelBefore = snap.fuel;
    return sg::Verdict::Run;
}

void OnGascanFuelPost(const sg::Call& c) {
    if (!g_pourObj || g_pourObj != c.object) return;
    g_pourObj = nullptr;
    std::wstring key;
    AC::Snapshot snap;
    if (!ClientSession() || !Askable(c, key) || !AC::Read(c.object, snap)) return;
    const float df = snap.fuel - g_fuelBefore;
    if (df > 0.0f) NoteGain(key, df, false);
}

sg::Verdict OnToolboxFixPre(const sg::Call& c) {
    g_fixObj = nullptr;
    std::wstring key;
    AC::Snapshot snap;
    if (!ClientSession() || !Askable(c, key) || !AC::Read(c.object, snap)) return sg::Verdict::Run;
    g_fixObj = c.object;
    g_healthBefore = snap.health;
    return sg::Verdict::Run;
}

void OnToolboxFixPost(const sg::Call& c) {
    if (!g_fixObj || g_fixObj != c.object) return;
    g_fixObj = nullptr;
    std::wstring key;
    AC::Snapshot snap;
    if (!ClientSession() || !Askable(c, key) || !AC::Read(c.object, snap)) return;
    if (snap.health > g_healthBefore) NoteGain(key, 0.0f, true);
}

// ---- HOST: the judge and the change --------------------------------------------------------------

bool HoldsUnscrewTool(uint8_t slot) {
    const std::wstring item = coop::hand_item::HeldItem(slot);
    return _wcsicmp(item.c_str(), L"tool_w") == 0 || _wcsicmp(item.c_str(), L"powertool") == 0;
}

bool SpotBesideSender(uint8_t slot, ue_wrap::FVector& out) {
    coop::RemotePlayer* puppet = coop::players::Registry::Get().Puppet(slot);
    void* body = puppet ? puppet->GetActor() : nullptr;
    ue_wrap::FVector at{};
    if (!body || !E::TryGetActorLocation(body, at)) return false;
    const ue_wrap::FVector fwd = E::GetActorForwardVector(body);
    out = ue_wrap::FVector{at.X + fwd.X * kBesideCm, at.Y + fwd.Y * kBesideCm, at.Z + kBesideUpCm};
    return true;
}

AP::Wheel WheelOf(const coop::net::AtvPartIntentPayload& p) {
    return AP::Wheel{Clamp(p.durability, 0.0f, 100.0f), Clamp(p.dirt, 0.0f, 1.0f), p.fixes};
}

// The part a refused fit, stow or insert took out of the sender's hand, born again beside the sender.
bool Refund(uint8_t slot, const coop::net::AtvPartIntentPayload& p) {
    ue_wrap::FVector at{};
    if (!AP::Resolve() || !SpotBesideSender(slot, at)) return false;
    void* part = p.op == op::kInsertBattery ? AP::SpawnBattery(at, Clamp(p.durability, 0.0f, 100.0f))
                                             : AP::SpawnWheel(at, WheelOf(p));
    if (part) ++g_stats.refunded;
    return part != nullptr;
}

// One of ATV_C's bitfield bools by name (empty, brokenn). False when it does not resolve.
bool WriteAtvBool(void* atv, const wchar_t* name, bool v) {
    int32_t off = -1;
    uint8_t mask = 0;
    if (!atv || !R::FindBoolProperty(R::ClassOf(atv), name, off, mask) || off < 0 || !mask) return false;
    uint8_t* byte = static_cast<uint8_t*>(atv) + off;
    if (v) *byte |= mask; else *byte &= static_cast<uint8_t>(~mask);
    return true;
}

// What the ATV's own state and the sender's hand say against the op; null when they allow it.
const char* Judge(const coop::net::AtvPartIntentPayload& p, const AC::Snapshot& snap, uint8_t slot) {
    const uint8_t bit = static_cast<uint8_t>(1u << p.index);
    switch (p.op) {
    case op::kRemoveWheel:
        if (!(snap.mask & bit)) return "that wheel is off already";
        return HoldsUnscrewTool(slot) ? nullptr : "the sender's hand holds no wrench or power tool";
    case op::kRemoveBattery:
        if (snap.battery < 0.0f) return "no battery is fitted";
        return HoldsUnscrewTool(slot) ? nullptr : "the sender's hand holds no wrench or power tool";
    case op::kFitWheel:
        if (snap.mask & bit) return "the socket is occupied";
        return p.durability > 0.0f ? nullptr : "the wheel is broken";
    case op::kStowSpare:
        return snap.hasSpare ? "the spare box is occupied" : nullptr;
    case op::kInsertBattery:
        return snap.battery >= 0.0f ? "a battery is fitted" : nullptr;
    case op::kTakeSpare:
        return snap.hasSpare ? nullptr : "the spare box is empty";
    case op::kAddFuel:
        if (!(p.durability > 0.0f) || p.durability > 100.0f) return "malformed amount";
        if (snap.fuel >= 100.0f) return "the tank is full";
        return coop::hand_item::LastHeldClassIs(slot, kCanClass) ? nullptr : "the sender's hand did not hold a gas can last";
    case op::kAddHealth:
        if (snap.health >= 100.0f) return "the ATV is not damaged";
        return coop::hand_item::LastHeldClassIs(slot, kToolboxClass) ? nullptr
                                                                       : "the sender's hand did not hold a toolbox last";
    default:
        return "malformed";
    }
}

// The change on the host's copy: the game's own unscrew for a part that leaves, the fields the body
// writes and its reducer for one that arrives. False when it did not take.
bool Run(void* atv, const coop::net::AtvPartIntentPayload& p, AC::Snapshot snap, uint8_t slot) {
    const uint8_t bit = static_cast<uint8_t>(1u << p.index);
    AC::Snapshot after;
    switch (p.op) {
    case op::kRemoveWheel:
        return AP::RunUnscrew(atv, p.index) && AC::Read(atv, after) && !(after.mask & bit);
    case op::kRemoveBattery:
        return AP::RunUnscrew(atv, -1) && AC::Read(atv, after) && after.battery < 0.0f;
    case op::kFitWheel: {
        const AP::Wheel w = WheelOf(p);
        snap.mask |= bit;
        snap.dur[p.index] = w.durability;
        snap.dirt[p.index] = w.dirt;
        snap.fixes[p.index] = p.fixes;
        return AC::WriteAccumulators(atv, snap) && AC::WritePresence(atv, snap.mask, snap.hasSpare) &&
               AC::CallVerb(atv, AC::Verb::UpdTires);
    }
    case op::kStowSpare: {
        const AP::Wheel w = WheelOf(p);
        snap.spareDur = w.durability;
        snap.spareDirt = w.dirt;
        snap.spareFixes = p.fixes;
        return AC::WriteAccumulators(atv, snap) && AC::WritePresence(atv, snap.mask, true) &&
               AC::CallVerb(atv, AC::Verb::UpdSpareTire);
    }
    case op::kInsertBattery:
        return AC::WriteBattery(atv, Clamp(p.durability, 0.0f, 100.0f)) && AC::CallVerb(atv, AC::Verb::UpdBattery);
    case op::kTakeSpare: {
        ue_wrap::FVector at{};
        if (!SpotBesideSender(slot, at)) return false;
        if (!AP::SpawnWheel(at, AP::Wheel{snap.spareDur, snap.spareDirt, snap.spareFixes})) return false;
        return AC::WritePresence(atv, snap.mask, false) && AC::CallVerb(atv, AC::Verb::UpdSpareTire);
    }
    case op::kAddFuel:
        // fuelUp's own writes: the fuel, and the run-out latch cleared once there is any.
        snap.fuel = Clamp(snap.fuel + p.durability, 0.0f, 100.0f);
        return AC::WriteAccumulators(atv, snap) && (snap.fuel <= 0.0f || WriteAtvBool(atv, L"empty", false));
    case op::kAddHealth:
        // toolboxFix's own writes (its 2D sound stays with the fixer): health 100, the broken latch off, updHealth.
        snap.health = 100.0f;
        return AC::WriteAccumulators(atv, snap) && WriteAtvBool(atv, L"brokenn", false) &&
               AC::CallVerb(atv, AC::Verb::UpdHealth);
    default:
        return false;
    }
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watchAsked) return;
    g_watchAsked = true;
    const bool ok = sg::WatchName(kRowUnscrewPanel, kTagPart, &OnUnscrewPre, nullptr) &&
                    sg::WatchName(kRowPutTire, kTagPart, &OnPutTirePre, nullptr) &&
                    sg::WatchName(kRowPlayerUsedOn, kTagPart, &OnPlayerUsedOnPre, nullptr) &&
                    sg::WatchName(kRowActionOptionIndex, kTagPart, &OnActionPre, nullptr) &&
                    sg::WatchName(kRowGascanFuel, kTagPart, &OnGascanFuelPre, &OnGascanFuelPost) &&
                    sg::WatchName(kRowToolboxFix, kTagPart, &OnToolboxFixPre, &OnToolboxFixPost);
    if (!ok)
        UE_LOGE("atv_part: the script gate refused a watch on ATV_C -- for the rest of this process a client's "
                "wheel, spare or battery work changes only its own copy");
}

void Tick() { FlushGain(false); }

void OnIntent(coop::net::Session& session, const coop::net::AtvPartIntentPayload& payload, uint8_t senderSlot) {
    UE_ASSERT_GAME_THREAD("atv_part_intent::OnIntent");
    if (session.role() != coop::net::Role::Host || senderSlot < 1 || senderSlot >= coop::net::kMaxPeers) return;
    if (!session.IsSlotWorldReady(senderSlot)) return;  // a client asks nothing before its world; a forged send
    const std::wstring key = coop::net::StringFromWireKey(payload.key);
    const bool wheelOp = payload.op == op::kRemoveWheel || payload.op == op::kFitWheel;
    const char* why = nullptr;
    bool partOwed = false;  // a part left the sender's hand for this ask: a refusal gives it back
    coop::element::IntentSubject subject{};
    coop::atv_sync::TableView view{};
    AC::Snapshot snap;
    // A part-less op names no wheel, so its index is 0; Judge and Run shift by it.
    if (payload.op >= op::kOpCount || (wheelOp ? payload.index >= kWheels : payload.index != 0) ||
        !std::isfinite(payload.durability) || !std::isfinite(payload.dirt)) {
        why = "malformed";
    } else {
        // The hand is judged before the pace: the client destroyed its part when it asked, so a paced
        // ask that did carry a part owes it back. One part per hand state keeps a flood from minting more.
        if (TakesHeldPart(payload.op)) {
            const uint32_t handState = coop::hand_item::StatesApplied(senderSlot) + 1;
            if (!coop::hand_item::LastHeldClassIs(senderSlot,
                                                  payload.op == op::kInsertBattery ? kBatteryClass : kWheelClass))
                why = "the sender's hand did not hold that part last";
            else if (g_partTakenAt[senderSlot] == handState)
                why = "the part in the sender's hand was given already";
            else {
                g_partTakenAt[senderSlot] = handState;
                partOwed = true;
            }
        }
        const bool addOp = payload.op == op::kAddFuel || payload.op == op::kAddHealth;
        if (!why && !(addOp ? g_addBuckets[senderSlot].Take(kAddBudget, coop::atv_sync::NowMs())
                            : g_buckets[senderSlot].Take(kBudget, coop::atv_sync::NowMs())))
            why = "paced";
    }
    if (!why) {
        if (!coop::atv_sync::ReadTable(key, view) || !view.actor) {
            why = "no live ATV by that key";
        } else if (!(subject = coop::element::IntentTarget::ForClientIntent(session, senderSlot, kReachUU)
                                   .Authorize(view.actor))) {
            why = coop::element::OutcomeName(subject.outcome);
        } else if (view.syncerSlot != 0) {
            // Presence reaches the clients from the host's own copy, which the stream carries only while
            // the host syncs the ATV.
            why = "a client syncs the ATV (it is driven or carried)";
        } else if (!AP::Resolve() || (!AC::Resolved() && !AC::Resolve()) || !AC::Read(view.actor, snap)) {
            why = "the ATV's condition does not read";
        } else {
            why = Judge(payload, snap, senderSlot);
        }
    }
    if (!why && !Run(view.actor, payload, snap, senderSlot)) why = "the change did not take on the host's copy";
    if (why) {
        ++g_stats.refused;
        const bool refunded = partOwed && Refund(senderSlot, payload);
        UE_LOGI("atv_part: DENY slot=%u %s on '%ls' index=%u -- %s (%.0f uu of %.0f)%s",
                static_cast<unsigned>(senderSlot), OpName(payload.op), key.c_str(), payload.index, why,
                subject.distUU, subject.reachUU,
                !partOwed ? "" : refunded ? "; the part is given back beside the sender"
                                          : "; the part could NOT be given back");
        return;
    }
    ++g_stats.ran;
    // The host's copy changed under the row's expressed baseline: the next block applied to it seeds
    // the baseline from the actor again.
    if (auto* e = coop::atv_sync::FindEntryMutable(key)) e->condExpressedSeeded = false;
    UE_LOGI("atv_part: host ran slot %u's ask to %s on '%ls' index=%u amount=%.1f (was mask=%02X spare=%d battery=%.1f "
            "fuel=%.1f health=%.1f)",
            static_cast<unsigned>(senderSlot), OpName(payload.op), key.c_str(), payload.index, payload.durability,
            snap.mask, snap.hasSpare ? 1 : 0, snap.battery, snap.fuel, snap.health);
}

Stats GetStats() { return g_stats; }

void OnDisconnect() {
    if (g_stats.asked || g_stats.ran || g_stats.refused)
        UE_LOGI("atv_part: session end -- asked=%llu ran=%llu refused=%llu refunded=%llu",
                static_cast<unsigned long long>(g_stats.asked), static_cast<unsigned long long>(g_stats.ran),
                static_cast<unsigned long long>(g_stats.refused), static_cast<unsigned long long>(g_stats.refunded));
    g_stats = Stats{};
    g_lastAsk = LastAsk{};
    for (auto& b : g_buckets) b.Reset();
    for (auto& b : g_addBuckets) b.Reset();
    g_gain = Gain{};
    g_pourObj = g_fixObj = nullptr;
    for (auto& t : g_partTakenAt) t = 0;
}

}  // namespace coop::atv_part_intent
