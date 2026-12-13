// coop/player/jack_echo_shop.cpp -- Handsome Jack's ECHO shop. See the header.
//
// Templates reused (Kam's template rule): link_ocarina (a hero quirk keyed on the skin's HeroFamily, the window-thread
// key hook feeding a queue that Tick drains, a HUD getter under a lock read by ui/, the UI folder found under the
// paks, one wire kind with an op byte whose client op is a request the host judges), link_ocarina_host (a slot's body
// and skin on the host, the claimed-place check, the per-slot cooldown table), radio_item / order_sync (the game's own
// list_store prices through store_catalog), balance_sync (the host's economy::AddPoints is carried to every peer).

#include "coop/player/jack_echo_shop.h"

#include "coop/comms/chat_feed.h"
#include "coop/input/input_owner.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hero_voice.h"
#include "coop/player/jack_calls.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/skin_registry.h"
#include "coop/session/player_handshake.h"
#include "coop/world/hyperion_bots.h"
#include "coop/world/jack_actors.h"
#include "coop/world/moonshot.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/world/economy.h"
#include "ue_wrap/world/store_catalog.h"
#include "ui/input_focus.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace coop::jack_echo_shop {
namespace {

namespace N = coop::net;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace HV = coop::hero_voice;

constexpr UINT kShopKey = 'Q';
constexpr const char* kUiSfx = "bl2_echo";
constexpr int kUiChannel = 7;   // hero_voice world channel, this peer alone (world-wide: no place)
// bl2_echo.step<N>.wav, sorted: the take index is N - 1 (jack_shop/scripts/make_jack_clips.py).
constexpr int kSndOpen = 0, kSndClose = 1, kSndNav = 2, kSndConfirm = 3, kSndBack = 4, kSndBuy = 5, kSndNoMoney = 6;
constexpr float kUiGain = 0.8f;

// ---- the stock ----
// Kam 12-11: "CL4P-TP, a cheaper Omega Kerfur". The Omega's list_store row key is not known for sure: these are tried
// in order and the first priced row wins; with none, kOmegaFallback (a GUESS, logged).
const wchar_t* const kOmegaRows[] = {L"kerfurOmega", L"kerfur_omega", L"omegaKerfur", L"kerfurO", L"omega_kerfur",
                                     L"kerfurOmega_C", L"omega"};
constexpr int kOmegaFallback = 2500;    // GUESS
constexpr int kClapPct = 60;            // the CL4P unit: 60% of the Omega
constexpr int kLoaderPrice = 900;       // GUESS: Kam to tune
struct ItemDef { uint8_t id; const char* name; const char* blurb; int cooldownS; };
constexpr ItemDef kItems[] = {
    {N::kJackItemClaptrap, "Hyperion CL4P Unit", "A generic CL4P. Follows you, opens doors, never shuts up.", 120},
    {N::kJackItemLoader, "Hyperion Loader", "Patrols the base for 20 minutes. No guns.", 60},
};
constexpr int kItemCount = static_cast<int>(sizeof(kItems) / sizeof(kItems[0]));
constexpr int kBossRow = kItemCount;          // "The Boss" (jack_calls): after the stock
constexpr int kMenuRows = kItemCount + 1;
constexpr float kClaimSlackCm = 600.f;
constexpr int64_t kWaitMs = 5000;       // a buy the host never answered: given up
constexpr float kStatusS = 4.f;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<N::Session*> g_session{nullptr};
std::atomic<bool> g_isJack{false};   // the window thread: whether Q is ours
std::atomic<bool> g_openFlag{false}; // the window thread: whether the arrows and Enter are ours

constexpr int kActToggle = 1, kActClose = 2, kActUp = 3, kActDown = 4, kActBuy = 5;
std::mutex g_keyMu;
std::vector<int> g_keys;

// game thread
bool g_wasJack = false;
bool g_open = false;
int g_sel = 0;
uint32_t g_seq = 0;
int64_t g_waitUntil = 0;
int64_t g_localCoolUntil[N::kJackItemCount] = {};   // this peer's view of its own cooldowns
std::string g_status;
int64_t g_statusUntil = 0;
bool g_statusBad = false;
// the host's
int64_t g_hostCoolUntil[coop::players::kMaxPeers][N::kJackItemCount] = {};
// prices
int g_omega = 0;
int64_t g_priceTriedAt = 0;
bool g_priceLogged = false;

std::mutex g_hudMu;
Hud g_hud;

std::mutex g_dirMu;
std::wstring g_uiDir;
bool g_dirTried = false;

uint8_t LocalSlot() { return coop::players::Registry::Get().LocalPeerId(); }

bool IsHostHere() {
    N::Session* s = g_session.load(std::memory_order_acquire);
    return !s || !s->running() || s->role() == N::Role::Host;
}

const ItemDef* Def(uint8_t item) {
    for (const ItemDef& d : kItems)
        if (d.id == item) return &d;
    return nullptr;
}

void Ui(int take) { HV::WorldPlay(kUiChannel, kUiSfx, HV::Event::Step, take, true, 0.f, 0.f, 0.f, kUiGain, 0); }

void Status(const std::string& s, bool bad) {
    g_status = s;
    g_statusBad = bad;
    g_statusUntil = NowMs() + static_cast<int64_t>(kStatusS * 1000.f);
}

int OmegaPrice() {
    if (g_omega > 0) return g_omega;
    const int64_t now = NowMs();
    if (g_priceTriedAt != 0 && now - g_priceTriedAt < 5000) return 0;
    g_priceTriedAt = now;
    if (!ue_wrap::store_catalog::Ready()) return 0;
    for (const wchar_t* row : kOmegaRows) {
        const ue_wrap::store_catalog::Row* r = ue_wrap::store_catalog::Find(row);
        if (r && r->price > 0) {
            g_omega = r->price;
            UE_LOGI("jack_echo_shop: the Omega Kerfur's list_store row '%ls' costs %d points", row, g_omega);
            return g_omega;
        }
    }
    g_omega = kOmegaFallback;
    if (!g_priceLogged) {
        g_priceLogged = true;
        UE_LOGW("jack_echo_shop: no Omega Kerfur row in list_store under any known key -- the CL4P unit priced from a "
                "fallback Omega of %d (GUESS)", kOmegaFallback);
    }
    return g_omega;
}

int PriceOf(uint8_t item) {
    if (item == N::kJackItemLoader) return kLoaderPrice;
    if (item == N::kJackItemClaptrap) {
        const int omega = OmegaPrice();
        if (omega <= 0) return 0;
        return (std::max)(10, (omega * kClapPct / 100 + 5) / 10 * 10);
    }
    return 0;
}

std::string Points(int n) {   // 12345 -> "12,345"
    std::string s = std::to_string(n < 0 ? -n : n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return n < 0 ? "-" + s : s;
}

const char* RefusalText(uint8_t r) {
    switch (r) {
    case N::kJackResultNotJack:  return "Only Handsome Jack can use this ECHO.";
    case N::kJackResultCooldown: return "Hyperion is still loading the next Moonshot.";
    case N::kJackResultPoints:   return "Not enough points.";
    case N::kJackResultNoSky:    return "No open sky near you for the Moonshot. Get outside.";
    case N::kJackResultDeployed: return "You already have one of those out.";
    case N::kJackResultNoPrice:  return "Hyperion's billing is down. Try again.";
    case N::kJackResultTooFar:   return "The host doesn't see you there.";
    case N::kJackResultIndoors:  return "No clear sky - step outside.";
    default:                     return "The order didn't go through.";
    }
}

void FindUiDir() {
    if (g_dirTried) return;
    g_dirTried = true;
    std::wstring found;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        const std::wstring d = dir + L"\\jack_echo\\";
        std::error_code ec;
        if (std::filesystem::exists(d + L"panel.png", ec)) { found = d; break; }
    }
    if (found.empty()) UE_LOGW("jack_echo_shop: no jack_echo\\panel.png under LogicMods -- the ECHO menu draws plain");
    std::lock_guard<std::mutex> lk(g_dirMu);
    g_uiDir = found;
}

void PublishHud() {
    Hud h;
    h.open = g_open;
    h.sel = g_sel;
    h.count = kMenuRows;
    const int64_t now = NowMs();
    for (int i = 0; i < kItemCount && i < 2; ++i) {
        const ItemDef& d = kItems[i];
        HudItem& it = h.items[i];
        it.item = d.id;
        std::snprintf(it.name, sizeof(it.name), "%s", d.name);
        std::snprintf(it.blurb, sizeof(it.blurb), "%s", d.blurb);
        it.price = g_open ? PriceOf(d.id) : 0;   // the price list is read only while the menu shows
        const int64_t left = g_localCoolUntil[d.id] - now;
        it.cooldownS = left > 0 ? static_cast<float>(left) / 1000.f : 0.f;
        it.out = coop::hyperion_bots::CountOwned(d.id, LocalSlot()) > 0;
    }
    {
        const coop::jack_calls::Boss b = coop::jack_calls::GetBoss();
        HudItem& it = h.items[kBossRow];
        it.boss = true;
        std::snprintf(it.name, sizeof(it.name), "The Boss");
        it.bossState = b.inCall ? 3 : b.ringing ? (b.canAnswer ? 1 : 2) : 0;
        it.enabled = b.canAnswer;
        it.rangeM = b.rangeM;
    }
    int32_t pts = 0;
    h.pointsKnown = g_open && ue_wrap::economy::ReadPoints(&pts);
    h.points = pts;
    if (now < g_statusUntil) {
        std::snprintf(h.status, sizeof(h.status), "%s", g_status.c_str());
        h.statusS = static_cast<float>(g_statusUntil - now) / 1000.f;
        h.statusBad = g_statusBad;
    }
    h.waiting = g_waitUntil > now;
    std::lock_guard<std::mutex> lk(g_hudMu);
    g_hud = h;
}

void OpenMenu() {
    if (g_open) return;
    g_open = true;
    g_openFlag.store(true, std::memory_order_release);
    if (coop::jack_calls::GetBoss().ringing) g_sel = kBossRow;   // a call rings: The Boss is picked
    HV::WorldWarm(kUiSfx);
    Ui(kSndOpen);
    UE_LOGI("jack_echo_shop: the ECHO is open");
}

void CloseMenu(const char* why, bool sound) {
    if (!g_open) return;
    g_open = false;
    g_openFlag.store(false, std::memory_order_release);
    if (sound) Ui(kSndClose);
    UE_LOGI("jack_echo_shop: the ECHO closed (%s)", why);
}

// ---- the result, on the buyer ----
void ApplyResult(const N::JackShopPayload& p) {
    g_waitUntil = 0;
    const ItemDef* d = Def(p.item);
    if (p.result == N::kJackResultOk) {
        if (d) g_localCoolUntil[p.item] = NowMs() + static_cast<int64_t>(d->cooldownS) * 1000;
        Ui(kSndBuy);
        Status(std::string(d ? d->name : "Your order") + " is on its way by Moonshot! (-" + Points(p.price) + " points)",
               false);
        coop::chat_feed::Push(std::string("Hyperion: ") + (d ? d->name : "Order") + " inbound by Moonshot.",
                              coop::chat_feed::Keep::Transient);
    } else {
        if (p.result == N::kJackResultCooldown && p.item < N::kJackItemCount && std::isfinite(p.amount) && p.amount > 0.f)
            g_localCoolUntil[p.item] = NowMs() + static_cast<int64_t>(p.amount * 1000.f);
        Ui(p.result == N::kJackResultPoints || p.result == N::kJackResultIndoors ? kSndNoMoney : kSndBack);
        Status(RefusalText(p.result), true);
    }
    UE_LOGI("jack_echo_shop: buy of item %u answered %u (%d points)", static_cast<unsigned>(p.item),
            static_cast<unsigned>(p.result), p.price);
}

// ---- the host's judgement ----
void* BodyOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) ? me : nullptr;
    }
    if (slot < 0 || slot >= coop::players::kMaxPeers) return nullptr;
    if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}

