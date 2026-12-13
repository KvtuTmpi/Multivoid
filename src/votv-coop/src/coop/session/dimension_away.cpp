// coop/session/dimension_away.cpp -- see coop/session/dimension_away.h.

#include "coop/session/dimension_away.h"

#include "coop/items/player_inventory_sync.h"  // WriteLiveProfileToSave: the save object the next level is built from
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/local_streams.h"  // PublishAwayPose: the heartbeat
#include "coop/player/players_registry.h"
#include "coop/props/prop_snapshot.h"  // CancelForSlot: no snapshot drains into a slot that left its world
#include "coop/session/net_pump.h"     // ForceReAnnounce, OweStartPoint
#include "coop/session/world_load_episode.h"  // RaiseReconcileForReload: the teardown's destroy seam stays quiet

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/engine_save.h"  // LoadLevelViaLib: the death return
#include "ue_wrap/engine/world_identity.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <string>

namespace coop::dimension_away {
namespace {

namespace WI = ue_wrap::world_identity;
using Clock = std::chrono::steady_clock;

constexpr int kSlots = static_cast<int>(coop::players::kMaxPeers);

// A travel that has not changed the world by this long after its decision never happened (lib_C::loadLevel refused
// it, or a watch cancelled it): the state goes back.
constexpr auto kTravelNeverHappened = std::chrono::seconds(15);
// The heartbeat's refresh: the pose sample is sticky on the send side, so this only re-asserts it.
constexpr auto kHeartbeatEvery = std::chrono::seconds(1);

std::atomic<uint8_t> g_state{static_cast<uint8_t>(State::Home)};

// Client, game thread.
std::wstring g_homeLevel;
std::wstring g_awayLevel;
Clock::time_point g_edgeAt{};
uint32_t g_edgeGen = 0;           // world_identity's generation at the last away or return decision
bool g_forcedReturn = false;      // the return is a travel that never happened: no world change to wait for
bool g_startPointOwed = false;    // a death return lands at the start point
bool g_resyncPending = false;     // between the return's announce and the host's snapshot complete
Clock::time_point g_awaySince{};
Clock::time_point g_nextHeartbeat{};
coop::net::Session* g_session = nullptr;
uint64_t g_droppedWhileAway = 0;

// Every peer, game thread.
std::array<bool, coop::players::kMaxPeers> g_peerAway{};
// Host: the gate of this slot was closed for an away, re-opened only by its announce.
std::array<bool, coop::players::kMaxPeers> g_hostClosed{};
// Host: set by a return's announce, cleared by the slot's first pose without the away bit; away bits in between are
// the heartbeat the announce overtook (a timer was not enough: the client's sticky sample can carry the bit for
// seconds after its return).
std::array<bool, coop::players::kMaxPeers> g_returnLatch{};

State Load() { return static_cast<State>(g_state.load(std::memory_order_acquire)); }
void Store(State s) { g_state.store(static_cast<uint8_t>(s), std::memory_order_release); }

// "/Game/Maps/untitled_1" and "untitled_1.untitled_1" both name untitled_1.
std::wstring ShortName(const std::wstring& level) {
    std::wstring s = level;
    const size_t slash = s.find_last_of(L"/\\");
    if (slash != std::wstring::npos) s = s.substr(slash + 1);
    const size_t dot = s.find(L'.');
    if (dot != std::wstring::npos) s = s.substr(0, dot);
    return s;
}

bool SameLevel(const std::wstring& a, const std::wstring& b) {
    const std::wstring x = ShortName(a), y = ShortName(b);
    if (x.empty() || x.size() != y.size()) return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (std::towlower(x[i]) != std::towlower(y[i])) return false;
    return true;
}

bool AtHomeWorld() {
    return !g_homeLevel.empty() && WI::CurrentWorldKind() == WI::WorldKind::Gameplay &&
           SameLevel(WI::CurrentWorldName(), g_homeLevel);
}

void RecordHome(const char* when) {
    if (WI::CurrentWorldKind() != WI::WorldKind::Gameplay) return;
    const std::wstring name = ShortName(WI::CurrentWorldName());
    if (name.empty() || SameLevel(name, g_homeLevel)) return;
    UE_LOGI("dimension_away: home map is \"%ls\" (%s)", name.c_str(), when);
    g_homeLevel = name;
}

long long SecondsSince(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - t).count();
}

// The engine half of an away or a return, posted out of the VM: it runs before the travel (OpenLevel loads the map
// on a later engine tick).
void PostPrepare(bool away) {
    ue_wrap::game_thread::Post([away] {
        if (Load() == State::Home) return;  // the session ended in between
        if (away) {
            // The old world's teardown fires the destroy seam and the drop intent; the closed gate drops their sends,
            // and the reconcile window keeps them from being raised at all.
            coop::world_load_episode::RaiseReconcileForReload();
            if (g_session) coop::local_streams::PublishAwayPose(*g_session);
        }
        coop::player_inventory_sync::WriteLiveProfileToSave(away ? "dimension travel" : "travel home");
    });
}

void BeginAway(coop::net::Session& session, const std::wstring& level) {
    const State was = Load();
    g_session = &session;
    g_awayLevel = ShortName(level);
    g_edgeAt = Clock::now();
    g_edgeGen = WI::Generation();
    g_forcedReturn = false;
    Store(State::Away);
    if (was == State::Home) {
        // The gate first, synchronously: an atomic store, safe inside the VM, so nothing the old world's teardown
        // sends on this frame reaches the host.
        session.MarkSlotWorldReady(0, false);
        g_awaySince = g_edgeAt;
        g_droppedWhileAway = 0;
        g_nextHeartbeat = Clock::time_point{};
        UE_LOGI("dimension_away: AWAY START -- travelling to \"%ls\" (home \"%ls\"); the session stays, world sync "
                "to and from the host is paused until the return", g_awayLevel.c_str(), g_homeLevel.c_str());
    } else {
        UE_LOGI("dimension_away: still away -- travelling on to \"%ls\"%s", g_awayLevel.c_str(),
                was == State::Returning ? " (the return was not completed)" : "");
    }
    PostPrepare(/*away*/ true);
}

void BeginReturn(const char* why) {
    g_edgeAt = Clock::now();
    g_edgeGen = WI::Generation();
    Store(State::Returning);
    UE_LOGI("dimension_away: RETURN -- travelling home to \"%ls\" from \"%ls\" (%s); the re-announce resyncs this "
            "world like a late join", g_homeLevel.c_str(), g_awayLevel.c_str(), why);
}

}  // namespace

