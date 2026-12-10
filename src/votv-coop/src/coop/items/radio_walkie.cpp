// coop/items/radio_walkie.cpp -- see coop/items/radio_walkie.h.

#include "coop/items/radio_walkie.h"

#include "coop/items/radio_item.h"
#include "coop/net/protocol.h"
#include "coop/player/players_registry.h"
#include "coop/voice/voice_chat.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/hotbar/icons.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop::radio_walkie {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;

// Every prop's hand verbs live on prop_C; the music radio class that carries the walkie overrides the menu pair.
UE_FACT_FN(kRowLmb, "radio_walkie", L"prop_C", L"playerHandUse_LMB", Declared);
UE_FACT_FN(kRowLmbUp, "radio_walkie", L"prop_C", L"playerHandRelease_LMB", Declared);
UE_FACT_FN(kRowRmb, "radio_walkie", L"prop_C", L"playerHandUse_RMB", Declared);
UE_FACT_FN(kRowRmbUp, "radio_walkie", L"prop_C", L"playerHandRelease_RMB", Declared);
UE_FACT_FN(kRowUsedOn, "radio_walkie", L"prop_C", L"playerUsedOn", Declared);
UE_FACT_FN(kRowAction, "radio_walkie", L"prop_radio_internet_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowOptions, "radio_walkie", L"prop_radio_internet_C", L"getActionOptions", Declared);
UE_FACT_FN(kRowUseRadio, "radio_walkie", L"prop_radio_internet_C", L"useRadio", Declared);
constexpr int kTag = 0x57A1;

constexpr uint8_t kActUse = 4, kActToggle = 5;   // enum_interactionActions, read from the game (radio_probe)
constexpr float kTalkSeconds = 30.f * 60.f;      // a full battery talks this long
constexpr float kListenSeconds = 8.f * 3600.f;   // and listens this long
constexpr float kLowAt = 0.20f;
constexpr ULONGLONG kDoubleTapMs = 350, kLowBeepEveryMs = 15000;
constexpr float kHearCm = 800.f, kFullHearCm = 150.f, kGroundTalkCm = 400.f;

struct Set {
    bool on = true, lock = false;
    uint8_t channel = 1;
    float battery = 1.f;
};

Set g_me;                                  // the set in this player's hand or hotbar
std::unordered_map<void*, Set> g_ground;   // sets on the ground, as this peer knows them
void* g_lastHeld = nullptr;                // the walkie actor in the hand last tick
bool g_lmbDown = false;
ULONGLONG g_lastPress = 0, g_lastBeep = 0, g_lastTick = 0, g_lastSave = 0, g_lastScan = 0;
void* g_nearGround = nullptr;
float g_nearDist = 1e9f;
bool g_watched = false, g_loaded = false, g_dirty = false;
std::atomic<uint32_t> g_hud{0};

R::ParamOffset g_offHoldName{L"holdPropName"};
R::ParamOffset g_offHoldObj{L"holdObject"};
R::ParamOffset g_offAction{L"Action"};
R::ParamOffset g_offEnum{L"options_enum"};

std::wstring StatePath() { return ue_wrap::paths::ModDataDir() + L"\\walkie_state.txt"; }

void Load() {
    g_loaded = true;
    if (const char* t = std::getenv("VOTVCOOP_RADIO_TESTCH")) {   // a two-copy test starts both sets on one channel
        g_me.channel = static_cast<uint8_t>(std::clamp(std::atoi(t), 1, 5));
        g_me.on = true;
        return;
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, StatePath().c_str(), L"r") != 0 || !f) return;
    int on = 1, ch = 1;
    float b = 1.f;
    if (std::fscanf(f, "%d %d %f", &on, &ch, &b) == 3) {
        g_me.on = on != 0;
        g_me.channel = static_cast<uint8_t>(std::clamp(ch, 1, 5));
        g_me.battery = std::clamp(b, 0.f, 1.f);
    }
    std::fclose(f);
}

void Save() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, StatePath().c_str(), L"w") != 0 || !f) return;
    std::fprintf(f, "%d %d %.4f\n", g_me.on ? 1 : 0, g_me.channel, g_me.battery);
    std::fclose(f);
    g_dirty = false;
}

void* LocalPlayer() { return coop::players::Registry::Get().Local(); }

