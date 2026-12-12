// coop/player/link_ocarina_host.h -- the host's half of Link's ocarina (Kam 12-11): it judges a played song (the
// player's skin on the host's table is a Link, the claimed place is where the host sees the body, the song's cooldown
// is over) and runs its effect through the writers that already replicate:
//   Sun's Song       night -> 07:00, day -> 20:00, always forward (dev set_clock; time_sync carries it)
//   Song of Storms   starts rain or a thunderstorm (force_weather::StartStorm; the weather lane carries it), 10 min world-wide cooldown
//   Epona's Song     the nearest ATV nobody rides is set down beside the player (the game's teleportVehicle; atv_sync)
//   Zelda's Lullaby  the closed door the player looks at opens, its locks bypassed (doorOpen; the door lane)
//   Saria's Song     nothing here: its Lost Woods burst is the Link's cue
//   Song of Healing  +50 health to every player within 10 m, each on its own save (the Heal op)
//   Song of Time     the props within 15 m back to where they were 30 s ago (link_time_rewind)
// Then it answers every peer with SongResult. Game thread, host (or a game with no session).
#pragma once

#include <cstdint>

namespace coop::net { class Session; struct LinkOcarinaPayload; }

namespace coop::link_ocarina_host {

void SetSession(coop::net::Session* s);   // link_ocarina::Install
void OnSongRequest(uint8_t slot, const coop::net::LinkOcarinaPayload& in);

// Song of Healing on this peer's own player: health + amount, capped at its max. Game thread.
void ApplyHealLocally(float amount);

void OnDisconnect();   // the cooldowns start over

}  // namespace coop::link_ocarina_host
