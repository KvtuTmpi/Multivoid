// coop/interactables/radio_link_sync.h -- the song a player puts on a music radio plays on that radio for everyone
// (RadioLink).
//
// The game's music radio (prop_radio_internet_C) opens a track through its own openLink, and nothing of that crossed:
// each player's radio played its own pick. The host is the radio's authority. A post watch on openLink takes the track
// a radio was just asked for -- a file of the radio folder by its name alone (coop/interactables/radio_songs puts the
// pack's songs there on every peer); a web address never crosses. On the host it goes to every peer stamped with that
// radio's next sequence number; on a client it is a request to the host, which opens it on its own radio and sends
// every peer what it took (or sends the asker its own radio back when it could not). A client plays only the host's
// messages, and only one newer than the last it took for that radio, so two picks at once end on the host's order.
// The host alone picks a radio's next track: its every `fin` (a song's end or the skip button) is cancelled and the
// host picks from the pack's songs itself, by the radio's play mode (next, random, shuffle or repeat), since the
// game's own pick can be a file the others lack; a client's `fin` waits for the host's pick, and its skip button asks
// the host. The interface's play and stop buttons cross the same way, as a resume and a pause, at most one per radio
// in 250 ms (a press too soon goes back to the last word on that radio). The host sends a joiner every radio's state:
// a track and position (paused where the host's is), or 'none' for a radio it has idle, so a track the joiner's save
// opened stops; the joiner's radio seeks to where the host's is by the time it plays. A walkie talkie (this class
// under the prop name "walkie") is never watched, sent or played to. `radio_links=0` in multivoid.ini turns the lane
// off on that peer.

#pragma once

#include <cstdint>

namespace coop::net {
class Session;
struct RadioLinkPayload;
}  // namespace coop::net

namespace coop::radio_link_sync {

// Session up: the watches, once.
void Install(coop::net::Session* session);

// The tracks that wait for their radio, and the catch-up seeks. Game thread.
void Tick();

// RadioLink from the wire (router: event_dispatch_signal.cpp): on the host a client's request, on a client the
// host's stamped track.
void OnLink(const coop::net::RadioLinkPayload& p, uint8_t senderSlot);

// HOST: each radio's track and position (paused, or 'none' when idle), to a joiner.
void QueueConnectBroadcastForSlot(int slot);

void OnDisconnect();

}  // namespace coop::radio_link_sync