const std::string& SkinOfSlot(int slot) {
    return slot == coop::players::Registry::Get().LocalPeerId() ? coop::local_body::LocalSkinName()
                                                                : coop::player_handshake::SkinForSlot(slot);
}

// Kam 12-11: "only moonshot when outside". `body` is a player's capsule middle: outdoors when the line from his head
// straight up is clear for kSkyCheckCm and he is not inside the base building (majin_buu's base boxes).
constexpr float kSkyCheckCm = 5000.f;
struct BaseBox { float x0, x1, y0, y1, z0, z1; };
constexpr BaseBox kBaseBoxes[] = {{-1380.f, 100.f, 420.f, 2300.f, 6150.f, 6600.f}, {100.f, 460.f, 1400.f, 2250.f, 6150.f, 6600.f}};
bool Outdoors(const ue_wrap::FVector& body) {
    for (const BaseBox& b : kBaseBoxes)
        if (body.X > b.x0 && body.X < b.x1 && body.Y > b.y0 && body.Y < b.y1 && body.Z > b.z0 && body.Z < b.z1) return false;
    const ue_wrap::FVector head{body.X, body.Y, body.Z + 80.f};
    return coop::jack_actors::Clear(head, ue_wrap::FVector{head.X, head.Y, head.Z + kSkyCheckCm});
}

