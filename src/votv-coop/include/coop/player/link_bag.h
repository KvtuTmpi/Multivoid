// coop/player/link_bag.h -- Link's bottomless bag (Kam 12-11: "infinite carry weight ... while playing Link").
//
// VotV has no carry weight: what limits the bag is its volume (inventoryComponent_C.maxVolume), and the game ships the
// switch that lifts it, setInfiniteVolume(bool) (isVolumeOverflow then answers false). While the local player wears a
// Link skin it is on for their own inventoryComponent_player, again on every new pawn; on a hero swap it goes off and
// dropOverflowing runs at once, so what no longer fits falls at the player's feet. Each peer's bag is its own (the
// host never judges a player's bag), so nothing crosses the wire. Game thread.
#pragma once

namespace coop::link_bag {

void Tick(bool isLink);   // link_ocarina's Tick, every frame

}  // namespace coop::link_bag
