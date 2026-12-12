// coop/player/jack_calls.h -- "Real Jack calls Tim" (Kam 12-12, Update 7). The player in a Handsome Jack skin is
// Timothy, Jack's body double; the REAL Jack calls him over the ECHO.
//
//   RINGING   The ECHO ring tone (BL2's beacon call, every 2 s, mod effects group) on Tim's body for up to 30 s: his own
//             ears unplaced, the others 3D at his body within 15 m (JackShop CallRingFx). From 4 s in, a JT_RING line of
//             Jack's every ~8 s (any of the 12, never the same twice running): Tim's ears alone (2D, the hero lines group). A ring starts only while Tim is ALONE: no
//             other player within the voice range (the voice.distance_cm row, 48 m by default); someone walking up
//             mid-ring does not stop it.
//   SOUNDS    echo_fx (tools\make_call_fx.py), all mod effects group, Tim's ears: pickup (ECHO pickup + static burst),
//             a quiet ECHO static bed ~24 dB under Jack for the whole line, a dial-in blip before a Jack row that cuts in
//             after Tim's, hang-up (static cut + close blip), and a disconnect tone when the ring times out.
//   ANSWER    The ECHO menu (Q, jack_echo_shop) has "The Boss": greyed out unless a call rings AND no other player is in
//             voice range (Kam: "Tim can only answer when out of Voice range from other players 48m"). Answered: the
//             pickup, the scene (JT_FIRST the first time in a save, else the next of JT_CALL_1..10, cycling per save),
//             the hang-up. Jack's rows: Tim's ears alone. Tim's rows (TIM): from Tim's body, 3D, so anyone near hears
//             his side (hero_voice ChatPlay; his own machine unplaced). After a hunter Loader, the call leads with a
//             JT_LOADER_DEAD / JT_LOADER_WIN row.
//   MISSED    30 s with no answer: the disconnect tone, JT_MISSED (Jack, Tim's ears), then hyperion_bots' hunter EXP-Loader (host-owned, every
//             peer sees it) comes for him. It dies first: DEAD. It blows up on him: WIN, and JT_LOADER_WIN about 3 s later.
//   SCHEDULE  (Kam 12-12 "back to normal", yamcha_visit's window roll) JT_FIRST on game day 10 at its hour (any later
//             day when the save is past it), tried all that day while Tim is not alone. Then JT_CALL_1..10 in order, one
//             per 7-day window from day 11: one roll a day, the chance rising (day+1)/7, certain on the window's last
//             day; the call rings at its own hour (kCallHour, from its lines), tried for two hours while Tim is not
//             alone. A missed call spends its window (or JT_FIRST's day). Never during a story event or sleep.
//   RANT      Tim's peer alone (no wire, no answer), only once JT_FIRST has played (the host's CallState): one game day
//             in ~3 (30%, never two days running) at a random hour, while Tim is alone and no call rings or runs -- the
//             pickup, Jack's rant over the line bed (2D, Tim's ears), the hang-up. Never during a story event or sleep;
//             a ring meanwhile gets "busy" and is tried again.
//   TEST      VOTVCOOP_JACKCALL_TEST=1 on the HOST, read only by builds with VOTVCOOP_DEV_SSJ_BUTTON (test builds):
//             15 s after a Jack skin is picked, every call in order (FIRST, CALL_1..10, again), 20 s after each one ends;
//             a missed one sends the Loader and the next waits for it to end (then it leads with DEAD / WIN, and the
//             missed call rings again). No alone rule at the ring; the answer keeps the voice-range rule. A rant
//             every ~60 s between the calls (Tim's peer knows from the test ring's flag), no alone rule either.
//
// The HOST owns the schedule and the progress (story_once, per save) for every Jack player (per slot) and the Loader;
// Tim's own peer rings, answers and plays (JackShop Call* ops, protocol 2924; CallRingFx 2925). Game thread.

#pragma once

#include <cstdint>

namespace coop::net { class Session; struct JackShopPayload; }

namespace coop::jack_calls {

void SetSession(coop::net::Session* s);
void Tick();            // every frame (jack_echo_shop::Tick)
void OnDisconnect();    // the session ended: every call and schedule dropped
// A JackShop Call* op off the wire (jack_echo_shop::OnReliable).
void OnReliable(const coop::net::JackShopPayload& p, int senderSlot);
// HOST: slot `target`'s hunter Loader ended (hyperion_bots), `lead` kJackCallLead*.
void HostLoaderEnded(uint8_t target, uint8_t lead);
// HOST: some Tim's call rings or is in progress (Kam 12-12: other Hyperion lines wait, never talk over the Boss).
bool HostCallBusy();
// Any peer (Kam 12-12 "if Jack is talking it takes Priority"): some Tim's call rings or runs -- the host's own view, a
// client's from the host's CallState (or its own call). hero_chatter, story_reactions, hyperion_bots, goku_kit's SS
// lines and the visits (vegeta_drop, PK, teto_visit, yamcha_visit) wait while it is true; Cell and Buu do not. Game thread.
bool CallBusy();

// The Boss in the ECHO menu (this peer's own Jack).
struct Boss {
    bool ringing = false;   // a call rings now
    bool canAnswer = false; // ringing and nobody within the voice range
    bool inCall = false;    // on the line
    int  rangeM = 48;       // the voice range, m
};
Boss GetBoss();
bool Answer();          // The Boss picked: true when the call was taken

}  // namespace coop::jack_calls