void HostBuy(uint8_t slot, const N::JackShopPayload& in) {
    N::JackShopPayload out{};
    out.op = N::kJackOpResult;
    out.item = in.item;
    out.slot = slot;
    out.seq = in.seq;
    out.result = N::kJackResultOk;
    const ItemDef* d = Def(in.item);
    void* body = BodyOf(slot);
    ue_wrap::FVector at{};
    ue_wrap::FRotator face{};
    const int64_t now = NowMs();
    int32_t pts = 0;
    const int price = d ? PriceOf(in.item) : 0;
    if (!IsJackSkin(SkinOfSlot(slot))) {
        out.result = N::kJackResultNotJack;
    } else if (!d || slot >= coop::players::kMaxPeers) {
        out.result = N::kJackResultNoPrice;
    } else if (!body || !E::TryGetActorLocation(body, at) || !std::isfinite(in.x) || !std::isfinite(in.y) ||
               !std::isfinite(in.z) || std::hypot(std::hypot(at.X - in.x, at.Y - in.y), at.Z - in.z) > kClaimSlackCm) {
        out.result = N::kJackResultTooFar;
    } else if (!Outdoors(at)) {
        out.result = N::kJackResultIndoors;
    } else if (g_hostCoolUntil[slot][in.item] > now) {
        out.result = N::kJackResultCooldown;
        out.amount = static_cast<float>(g_hostCoolUntil[slot][in.item] - now) / 1000.f;
    } else if (coop::hyperion_bots::CountOwned(in.item, slot) > 0) {
        out.result = N::kJackResultDeployed;
    } else if (price <= 0 || !ue_wrap::economy::ReadPoints(&pts)) {
        out.result = N::kJackResultNoPrice;
    } else if (pts < price) {
        out.result = N::kJackResultPoints;
    } else {
        E::TryGetActorRotation(body, face);
        // the feet: the body's place is its capsule's middle
        ue_wrap::FVector feet = at;
        feet.Z -= 90.f;
        ue_wrap::FVector land{};
        float yaw = 0.f;
        if (!coop::moonshot::FindSpot(feet, face.Yaw, &land, &yaw)) {
            out.result = N::kJackResultNoSky;
        } else if (!ue_wrap::economy::AddPoints(-price)) {
            out.result = N::kJackResultNoPrice;
        } else {
            g_hostCoolUntil[slot][in.item] = now + static_cast<int64_t>(d->cooldownS) * 1000;
            out.price = price;
            out.id = coop::hyperion_bots::HostDrop(in.item, slot, land, yaw);
        }
    }
    UE_LOGI("jack_echo_shop: HOST slot %u buys %s (%d points, has %d) -> result %u", static_cast<unsigned>(slot),
            d ? d->name : "?", price, pts, static_cast<unsigned>(out.result));
    if (slot == LocalSlot()) {
        ApplyResult(out);
        return;
    }
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (s && s->connected()) s->SendReliableToSlot(slot, N::ReliableKind::JackShop, &out, sizeof(out));
}

