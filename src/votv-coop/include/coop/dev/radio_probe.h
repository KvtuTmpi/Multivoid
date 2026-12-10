// coop/dev/radio_probe.h -- READ-ONLY, env-gated (VOTVCOOP_RADIO_PROBE=1): logs the game's own radio items once a
// world is up, for the hand-held radio's item layer (Kam 12-10): every list_store and list_props row that mentions a
// radio, with each column the probe can read, and the functions and components of each prop_radio* class. Changes
// nothing. Game thread.
#pragma once
namespace coop::dev::radio_probe {
void Tick();
}
