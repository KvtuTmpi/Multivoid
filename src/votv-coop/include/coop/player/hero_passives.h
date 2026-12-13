// coop/player/hero_passives.h -- each hero's passive and debuff (Kam 12-10: "Give everyone passives and debuffs").
//
// The bonuses Goku and Miku keep already live in their quirks (goku_quirks: the punch and Super Saiyan;
// miku_quirks: Super Sprint). What this module adds, with the host's `net.hero_passives` rule on (on by default):
//  - Goku: hunger drains 2x. mainPlayer_C's foodDraining multiplies the game's hunger tick; hunger_share owns that
//    value and multiplies its own rate by FoodFactor(), so the two never write over each other.
//  - Miku: she hums at random, every 2-6 minutes while she is not running (her song) or asleep. The hum is a hero
//    voice cue (hero_voice Event::Hum), so every player near her body hears it, and on the host (or alone) it is
//    also a noise at her body that creatures hear (AActor::MakeNoise and UAISense_Hearing::ReportNoiseEvent), at a
//    footstep's loudness. A client's hum reaches the host as its cue (OnPeerHum).
//  - Handsome Jack: +35% points for every sale (the drone's sell trip, a baocoin he collected), applied on the host
//    (or alone) where lib_C::addPoints credits the sale, so balance_sync carries it to everyone. His debuff: while no
//    other player is within 15 m his sanity drains 2x, found on mainPlayer_C by name at runtime (a sanity drain
//    multiplier if the class has one, else each fall of the sanity value doubled), and never while the world's
//    sanity rule is off.
// The drain writes are local, each machine on its own pawn, never saved (no save_ field is touched), and only while
// the value there is the game's or this module's own last write, so an effect that drives it wins until it lets go.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
}  // namespace coop::net

namespace coop::hero_passives {

// The local player's hunger multiplier from their hero (2 for Goku with the rule on, else 1). Game thread.
float FoodFactor();

// The host's `net.hero_passives` rule (on by default): the heroes' debuffs (here, goku_kit's Kamehameha hunger,
// miku_quirks' sleepy powers, hyperion_bots' sanity changes) follow it.
bool RuleOn();

// The local player's sanity moved by `delta` (Kam 12-12 "3 debuffs": a CL4P unit's BAD order costs its giver 0.10, a
// Loader out on the map gives every player 0.01 per 10 s). VotV keeps it on mainGamemode_C.obj_tickerInsanity
// (ticker_lightSanity_C.sanity, 0..1, 1 sane), each machine its own: the host decides and the owner applies it
// (hyperion_bots' JackShop kJackOpSanity). Clamped 0..1. False when the ticker does not resolve. Game thread.
bool AddSanity(float delta);
// The local player's sanity now (0..1, 1 sane); false when the ticker does not resolve. Game thread.
bool ReadSanity(float& out);

// Every pump tick, each peer (throttled inside). Game thread.
void Tick(coop::net::Session* session);

// The session ended: the local drains are the game's again.
void OnDisconnect();

// HOST: a press that may send the drone off (0 = the host's own). It is only a wish: the seller is recorded when a
// trip really starts (the drone's beginFly runs, or the drone goes from parked to flying) within a few seconds of it.
void NoteDronePress(uint8_t slot);

// HOST: while alive, a baocoin's credit is the collecting slot's (a client's collect re-run on the host).
struct CoinSellerScope {
    explicit CoinSellerScope(uint8_t slot);
    ~CoinSellerScope();
    CoinSellerScope(const CoinSellerScope&) = delete;
    CoinSellerScope& operator=(const CoinSellerScope&) = delete;
};

// HOST: another player's hum cue arrived (hero_voice::IsHumCue): the creatures hear it at that player's body.
// Game thread.
void OnPeerHum(uint8_t slot);

}  // namespace coop::hero_passives