void OnClientTravel(coop::net::Session& session, const std::wstring& level) {
    if (!session.running() || session.role() != coop::net::Role::Client) return;
    if (g_homeLevel.empty()) {
        UE_LOGW("dimension_away: a travel to \"%ls\" before this client recorded its home map (not announced yet) "
                "-- not handled; the session will end on arrival", level.c_str());
        return;
    }
    const State st = Load();
    if (SameLevel(level, g_homeLevel)) {
        if (st == State::Home) {
            UE_LOGI("dimension_away: a travel to the home map \"%ls\" while home (a reload) -- the world-change "
                    "re-announce covers it", g_homeLevel.c_str());
            return;
        }
        g_forcedReturn = false;
        BeginReturn("the game's own way back");
        PostPrepare(/*away*/ false);
        return;
    }
    BeginAway(session, level);
}

State Current() { return Load(); }
bool IsAway() { return Load() != State::Home; }
bool InDimension() {
    if (Load() != State::Away) return false;
    // An arrival home by a route that named no home map stays Away until the next pump Tick, and the home world's
    // own spawners can run before it: on the game thread the world itself answers, so the client-only refusals
    // are back the moment the home map is the world. Off the game thread the state alone answers.
    if (!ue_wrap::game_thread::IsGameThread()) return true;
    return !AtHomeWorld();
}