void* HeldMain() {
    void* p = LocalPlayer();
    if (!p || !R::IsLive(p)) return nullptr;
    static int32_t off = -2;
    if (off == -2) off = R::FindPropertyOffset(R::ClassOf(p), L"holdingActor_main");
    if (off < 0) return nullptr;
    void* a = *reinterpret_cast<void**>(static_cast<uint8_t*>(p) + off);
    return (a && R::IsLive(a)) ? a : nullptr;
}

// The set a verb on `actor` acts on: this player's own when it is the one in the hand, else that ground set.
Set& SetOf(void* actor) {
    if (actor && actor == g_lastHeld) return g_me;
    return g_ground[actor];
}

void Say(const Set& s, const char* what) {
    UE_LOGI("radio_walkie: %s -- ch %d, %s, battery %d%%%s", what, s.channel, s.on ? "on" : "off",
            static_cast<int>(s.battery * 100.f + 0.5f), s.lock ? ", mic locked open" : "");
}

void TogglePower(void* actor) {
    Set& s = SetOf(actor);
    s.on = !s.on;
    if (!s.on) s.lock = false;
    g_dirty = true;
    coop::voice_chat::PlayRadioClick();
    Say(s, s.on ? "power on" : "power off");
}

// ---- the watches ----

SG::Verdict OnLmb(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object)) return SG::Verdict::Run;
    const ULONGLONG now = GetTickCount64();
    Set& s = SetOf(c.object);
    if (now - g_lastPress < kDoubleTapMs) {
        s.lock = !s.lock;
        Say(s, s.lock ? "double tap: mic locked open" : "double tap: mic lock off");
    }
    g_lastPress = now;
    g_lmbDown = true;
    return SG::Verdict::Cancel;
}

SG::Verdict OnLmbUp(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object)) return SG::Verdict::Run;
    g_lmbDown = false;
    return SG::Verdict::Cancel;
}

SG::Verdict OnRmb(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object)) return SG::Verdict::Run;
    TogglePower(c.object);
    return SG::Verdict::Cancel;
}

SG::Verdict OnRmbUp(const SG::Call& c) {
    return coop::radio_item::IsWalkie(c.object) ? SG::Verdict::Cancel : SG::Verdict::Run;
}

// Batteries used on a set fill it, and are used up.
SG::Verdict OnUsedOn(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object) || !c.locals) return SG::Verdict::Run;
    const int32_t on = g_offHoldName.Of(c.function), oo = g_offHoldObj.Of(c.function);
    if (on < 0) return SG::Verdict::Run;
    const std::wstring held = R::ToString(*reinterpret_cast<const R::FName*>(c.locals + on));
    std::wstring low = held;
    for (auto& ch : low) ch = static_cast<wchar_t>(towlower(ch));
    if (low.find(L"batt") == std::wstring::npos || low.find(L"charger") != std::wstring::npos ||
        low.find(L"wire") != std::wstring::npos)
        return SG::Verdict::Run;
    Set& s = SetOf(c.object);
    s.battery = 1.f;
    g_dirty = true;
    void* obj = oo >= 0 ? *reinterpret_cast<void**>(c.locals + oo) : nullptr;
    if (obj && R::IsLive(obj)) E::DestroyActor(obj);
    Say(s, "new battery");
    return SG::Verdict::Cancel;
}

// The hold-E menu: Use steps the channel, Toggle is power.
SG::Verdict OnAction(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object) || !c.locals) return SG::Verdict::Run;
    const int32_t oa = g_offAction.Of(c.function);
    if (oa < 0) return SG::Verdict::Run;
    const uint8_t a = c.locals[oa];
    if (a == kActUse) {
        Set& s = SetOf(c.object);
        s.channel = static_cast<uint8_t>(s.channel % coop::net::kRadioChannels + 1);
        g_dirty = true;
        coop::voice_chat::PlayRadioClick();
        Say(s, "channel");
        return SG::Verdict::Cancel;
    }
    if (a == kActToggle) {
        TogglePower(c.object);
        return SG::Verdict::Cancel;
    }
    return SG::Verdict::Run;
}

