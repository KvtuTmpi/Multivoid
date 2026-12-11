// coop/world/link_time_rewind.cpp -- the Song of Time's prop history and rewind. See the header.
//
// Templates reused: prop_key_index (every live keyed prop by key: its DebugCollect is the census, Find the key's actor
// now), prop_damage_gate (the comp_physicsImpact_C impactDamage / fireDamage bodies a break happens in, the component's
// owner as the prop), prop_drive_host::Coast (a host push streamed to every peer), item_spawn (a host spawn the prop
// lane announces by itself).

#include "coop/world/link_time_rewind.h"

#include "coop/player/link_ocarina.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_drive_host.h"
#include "coop/props/prop_key_index.h"
#include "coop/session/player_handshake.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_physics.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_set>
#include <vector>

namespace coop::link_time_rewind {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace SG = ue_wrap::script_gate;
namespace PR = ue_wrap::prop;

UE_FACT_FN(kRowImpact, "link_time_rewind", L"comp_physicsImpact_C", L"impactDamage", Declared);
UE_FACT_FN(kRowFire, "link_time_rewind", L"comp_physicsImpact_C", L"fireDamage", Declared);
constexpr int kTagImpact = 0x4C4B5449;  // 'LKTI'
constexpr int kTagFire   = 0x4C4B5446;  // 'LKTF'

constexpr int     kFrames       = 31;       // 0..30 s back
constexpr int64_t kFrameMs      = 1000;
constexpr int     kMaxProps     = 400;      // per frame, nearest to a Link first
constexpr float   kWatchCm      = 3500.f;   // props kept within this of a Link (the rewind radius plus a walk)
constexpr int     kMaxMoves     = 120;      // per song: a wire burst cap
constexpr int     kMaxRespawns  = 40;
constexpr float   kMovedCm      = 15.f;     // a prop that moved less than this (and turned less than kTurnedDeg) stays
constexpr float   kTurnedDeg    = 10.f;
constexpr int64_t kBrokenKeepMs = 35000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Row {
    std::wstring key;
    void* actor = nullptr;
    int32_t idx = -1;
    void* cls = nullptr;
    ue_wrap::FVector loc{};
    ue_wrap::FRotator rot{};
};
struct Frame { int64_t ms = 0; std::vector<Row> rows; };
std::deque<Frame> g_ring;
int64_t g_nextFrameAt = 0;

// A break: the actor (and its object index) that died inside its impact or fire damage, and when.
struct Broken { void* actor; int32_t idx; int64_t ms; };
std::vector<Broken> g_broken;
// The breaks in progress (a damage body's pre to its post); nested calls stack.
struct Open { void* owner; int32_t idx; };
std::vector<Open> g_open;
// Actors a rewind spawned: never respawned again (Kam: a crate drops its loot once).
struct Mark { void* actor; int32_t idx; int64_t goneAt; };   // goneAt 0 while it lives
std::vector<Mark> g_respawned;
bool g_watchImpact = false, g_watchFire = false;
bool g_active = false;

bool IsRespawned(void* a, int32_t idx) {
    for (const Mark& m : g_respawned)
        if (m.actor == a && m.idx == idx) return true;
    return false;
}

// Pure reads in the hooks: no engine call while a damage body runs.
SG::Verdict OnDamagePre(const SG::Call& c) {
    if (!g_active || !c.object) return SG::Verdict::Run;
    void* owner = R::OuterOf(c.object);
    if (g_open.size() >= 64) g_open.erase(g_open.begin());   // a cancelled body never posts: its entry sits at the bottom
    g_open.push_back(Open{owner, owner ? R::InternalIndexOf(owner) : -1});
    return SG::Verdict::Run;
}
void OnDamagePost(const SG::Call&) {
    if (g_open.empty()) return;
    const Open o = g_open.back();
    g_open.pop_back();
    if (!g_active || !o.owner || o.idx < 0) return;
    if (R::IsLiveByIndex(o.owner, o.idx)) return;   // it took the hit and still stands
    g_broken.push_back(Broken{o.owner, o.idx, NowMs()});
}

void Install() {
    if (!g_watchImpact) g_watchImpact = SG::WatchName(kRowImpact, kTagImpact, &OnDamagePre, &OnDamagePost);
    if (!g_watchFire) g_watchFire = SG::WatchName(kRowFire, kTagFire, &OnDamagePre, &OnDamagePost);
}

float Dist(const ue_wrap::FVector& a, const ue_wrap::FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float AngleDiff(float a, float b) {
    float d = std::fmod(std::fabs(a - b), 360.f);
    return d > 180.f ? 360.f - d : d;
}

// Where the Links stand now (the own body and the puppets of Link slots).
std::vector<ue_wrap::FVector> LinkPlaces() {
    std::vector<ue_wrap::FVector> out;
    auto& reg = coop::players::Registry::Get();
    if (coop::link_ocarina::IsLinkSkin(coop::local_body::LocalSkinName())) {
        ue_wrap::FVector p{};
        if (void* me = reg.Local(); me && E::TryGetActorLocation(me, p)) out.push_back(p);
    }
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        if (slot == reg.LocalPeerId()) continue;
        if (!coop::link_ocarina::IsLinkSkin(coop::player_handshake::SkinForSlot(slot))) continue;
        coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
        void* a = rp ? rp->GetActor() : nullptr;
        ue_wrap::FVector p{};
        if (a && R::IsLive(a) && E::TryGetActorLocation(a, p)) out.push_back(p);
    }
    return out;
}

void TakeFrame(int64_t now) {
    if (!coop::prop_key_index::CanAnswer()) return;
    const std::vector<ue_wrap::FVector> links = LinkPlaces();
    if (links.empty()) return;
    std::vector<coop::prop_key_index::DebugEntry> all;
    coop::prop_key_index::DebugCollect(all);
    struct Cand { float d; Row row; };
    std::vector<Cand> cands;
    for (const auto& e : all) {
        if (!e.actor || e.key.empty() || !R::IsLiveByIndex(e.actor, e.idx)) continue;
        ue_wrap::FVector p{};
        if (!E::TryGetActorLocation(e.actor, p)) continue;
        float best = 1e30f;
        for (const auto& l : links) best = std::min(best, Dist(p, l));
        if (best > kWatchCm) continue;
        Cand c;
        c.d = best;
        c.row.key = e.key;
        c.row.actor = e.actor;
        c.row.idx = e.idx;
        c.row.cls = R::ClassOf(e.actor);
        c.row.loc = p;
        E::TryGetActorRotation(e.actor, c.row.rot);
        cands.push_back(std::move(c));
    }
    if (static_cast<int>(cands.size()) > kMaxProps) {
        std::nth_element(cands.begin(), cands.begin() + kMaxProps, cands.end(),
                         [](const Cand& a, const Cand& b) { return a.d < b.d; });
        cands.resize(kMaxProps);
    }
    Frame f;
    f.ms = now;
    f.rows.reserve(cands.size());
    for (Cand& c : cands) f.rows.push_back(std::move(c.row));
    g_ring.push_back(std::move(f));
    while (static_cast<int>(g_ring.size()) > kFrames) g_ring.pop_front();
}

bool BrokeSince(void* actor, int32_t idx, int64_t sinceMs) {
    for (const Broken& b : g_broken)
        if (b.actor == actor && b.idx == idx && b.ms >= sinceMs) return true;
    return false;
}

// Before a respawned prop finishes spawning (its construction script copies lootEntry into spawnLoot, and `spawned`
// rolls spawnLoot): both set to None, so it comes back empty and never rolls loot (prop_container_C's own fields;
// a class without them is left as it is).
void ClearLoot(void*, void* actor) {
    void* cls = R::ClassOf(actor);
    if (!cls) return;
    const int32_t spawnLoot = R::FindPropertyOffset(cls, L"spawnLoot");
    const int32_t lootEntry = R::FindPropertyOffset(cls, L"lootEntry");
    auto* base = static_cast<uint8_t*>(actor);
    if (spawnLoot >= 0) std::memset(base + spawnLoot, 0, 8);            // FName None
    if (lootEntry >= 0) std::memset(base + lootEntry + 8, 0, 8);        // FDataTableRowHandle.RowName = None
}

}  // namespace