bool StandDown() {
    switch (Load()) {
    case State::Home: return false;
    case State::Away: return true;
    case State::Returning: return !AtHomeWorld();
    }
    return false;
}

const std::wstring& HomeLevel() { return g_homeLevel; }

void Tick(coop::net::Session& session) {
    if (session.role() != coop::net::Role::Client) return;
    g_session = &session;
    const State st = Load();
    if (st == State::Home) {
        if (g_homeLevel.empty() && coop::net_pump::HasAnnouncedWorldReady()) RecordHome("after the announce");
        return;
    }
    const auto now = Clock::now();
    // The heartbeat: the last home pose with the away bit, re-asserted.
    if (now >= g_nextHeartbeat) {
        g_nextHeartbeat = now + kHeartbeatEvery;
        coop::local_streams::PublishAwayPose(session);
    }
    const bool worldMoved = WI::Generation() != g_edgeGen;
    if (st == State::Away) {
        if (!worldMoved && now - g_edgeAt > kTravelNeverHappened) {
            // Still the world the travel was decided in: it never ran. Home again, and the host is told so through
            // the same announce a return uses (its gate to this slot may be closed already).
            UE_LOGW("dimension_away: the travel to \"%ls\" never happened (still in the home world after %lld s) "
                    "-- back home, re-announcing", g_awayLevel.c_str(),
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - g_edgeAt).count()));
            g_forcedReturn = true;
            BeginReturn("the travel never happened");
            g_edgeGen = WI::Generation();
            coop::net_pump::ForceReAnnounce("a dimension travel that never happened");
            return;
        }
        // An arrival home that passed no loadLevel naming the home map (a level script's own `open`): the return
        // starts here, without the profile write the decision would have made.
        if (worldMoved && AtHomeWorld()) {
            UE_LOGW("dimension_away: arrived in the home map \"%ls\" without a loadLevel naming it -- the return "
                    "starts now (the save object was not refreshed before the travel)", g_homeLevel.c_str());
            BeginReturn("arrived home by another route");
            g_edgeGen = 0;  // the arrival is the world change
        }
        return;
    }
    // Returning.
    if (!g_forcedReturn && !worldMoved && now - g_edgeAt > kTravelNeverHappened && !AtHomeWorld()) {
        UE_LOGW("dimension_away: the travel home never happened (still in \"%ls\" after %lld s) -- away again",
                g_awayLevel.c_str(),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - g_edgeAt).count()));
        Store(State::Away);
        g_edgeAt = now;
        g_edgeGen = WI::Generation();
        g_startPointOwed = false;
    }
}

void OnReAnnounced(coop::net::Session& session) {
    const State st = Load();
    if (st == State::Home) {
        RecordHome("at the announce");
        return;
    }
    if (st == State::Away) {
        // Not reachable through the announce's own gate (it stands down while away); said rather than acted on.
        UE_LOGW("dimension_away: a world-ready announce while away in \"%ls\" -- ignored", g_awayLevel.c_str());
        return;
    }
    session.MarkSlotWorldReady(0, true);
    Store(State::Home);
    // The heartbeat's away bit stops now, not when local_streams::Tick resumes (it waits for the home world's load
    // tail, seconds later): the sticky sample would otherwise keep re-sending it and the host would close the gate
    // to this slot again.
    coop::local_streams::ClearAwayPose(session);
    RecordHome("at the return");
    g_resyncPending = true;
    UE_LOGI("dimension_away: AWAY END -- back in \"%ls\" after %lld s in \"%ls\"; ClientWorldReady re-announced, "
            "world sync resumes and the host's connect replay resyncs this world (%llu host message(s) dropped "
            "while away)", g_homeLevel.c_str(), SecondsSince(g_awaySince), g_awayLevel.c_str(),
            static_cast<unsigned long long>(g_droppedWhileAway));
    if (g_startPointOwed) {
        g_startPointOwed = false;
        coop::net_pump::OweStartPoint();
    }
}

