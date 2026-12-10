// coop/items/radio_item.h -- the hand-held radio as a game item (Kam 12-10): a "walkie" row in the shop's Electronics
// tab and a "walkie" row in the props table, added once per process on every peer, so the shop sells it, the drone
// delivers it, the save keeps it and every peer draws it, all through the game's own code. The item is the game's own
// internet radio class carrying the prop name "walkie"; IsWalkie tells it from a music radio. Game thread.
#pragma once

namespace coop::radio_item {

void Tick();                  // adds the rows once the tables and the name and text libraries are up
bool RowsAdded();             // both rows are in
bool IsWalkie(void* actor);   // a live prop named "walkie"

}  // namespace coop::radio_item