void Tick(bool linkPresent) {
    if (!linkPresent) {
        if (g_active) {
            g_active = false;
            g_ring.clear();
            g_broken.clear();
            g_open.clear();
            UE_LOGI("link_time_rewind: no Link in the session -- the history is dropped");
        }
        return;
    }
    Install();
    if (!g_active) { g_active = true; UE_LOGI("link_time_rewind: a Link is here -- keeping 30 s of the props near them"); }
    g_open.clear();   // no damage body runs between ticks: an entry left is a cancelled call's
    const int64_t now = NowMs();
    if (now < g_nextFrameAt) return;
    g_nextFrameAt = now + kFrameMs;
    TakeFrame(now);
    g_broken.erase(std::remove_if(g_broken.begin(), g_broken.end(),
                                  [now](const Broken& b) { return now - b.ms > kBrokenKeepMs; }),
                   g_broken.end());
    // A respawn mark is kept while its actor lives and for the history's span after, then dropped.
    for (Mark& m : g_respawned)
        if (m.goneAt == 0 && !R::IsLiveByIndex(m.actor, m.idx)) m.goneAt = now;
    g_respawned.erase(std::remove_if(g_respawned.begin(), g_respawned.end(),
                                     [now](const Mark& m) { return m.goneAt != 0 && now - m.goneAt > kBrokenKeepMs; }),
                      g_respawned.end());
}