// The music radio offers only Use (its link box); the walkie also offers Toggle.
void OnOptions(const SG::Call& c) {
    if (!coop::radio_item::IsWalkie(c.object) || !c.locals) return;
    const int32_t oe = g_offEnum.Of(c.function);
    if (oe < 0) return;
    uint8_t* p = SG::OutParamPtr(c, oe);
    if (!p) p = c.locals + oe;
    struct Arr { uint8_t* data; int32_t num, max; };
    auto* arr = reinterpret_cast<Arr*>(p);
    if (arr->num < 0 || arr->num > 32) return;
    for (int i = 0; i < arr->num; ++i)
        if (arr->data[i] == kActToggle) return;
    if (arr->num >= arr->max) {
        auto* nd = static_cast<uint8_t*>(R::EngineAlloc(static_cast<size_t>(arr->num + 4), 0));
        if (!nd) return;
        if (arr->data && arr->num > 0) std::memcpy(nd, arr->data, static_cast<size_t>(arr->num));
        if (arr->data) R::EngineFree(arr->data);
        arr->data = nd;
        arr->max = arr->num + 4;
    }
    arr->data[arr->num++] = kActToggle;
}

SG::Verdict OnUseRadio(const SG::Call& c) {
    return coop::radio_item::IsWalkie(c.object) ? SG::Verdict::Cancel : SG::Verdict::Run;
}

void Watch() {
    g_watched = true;
    bool ok = SG::WatchName(kRowLmb, kTag, &OnLmb, nullptr);
    ok &= SG::WatchName(kRowLmbUp, kTag, &OnLmbUp, nullptr);
    ok &= SG::WatchName(kRowRmb, kTag, &OnRmb, nullptr);
    ok &= SG::WatchName(kRowRmbUp, kTag, &OnRmbUp, nullptr);
    ok &= SG::WatchName(kRowUsedOn, kTag, &OnUsedOn, nullptr);
    ok &= SG::WatchName(kRowAction, kTag, &OnAction, nullptr);
    ok &= SG::WatchName(kRowOptions, kTag, nullptr, &OnOptions);
    ok &= SG::WatchName(kRowUseRadio, kTag, &OnUseRadio, nullptr);
    UE_LOGI("radio_walkie: controls watched (%s)", ok ? "all taken" : "some refused -- see the gate's log");
}

// ---- the tick ----

void ScanGround(const ue_wrap::FVector& me, void* held) {
    void* cls = ue_wrap::object_index::ClassByName(L"prop_radio_internet_C");
    g_nearGround = nullptr;
    g_nearDist = 1e9f;
    if (!cls) return;
    struct Ctx { ue_wrap::FVector at; void* held; void* best; float bestD; std::vector<void*> live; };
    Ctx x{me, held, nullptr, 1e9f, {}};
    ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t index) {
        if (!obj || (R::SlotFlags(index) & (R::slot_flags::Dying | R::slot_flags::NotYetReadable))) return;
        auto* k = static_cast<Ctx*>(ctx);
        if (obj == k->held || !coop::radio_item::IsWalkie(obj)) return;
        k->live.push_back(obj);
        ue_wrap::FVector p{};
        if (!E::TryGetActorLocation(obj, p)) return;
        const float d = std::sqrt((p.X - k->at.X) * (p.X - k->at.X) + (p.Y - k->at.Y) * (p.Y - k->at.Y) +
                                  (p.Z - k->at.Z) * (p.Z - k->at.Z));
        if (d < k->bestD) { k->bestD = d; k->best = obj; }
    }, &x);
    // Forget sets that left the world.
    for (auto it = g_ground.begin(); it != g_ground.end();) {
        if (std::find(x.live.begin(), x.live.end(), it->first) == x.live.end()) it = g_ground.erase(it);
        else ++it;
    }
    g_nearGround = x.best;
    g_nearDist = x.bestD;
}

uint8_t StaticOf(float b) { return b > kLowAt ? 0 : b > 0.10f ? 1 : b > 0.05f ? 2 : 3; }

void PublishHud(bool show, const Set& s, bool tx, bool ground) {
    uint32_t v = 0;
    if (show) {
        v = 1u | (s.on ? 2u : 0u) | (tx ? 4u : 0u) | (s.lock ? 8u : 0u) | (s.battery <= kLowAt ? 16u : 0u) |
            (ground ? 32u : 0u) | (static_cast<uint32_t>(s.channel) << 8) |
            (static_cast<uint32_t>(std::lround(s.battery * 100.f)) << 16);
    }
    g_hud.store(v, std::memory_order_release);
}

}  // namespace