void OnSnapshotComplete() {
    if (!g_resyncPending) return;
    g_resyncPending = false;
    UE_LOGI("dimension_away: RESYNC DONE -- the host's snapshot bracket completed after the return from \"%ls\"",
            g_awayLevel.c_str());
}

bool SendHomeAfterDeath() {
    if (Load() != State::Away || g_homeLevel.empty()) return false;
    g_startPointOwed = true;
    UE_LOGI("dimension_away: died in \"%ls\" and revived there -- sending the player home to \"%ls\"",
            g_awayLevel.c_str(), g_homeLevel.c_str());
    ue_wrap::game_thread::Post([] {
        if (Load() != State::Away) return;
        void* const pawn = coop::players::Registry::Get().Local();
        // Through the game's own travel author, so the coop seam on it starts the return like any other.
        if (!ue_wrap::engine::LoadLevelViaLib(g_homeLevel, pawn)) {
            g_startPointOwed = false;
            UE_LOGE("dimension_away: the trip home after the death did NOT dispatch -- the player stays in \"%ls\" "
                    "(alive) and can leave by the dimension's own way out", g_awayLevel.c_str());
        }
    });
    return true;
}

void NoteDroppedWhileAway() { ++g_droppedWhileAway; }

void NotePeerPose(coop::net::Session& session, int slot, const coop::net::PoseSnapshot& pose) {
    if (slot < 0 || slot >= kSlots) return;
    const bool away = (pose.stateBits & coop::net::kStateBitAway) != 0;
    const bool isHost = session.role() == coop::net::Role::Host;
    if (isHost && g_returnLatch[slot]) {
        // After a return's announce, away bits are the heartbeat the announce overtook until the slot's first home
        // pose arrives; only a later away bit is a new trip.
        if (away) return;
        g_returnLatch[slot] = false;
    }
    if (away == g_peerAway[slot]) return;
    g_peerAway[slot] = away;
    if (!away) {
        UE_LOGI("dimension_away: slot %d's pose is home again%s", slot,
                isHost && g_hostClosed[slot] ? " -- its world sync resumes at its announce" : "");
        return;
    }
    UE_LOGI("dimension_away: slot %d went to another dimension -- its body is hidden and its plate marked", slot);
    if (isHost && slot >= 1 && !g_hostClosed[slot]) {
        g_hostClosed[slot] = true;
        session.MarkSlotWorldReady(slot, false);
        session.RevokeRelayEligible(slot);
        coop::prop_snapshot::CancelForSlot(slot);
        UE_LOGI("dimension_away: host -- world sync to slot %d PAUSED (world-ready gate and relay closed, snapshot "
                "cancelled); its connection stays and nothing times it out", slot);
    }
}

bool PeerAway(int slot) { return slot >= 0 && slot < kSlots && g_peerAway[slot]; }

bool HostTakeReturn(int slot) {
    if (slot < 1 || slot >= kSlots || !g_hostClosed[slot]) return false;
    g_hostClosed[slot] = false;
    g_peerAway[slot] = false;
    g_returnLatch[slot] = true;
    return true;
}

void OnPeerGone(int slot) {
    if (slot < 0 || slot >= kSlots) return;
    g_peerAway[slot] = false;
    g_hostClosed[slot] = false;
    g_returnLatch[slot] = false;
}

void OnSessionStart() {
    OnSessionEnd();
    g_homeLevel.clear();
}

void OnSessionEnd() {
    if (Load() != State::Home)
        UE_LOGI("dimension_away: the session ended while away in \"%ls\" -- a normal leave", g_awayLevel.c_str());
    Store(State::Home);
    g_awayLevel.clear();
    g_forcedReturn = false;
    g_startPointOwed = false;
    g_resyncPending = false;
    g_droppedWhileAway = 0;
    g_session = nullptr;
    for (int s = 0; s < kSlots; ++s) OnPeerGone(s);
}

}  // namespace coop::dimension_away