int Rewind(const ue_wrap::FVector& at, float radiusCm) {
    if (g_ring.empty()) {
        UE_LOGI("link_time_rewind: Song of Time -- no history yet");
        return 0;
    }
    const Frame& old = g_ring.front();   // ~30 s ago, or the oldest kept
    int moved = 0, respawned = 0, skippedHand = 0, gone = 0;
    for (const Row& r : old.rows) {
        if (Dist(r.loc, at) > radiusCm) continue;
        void* live = coop::prop_key_index::Find(r.key);
        if (live && R::IsLive(live)) {
            if (moved >= kMaxMoves) continue;
            if (coop::prop_drive_host::InAHand(live)) { ++skippedHand; continue; }
            ue_wrap::FVector now{};
            ue_wrap::FRotator rot{};
            if (!E::TryGetActorLocation(live, now)) continue;
            E::TryGetActorRotation(live, rot);
            const bool turned = AngleDiff(rot.Yaw, r.rot.Yaw) > kTurnedDeg || AngleDiff(rot.Pitch, r.rot.Pitch) > kTurnedDeg ||
                                AngleDiff(rot.Roll, r.rot.Roll) > kTurnedDeg;
            if (Dist(now, r.loc) < kMovedCm && !turned) continue;
            E::SetActorLocation(live, r.loc);
            E::SetActorRotation(live, r.rot);
            if (void* mesh = PR::GetStaticMesh(live)) {
                E::SetComponentLinearVelocity(mesh, 0.f, 0.f, 0.f);
                E::SetComponentAngularVelocity(mesh, 0.f, 0.f, 0.f);
            }
            coop::prop_drive_host::Coast(live, "song_of_time");   // every peer's copy follows
            ++moved;
            continue;
        }
        ++gone;
        // Gone since: back only if it broke (the whitelist), was not itself a rewind's respawn, and its class lives.
        if (respawned >= kMaxRespawns) continue;
        if (!BrokeSince(r.actor, r.idx, old.ms) || IsRespawned(r.actor, r.idx)) continue;
        if (!r.cls || !R::IsLive(r.cls)) continue;
        void* a = E::SpawnActor(r.cls, r.loc, false, &ClearLoot, nullptr);
        if (!a) continue;
        E::SetActorRotation(a, r.rot);
        g_respawned.push_back(Mark{a, R::InternalIndexOf(a), 0});
        // The break is spent: the same old row can't bring a second copy.
        g_broken.erase(std::remove_if(g_broken.begin(), g_broken.end(),
                                      [&](const Broken& b) { return b.actor == r.actor && b.idx == r.idx; }),
                       g_broken.end());
        ++respawned;
    }
    UE_LOGI("link_time_rewind: Song of Time at (%.0f, %.0f, %.0f) r %.0f -- %d moved back, %d broken respawned (empty), "
            "%d gone left gone, %d in a hand skipped (frame %.1f s old)", static_cast<double>(at.X),
            static_cast<double>(at.Y), static_cast<double>(at.Z), static_cast<double>(radiusCm), moved, respawned,
            gone - respawned, skippedHand, static_cast<double>(NowMs() - old.ms) / 1000.0);
    return moved + respawned;
}

void OnDisconnect() {
    g_ring.clear();
    g_broken.clear();
    g_open.clear();
    g_respawned.clear();
    g_active = false;
    g_nextFrameAt = 0;
}

}  // namespace coop::link_time_rewind