void Buy() {
    if (g_sel == kBossRow) {   // The Boss: answers a ringing call (greyed out otherwise)
        if (coop::jack_calls::Answer()) {
            CloseMenu("answered The Boss", false);   // the ECHO's own open blip plays
        } else {
            Ui(kSndBack);
            const coop::jack_calls::Boss b = coop::jack_calls::GetBoss();
            UE_LOGI("jack_echo_shop: The Boss is greyed out (%s)", b.ringing ? "someone is in voice range" : "no call");
        }
        return;
    }
    if (g_sel < 0 || g_sel >= kItemCount) return;
    const ItemDef& d = kItems[g_sel];
    const int64_t now = NowMs();
    if (g_waitUntil > now) return;   // one order at a time
    if (g_localCoolUntil[d.id] > now) {
        Ui(kSndBack);
        Status(RefusalText(N::kJackResultCooldown), true);
        return;
    }
    if (coop::hyperion_bots::CountOwned(d.id, LocalSlot()) > 0) {
        Ui(kSndBack);
        Status(RefusalText(N::kJackResultDeployed), true);
        return;
    }
    int32_t pts = 0;
    const int price = PriceOf(d.id);
    if (price > 0 && ue_wrap::economy::ReadPoints(&pts) && pts < price) {   // the mirror says no: no round trip
        Ui(kSndNoMoney);
        Status(RefusalText(N::kJackResultPoints), true);
        return;
    }
    void* me = coop::players::Registry::Get().Local();
    if (!me || !R::IsLive(me)) return;
    ue_wrap::FVector p{};
    ue_wrap::FRotator face{};
    E::TryGetActorLocation(me, p);
    E::TryGetActorRotation(me, face);
    if (!Outdoors(p)) {   // the mirror of the host's check: no round trip, nothing spent
        Ui(kSndNoMoney);
        Status(RefusalText(N::kJackResultIndoors), true);
        return;
    }
    Ui(kSndConfirm);
    N::JackShopPayload pl{};
    pl.op = N::kJackOpBuy;
    pl.item = d.id;
    pl.slot = LocalSlot();
    pl.x = p.X; pl.y = p.Y; pl.z = p.Z;
    pl.yaw = face.Yaw;
    pl.seq = ++g_seq;
    g_waitUntil = now + kWaitMs;
    Status("Placing the order with Hyperion...", false);
    if (IsHostHere()) {
        HostBuy(LocalSlot(), pl);
        return;
    }
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (s && s->connected()) s->SendReliable(N::ReliableKind::JackShop, &pl, sizeof(pl));
}

}  // namespace

