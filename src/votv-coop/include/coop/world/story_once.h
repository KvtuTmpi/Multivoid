#pragma once
// Per-save "said once" memory for story events (Kam 12-11: a visitor's first-time big talk and his Goku talk play on
// the first visit only, never again in that save). Host only. <mod data dir>/story_once.txt, one
// "<save slot, UTF-8>\t<key>" line per thing already said. A New Game with no slot yet is kept in memory only.
namespace coop::story_once {
bool Done(const char* key);   // already said in this save
void Mark(const char* key);   // remember it for this save (on disk once the save has a slot)
}  // namespace coop::story_once
