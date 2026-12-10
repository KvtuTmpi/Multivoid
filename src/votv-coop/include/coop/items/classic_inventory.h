// coop/items/classic_inventory.h -- the classic inventory list's model: what the local player carries and what the
// open container holds, read on the game thread while the game's inventory screen is open and published for the
// list drawn over that screen (ui/classic_inventory), and the list's two moves, run on the game thread through the
// screen's own drag verbs so the container seats judge them as they judge the mouse. A local preference
// (ui.classic_inventory, default off); nothing crosses the wire.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace coop::classic_inventory {

enum class Side : uint8_t { Bag, Box };

// Why the last move did nothing, or None.
enum class Status : uint8_t { None, NoContainer, Busy, Wait, Changed, Unavailable, TooMany, NotMovedYet, TakeFailed };

struct Row {
    int32_t     index = -1;        // the entry's place in its inventory's array
    uint64_t    hash = 0;          // the record's hash when read
    std::string name;              // UTF-8
    uint8_t     amount = 1;
    float       volume = 0.f;      // the whole entry's
    bool        volumeKnown = false;
};

struct Totals {
    float used = 0.f;
    float max = 0.f;
    bool  known = false;
};

struct Snapshot {
    std::vector<Row> bag;
    std::vector<Row> box;
    bool   hasBox = false;
    bool   bagReadable = false;
    bool   boxReadable = false;
    Totals bagVolume;
    Totals boxVolume;
    Status status = Status::None;
};

// Follow the ui.classic_inventory row. Once, at boot.
void SubscribeRow();

// The preference. Any thread.
bool Enabled();

// Whether the list is to be drawn: the preference is on and the game's inventory screen was open at the last poll.
// Also keeps the poll going while the preference is on. Any thread; atomics and a posted task only.
bool Shown();

// Copy the published rows when they are newer than `serial`. Any thread.
bool CopySnapshotIfNewer(uint32_t& serial, Snapshot& out);

// Move the entry at `index` of `from` to the other side, if it is still the record `hash` named. Any thread: the
// move runs on the game thread, and is dropped when it could not run within a second of the click.
void RequestMove(Side from, int32_t index, uint64_t hash);

}  // namespace coop::classic_inventory