bool IsJackSkin(const std::string& skin) { return !skin.empty() && coop::skins::HeroFamily(skin) == "handsomejack"; }

std::wstring UiDir() {
    std::lock_guard<std::mutex> lk(g_dirMu);
    return g_uiDir;
}

Hud GetHud() {
    std::lock_guard<std::mutex> lk(g_hudMu);
    return g_hud;
}

void Install(N::Session* s) {
    g_session.store(s, std::memory_order_release);
    coop::hyperion_bots::SetSession(s);
    coop::jack_calls::SetSession(s);
}

bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    // the bots' hold-E radial, for every player (any hero), before the shop's own keys
    if (coop::hyperion_bots::OnKey(msg, wParam, lParam)) return true;
    if (msg != WM_KEYDOWN || !g_isJack.load(std::memory_order_acquire)) return false;
    const bool repeat = (lParam & (1 << 30)) != 0;
    const bool open = g_openFlag.load(std::memory_order_acquire);
    int act = 0;
    if (wParam == kShopKey) act = kActToggle;
    else if (open) {
        switch (wParam) {
        case VK_ESCAPE: act = kActClose; break;
        case VK_UP:     act = kActUp; break;
        case VK_DOWN:   act = kActDown; break;
        case VK_RETURN: act = kActBuy; break;
        default: break;
        }
    }
    if (act == 0) return false;
    if (!coop::input::input_owner::MayTakeKey(static_cast<unsigned>(wParam))) return false;   // the console or chat
    const bool navRepeat = act == kActUp || act == kActDown;
    if (!repeat || navRepeat) {
        std::lock_guard<std::mutex> lk(g_keyMu);
        if (g_keys.size() < 32) g_keys.push_back(act);
    }
    return true;
}