void Tick() {
    if (!g_loaded) Load();
    if (!g_watched && SG::IsInstalled()) Watch();
    const ULONGLONG now = GetTickCount64();
    const float dt = g_lastTick ? std::min(0.5f, static_cast<float>(now - g_lastTick) / 1000.f) : 0.f;
    g_lastTick = now;

    void* player = LocalPlayer();
    ue_wrap::FVector me{};
    if (!player || !E::TryGetActorLocation(player, me)) {
        coop::voice_chat::SetRadioLocal({});
        PublishHud(false, g_me, false, false);
        return;
    }
    // The hand: a walkie that leaves it whole is set down, and keeps this player's settings; one picked up brings its own.
    void* hand = HeldMain();
    void* held = (hand && coop::radio_item::IsWalkie(hand)) ? hand : nullptr;
    if (held != g_lastHeld) {
        if (g_lastHeld && R::IsLive(g_lastHeld) && !held) {
            g_ground[g_lastHeld] = g_me;   // set down (or thrown): it keeps going as it was
            g_ground[g_lastHeld].on = g_me.on;
            g_lmbDown = false;
        }
        if (held) {
            auto it = g_ground.find(held);
            if (it != g_ground.end()) { g_me = it->second; g_ground.erase(it); }
        }
        UE_LOGI("radio_walkie: hand now %s", held ? "holds a walkie" : "holds no walkie");
        g_lastHeld = held;
        g_dirty = true;
    }
    if (now - g_lastScan > 500) { g_lastScan = now; ScanGround(me, held); }
    bool inHotbar = false;
    if (!held) {
        ue_wrap::hotbar::State hs;
        inHotbar = ue_wrap::hotbar::Read(hs) && ue_wrap::hotbar::HasItemNamed(hs, L"walkie");
    }

    coop::voice_chat::RadioLocal r;
    Set* use = nullptr;
    bool tx = false, ground = false;
    if (held || inHotbar) {
        use = &g_me;
        r.hearGain = 1.f;
        tx = held ? (g_lmbDown || g_me.lock) : g_me.lock;
    } else if (g_nearGround && g_nearDist < kHearCm) {
        use = &g_ground[g_nearGround];
        ground = true;
        r.hearGain = g_nearDist <= kFullHearCm ? 1.f : std::max(0.f, 1.f - (g_nearDist - kFullHearCm) / (kHearCm - kFullHearCm));
        tx = use->lock && g_nearDist < kGroundTalkCm;
    }
    if (use) {
        Set& s = *use;
        const bool alive = s.on && s.battery > 0.f;
        if (alive) {
            s.battery = std::max(0.f, s.battery - dt / (tx ? kTalkSeconds : kListenSeconds));
            if (s.battery <= 0.f) Say(s, "battery dead");
        }
        r.have = true;
        r.on = alive;
        r.tx = alive && tx;
        r.channel = s.channel;
        r.staticLvl = StaticOf(s.battery);
        r.dim = 0;   // other dimensions: not detected yet
        if (alive && s.battery <= kLowAt && now - g_lastBeep > kLowBeepEveryMs) {
            g_lastBeep = now;
            coop::voice_chat::PlayRadioLowBeep();
        }
        PublishHud(true, s, r.tx, ground);
    } else {
        PublishHud(false, g_me, false, false);
    }
    coop::voice_chat::SetRadioLocal(r);
    if (g_dirty && now - g_lastSave > 5000) { g_lastSave = now; Save(); }
}

Hud GetHud() {
    const uint32_t v = g_hud.load(std::memory_order_acquire);
    Hud h;
    h.show = (v & 1u) != 0;
    h.on = (v & 2u) != 0;
    h.tx = (v & 4u) != 0;
    h.lock = (v & 8u) != 0;
    h.low = (v & 16u) != 0;
    h.ground = (v & 32u) != 0;
    h.channel = static_cast<uint8_t>((v >> 8) & 0xFF);
    h.percent = static_cast<uint8_t>((v >> 16) & 0xFF);
    return h;
}

}  // namespace coop::radio_walkie
