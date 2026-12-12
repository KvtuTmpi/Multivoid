// coop/player/jack_echo_shop.h -- Handsome Jack's ECHO shop (Kam 12-11: "I like the Q shop"). While the worn skin is a
// Handsome Jack (skin_registry's HeroFamily "handsomejack"), Q opens a BL2 ECHO-style menu in Hyperion yellow
// (ui/jack_echo_hud) with its sounds (bl2_echo.step<N>.wav: open, close, navigate, confirm, back, the vending buy and
// no-money sounds), and the arrow keys and Enter pick and buy, paid with VotV's points:
//
//   CL4P unit         60% of the game's own Omega Kerfur price (list_store), a constant when the row is not found
//   Hyperion Loader   a set price; patrols the base, no guns
//
// Each item has a short cooldown per buyer, and one of each may be out per buyer. The buy is the HOST's: a client's
// Buy goes to the host, which checks the skin, the place, the cooldown, the points and an open-sky landing spot, then
// spends the points (economy::AddPoints, which the balance lane carries to everyone) and starts the Moonshot drop
// (coop/world/hyperion_bots). No consumables are sold.
//
// Q is Link's ocarina key too; a skin is one hero at a time, so each key handler answers only for its own hero.

#pragma once

#include <cstdint>
#include <string>

namespace coop::net { class Session; struct JackShopPayload; }

namespace coop::jack_echo_shop {

bool IsJackSkin(const std::string& skin);   // skins::HeroFamily(skin) == "handsomejack". Any thread.

void Install(coop::net::Session* s);   // the session (event_lanes::Install)
void Tick();                           // every frame (interactable_ticks): the menu, the host's buys, the bots
void OnDisconnect();                   // the menu closed, the bots and pods gone

// The window thread's key hook (imgui_overlay), as link_ocarina::OnKey: true swallows the key.
bool OnKey(unsigned msg, uintptr_t wParam, intptr_t lParam);

// A JackShop message off the wire (event_dispatch_signal).
void OnReliable(const coop::net::JackShopPayload& p, int senderSlot);

// The joiner's replay (connect_replay): the pods and bots in progress.
void QueueConnectBroadcastForSlot(int slot);

// The menu for ui/jack_echo_hud (render thread; a copy under a lock).
struct HudItem {
    int   item = 0;            // kJackItem*
    char  name[32] = {};
    char  blurb[96] = {};
    int   price = 0;           // points; 0: not priced yet
    float cooldownS = 0.f;     // seconds left, 0: ready
    bool  out = false;         // one is already out
    // "The Boss" (Kam 12-12, coop/player/jack_calls): the real Jack's ECHO call, greyed out unless he is calling and
    // nobody is within the voice range. Not a buy: Enter answers.
    bool  boss = false;
    bool  enabled = true;      // false: greyed out, Enter does nothing
    uint8_t bossState = 0;     // 0 no call, 1 ringing (answerable), 2 ringing but someone is in voice range, 3 on the line
    int   rangeM = 48;         // the voice range, m
};
struct Hud {
    bool    open = false;
    int     sel = 0;
    int     count = 0;
    HudItem items[3];          // the two Moonshot items, then The Boss
    int     points = 0;
    bool    pointsKnown = false;
    char    status[128] = {};  // the last answer ("Delivery inbound!", "Not enough points")
    float   statusS = 0.f;     // seconds it has left on screen
    bool    statusBad = false;
    bool    waiting = false;   // a buy is with the host
};
Hud GetHud();
std::wstring UiDir();   // LogicMods\...\jack_echo\ (the pictures), empty when not found

}  // namespace coop::jack_echo_shop