void Tick() {
    const bool jack = IsJackSkin(coop::local_body::LocalSkinName());
    g_isJack.store(jack, std::memory_order_release);
    if (jack != g_wasJack) {   // the hero swap edge (polled, as link_ocarina)
        g_wasJack = jack;
        if (!jack) CloseMenu("hero swapped", false);
        UE_LOGI("jack_echo_shop: the ECHO shop is %s", jack ? "on Q (Handsome Jack)" : "gone");
        if (jack) {
            FindUiDir();
            HV::WorldWarm(kUiSfx);
            HV::WorldWarm("bl2_moonshot");
            HV::WorldWarm("bl2_loader");
        }
    }
    std::vector<int> keys;
    {
        std::lock_guard<std::mutex> lk(g_keyMu);
        keys.swap(g_keys);
    }
    for (int k : keys) {
        if (!jack) break;
        switch (k) {
        case kActToggle: if (g_open) CloseMenu("Q", true); else OpenMenu(); break;
        case kActClose:  CloseMenu("Esc", true); break;
        case kActUp:     if (g_open) { g_sel = (g_sel + kMenuRows - 1) % kMenuRows; Ui(kSndNav); } break;
        case kActDown:   if (g_open) { g_sel = (g_sel + 1) % kMenuRows; Ui(kSndNav); } break;
        case kActBuy:    if (g_open) Buy(); break;
        default: break;
        }
    }
    if (g_open && !coop::players::Registry::Get().Local()) CloseMenu("no body", false);
    if (g_waitUntil != 0 && NowMs() > g_waitUntil) {
        g_waitUntil = 0;
        Ui(kSndBack);
        Status("Hyperion didn't answer. Try again.", true);
    }
    // a left click on Jack's hunter EXP-Loader (any hero; the bots' Tick knows which one is aimed at)
    const bool lmb = !g_open && ui::input_focus::IsOurWindowForeground() && !ui::input_focus::IsOverlayCapturingText() &&
                     (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    static bool s_lmbWas = false;
    if (lmb && !s_lmbWas) coop::hyperion_bots::OnAttackClick();
    s_lmbWas = lmb;
    coop::hyperion_bots::Tick();
    coop::jack_calls::Tick();
    PublishHud();
}

void OnDisconnect() {
    CloseMenu("disconnect", false);
    g_waitUntil = 0;
    for (auto& row : g_hostCoolUntil)
        for (int64_t& t : row) t = 0;
    coop::hyperion_bots::OnDisconnect();
    coop::jack_calls::OnDisconnect();
}

void OnReliable(const N::JackShopPayload& p, int senderSlot) {
    if (senderSlot < 0 || senderSlot >= coop::players::kMaxPeers) return;
    N::Session* s = g_session.load(std::memory_order_acquire);
    const bool host = s && s->role() == N::Role::Host;
    switch (p.op) {
    case N::kJackOpBuy:
        if (host) HostBuy(static_cast<uint8_t>(senderSlot), p);
        break;
    case N::kJackOpResult:
        if (!host) ApplyResult(p);
        break;
    case N::kJackOpCommand:
    case N::kJackOpHit:   // a hit on the hunter EXP-Loader (jack_calls' missed call)
    case N::kJackOpBoxHeld:   // a client's pack holds the folded CL4P unit's cube
        if (host) coop::hyperion_bots::OnCommand(p, senderSlot);
        break;
    case N::kJackOpCallRing:
    case N::kJackOpCallReply:
    case N::kJackOpCallLine:
    case N::kJackOpCallLoader:
    case N::kJackOpCallRingFx:
    case N::kJackOpCallState:
        coop::jack_calls::OnReliable(p, senderSlot);   // Real Jack calls Tim (it sorts host / client itself)
        break;
    case N::kJackOpDrop:
    case N::kJackOpPose:
    case N::kJackOpLine:
    case N::kJackOpEnd:
        if (!host) coop::hyperion_bots::OnWire(p);
        break;
    case N::kJackOpSanity:   // the host's sanity change for this player (hyperion_bots: a BAD order, a Loader out)
        if (!host) coop::hyperion_bots::OnSanity(p);
        break;
    default:
        break;
    }
}

void QueueConnectBroadcastForSlot(int slot) { coop::hyperion_bots::QueueConnectBroadcastForSlot(slot); }

}  // namespace coop::jack_echo_shop
