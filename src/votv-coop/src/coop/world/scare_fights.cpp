// coop/world/scare_fights.cpp -- see coop/world/scare_fights.h.
//
// Reused (template rule): vegeta_drop's OnLocalSwing / kVegOpHit (a local swing judged by reach, a client's swing sent
// to the host as a request on VegetaEvent) and perfect_cell's shared attack() watch; link_ocarina_host's BodyOf (a
// slot's body on the host); story_reactions' Jigsaw queue for the lines (QueueLine) and its scare sightings;
// owner_entity_sync's mirror table for whose Shadow Figura a copy is; the game's own K2_DestroyActor end of each scare.

#include "coop/world/scare_fights.h"

#include "coop/creatures/owner_entity_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/goku_kit.h"
#include "coop/player/hero_chatter.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/story_reactions.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_pawn.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace coop::scare_fights {
namespace {

namespace N  = coop::net;
namespace R  = ue_wrap::reflection;
namespace OI = ue_wrap::object_index;
namespace E  = ue_wrap::engine;
using ue_wrap::FVector;

// One scare: its class, its HP in punches (Kam 12-12: the Krampus about 30, the figura about 3, the Insomniac about 15),
// its fight scene and that scene's rows (chatter.tsv orders; 0 = none): the start lines, the mid lines, the win lines
// and the slow clap (a JACK row). `reachCm` how far from the player's centre to the creature's a punch still lands
// (the capsules' radii plus an arm), `upCm` how far above or below.
struct Kind {
    const wchar_t* cls;
    const char* name;
    float hp;
    const char* fight;
    int startLo, startHi, midLo, midHi, winLo, winHi, clap;
    float reachCm, upCm;
};
const Kind kKinds[N::kScareCount] = {
    {L"npc_krampus_C", "the Krampus", 30.f, "GOKU_KRAMPUS_FIGHT", 1, 3, 4, 6, 7, 8, 9, 380.f, 260.f},
    {L"figura_C", "the Shadow Figura", 3.f, "GOKU_FIGURA_FIGHT", 1, 2, 0, 0, 3, 5, 0, 300.f, 220.f},
    {L"insomniac_C", "the Insomniac", 15.f, "GOKU_INSOMNIAC_FIGHT", 1, 2, 0, 0, 3, 4, 0, 330.f, 320.f},
};

constexpr float   kFacingCos = 0.3f;          // in front: within ~70 degrees of the body's yaw
constexpr float   kCloseCm = 130.f;           // this near, any direction lands
constexpr float   kMatchCm = 1200.f;          // the host's creature nearest the client's claimed place, within this
constexpr float   kBodyNearCm = 1500.f;       // the puncher's body (as the host sees it) within this of the creature
constexpr float   kKillMatchCm = 2500.f;      // an owner's own figura nearest the host's place for it
constexpr float   kClapCm = 5000.f;           // a Jack this near the kill claps
constexpr int     kMidEvery = 3;              // at least this many hits between two mid lines
constexpr int64_t kMidGapMs = 12000;          // and this long
constexpr unsigned kMidChancePct = 40;
constexpr float   kMaxDamage = 10.f;          // a claimed blow is clamped to this (goku_kit's full Kamehameha: 10)
// A blow worth more than a Super Saiyan punch (2) is a ki blow (goku_kit's Kamehameha, a ~60 m beam): the body may
// stand this far from the creature it struck.
constexpr float   kKiBodyNearCm = 6600.f;

std::atomic<N::Session*> g_session{nullptr};
std::minstd_rand g_rng{std::random_device{}()};

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool IsAuthority() {   // the host, or a game with no session
    N::Session* s = g_session.load(std::memory_order_acquire);
    return !s || !s->running() || s->role() == N::Role::Host;
}

bool IsGokuSkin(const std::string& skin) { return skin.rfind("goku_kakarot_", 0) == 0; }
bool IsSsjSkin(const std::string& skin) { return skin.rfind("goku_kakarot_ssj", 0) == 0; }

const std::string& SkinOfSlot(int slot) {
    return slot == coop::players::Registry::Get().LocalPeerId() ? coop::local_body::LocalSkinName()
                                                                : coop::player_handshake::SkinForSlot(slot);
}

// link_ocarina_host's BodyOf: the own pawn or that player's live puppet.
void* BodyOf(int slot) {
    auto& reg = coop::players::Registry::Get();
    if (slot == reg.LocalPeerId()) {
        void* me = reg.Local();
        return me && R::IsLive(me) ? me : nullptr;
    }
    if (slot < 0 || slot >= coop::players::kMaxPeers) return nullptr;
    if (reg.LifeOf(static_cast<uint8_t>(slot)) != coop::players::PuppetLife::Alive) return nullptr;
    coop::RemotePlayer* rp = reg.Puppet(static_cast<uint8_t>(slot));
    void* a = rp ? rp->GetActor() : nullptr;
    return a && R::IsLive(a) ? a : nullptr;
}

float Dist(const FVector& a, const FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Every live instance of the kind (its class default object left out).
struct Collect { std::vector<void*> out; };
void CollectOne(void* ctx, void* obj, int32_t) {
    auto* c = static_cast<Collect*>(ctx);
    if (c->out.size() < 32 && obj && R::IsLive(obj)) c->out.push_back(obj);
}
std::vector<void*> InstancesOf(int kind) {
    Collect c;
    void* cls = OI::ClassByName(kKinds[kind].cls);
    if (!cls) return {};
    OI::ForEachInstance(cls, &CollectOne, &c);
    c.out.erase(std::remove_if(c.out.begin(), c.out.end(),
                               [](void* a) { return R::ToString(R::NameOf(a)).rfind(L"Default__", 0) == 0; }),
                c.out.end());
    return c.out;
}

// The kind's instance nearest `at` within `withinCm`, or null.
void* NearestOf(int kind, const FVector& at, float withinCm, FVector* where) {
    void* best = nullptr;
    float bestD = withinCm;
    for (void* a : InstancesOf(kind)) {
        FVector p{};
        if (!E::TryGetActorLocation(a, p)) continue;
        const float d = Dist(p, at);
        if (d <= bestD) { bestD = d; best = a; if (where) *where = p; }
    }
    return best;
}

int Roll(int lo, int hi) {
    if (lo <= 0 || hi < lo) return 0;
    return lo + static_cast<int>(g_rng() % static_cast<unsigned>(hi - lo + 1));
}

// ---- the host's HP pools ----
struct Foe {
    void* actor;
    int32_t idx;
    int kind;
    float hp;
    bool started;
    int hitsSinceMid;
    int64_t lastMidMs;
};
std::vector<Foe> g_foes;

void Prune() {
    g_foes.erase(std::remove_if(g_foes.begin(), g_foes.end(),
                                [](const Foe& f) { return !R::IsLiveByIndex(f.actor, f.idx); }),
                 g_foes.end());
}

Foe& FoeOf(void* actor, int kind) {
    const int32_t idx = R::InternalIndexOf(actor);
    for (Foe& f : g_foes)
        if (f.actor == actor && f.idx == idx) return f;
    g_foes.push_back(Foe{actor, idx, kind, kKinds[kind].hp, false, 0, 0});
    return g_foes.back();
}

bool Line(int kind, int order, int slot, const char* why) {
    if (order <= 0) return false;
    if (coop::story_reactions::QueueLine(kKinds[kind].fight, order, slot, why)) return true;
    UE_LOGI("scare_fights: %s line %d by slot %d not queued (no host chatter, no hero, or no clip)",
            kKinds[kind].fight, order, slot);
    return false;
}

// HOST: the Goku in `slot` beat a scare -- his own kit says SS_WIN (Kam 12-12), after the fight's win line when one
// was queued (`afterLine`). The host's own Goku is told here; a client's by kVegOpScareWin.
void TellWin(int kind, int slot, bool afterLine, const FVector& at) {
    if (slot == coop::players::Registry::Get().LocalPeerId()) {
        coop::goku_kit::OnScareWin(afterLine);
        return;
    }
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected() || slot < 0 || slot >= coop::players::kMaxPeers) return;
    N::VegetaEventPayload p{};
    p.op = N::kVegOpScareWin;
    p.scene = static_cast<uint8_t>(kind);
    p.order = afterLine ? 1 : 0;
    p.x = at.X;
    p.y = at.Y;
    p.z = at.Z;
    s->SendReliableToSlot(slot, N::ReliableKind::VegetaEvent, &p, sizeof(p));
}

// A Handsome Jack in the world within kClapCm of `at`: his slot, or -1.
int JackNear(const FVector& at) {
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        std::string role;
        float x = 0, y = 0, z = 0;
        if (!coop::hero_chatter::HostHero(slot, role, x, y, z) || role != "JACK") continue;
        if (Dist(FVector{x, y, z}, at) <= kClapCm) return slot;
    }
    return -1;
}

// HOST: the scare's HP ran out. It ends the game's own way, on the peer that owns it.
void Kill(Foe f, int slot, const FVector& at) {
    const Kind& k = kKinds[f.kind];
    const int owner = f.kind == N::kScareFigura ? coop::owner_entity_sync::MirrorOwnerSlot(f.actor) : -1;
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (owner >= 0 && s && s->running() && s->connected()) {
        N::VegetaEventPayload p{};
        p.op = N::kVegOpScareKill;
        p.scene = static_cast<uint8_t>(f.kind);
        p.x = at.X;
        p.y = at.Y;
        p.z = at.Z;
        s->SendReliableToSlot(owner, N::ReliableKind::VegetaEvent, &p, sizeof(p));
        UE_LOGI("scare_fights: %s beaten by slot %d -- its owner slot %d is told to remove it", k.name, slot, owner);
    } else if (owner >= 0) {
        UE_LOGW("scare_fights: %s beaten by slot %d, but its owner slot %d cannot be told (no connection)", k.name, slot,
                owner);
    } else {
        const bool ok = E::DestroyActor(f.actor);
        UE_LOGI("scare_fights: %s beaten by slot %d -- K2_DestroyActor %s%s", k.name, slot, ok ? "ok" : "FAILED",
                f.kind == N::kScareKrampus ? " (its ReceiveDestroyed ends its event: setEvent false)" : "");
    }
    const bool winLine = Line(f.kind, Roll(k.winLo, k.winHi), slot, "the scare beaten");
    TellWin(f.kind, slot, winLine, at);
    if (k.clap > 0) {
        const int jack = JackNear(at);
        if (jack >= 0) Line(f.kind, k.clap, jack, "Jack's slow clap");
    }
}

// HOST (or no session): `slot`'s blow of `damage` on the `kind` scare at (or near) `claimed`.
void HostHit(int slot, bool local, int kind, const FVector& claimed, float damage, const char* why) {
    if (kind < 0 || kind >= N::kScareCount || slot < 0 || slot >= coop::players::kMaxPeers) return;
    if (!IsGokuSkin(local ? coop::local_body::LocalSkinName() : SkinOfSlot(slot))) {
        UE_LOGI("scare_fights: slot %d's hit on %s refused -- not a Goku", slot, kKinds[kind].name);
        return;
    }
    if (!(damage > 0.f) || !std::isfinite(damage)) return;
    damage = std::min(damage, kMaxDamage);
    FVector at{};
    void* actor = NearestOf(kind, claimed, kMatchCm, &at);
    if (!actor) {
        UE_LOGI("scare_fights: slot %d's hit on %s (%s) -- none of it near (%.0f, %.0f, %.0f) here", slot,
                kKinds[kind].name, why, claimed.X, claimed.Y, claimed.Z);
        return;
    }
    void* body = local ? coop::players::Registry::Get().Local() : BodyOf(slot);
    FVector bp{};
    if (!body || !E::TryGetActorLocation(body, bp) || Dist(bp, at) > (damage > 2.f ? kKiBodyNearCm : kBodyNearCm)) {
        UE_LOGI("scare_fights: slot %d's hit on %s refused -- the body is not near it here", slot, kKinds[kind].name);
        return;
    }
    Prune();
    Foe& f = FoeOf(actor, kind);
    const Kind& k = kKinds[kind];
    if (!f.started) {
        f.started = true;
        Line(kind, Roll(k.startLo, k.startHi), slot, "the first hit");
    }
    f.hp -= damage;
    UE_LOGI("scare_fights: %s hit by slot %d (%s, %.0f) -- %.0f / %.0f left", k.name, slot, why,
            static_cast<double>(damage), static_cast<double>(std::max(f.hp, 0.f)), static_cast<double>(k.hp));
    if (f.hp <= 0.f) {
        const Foe dead = f;
        g_foes.erase(std::remove_if(g_foes.begin(), g_foes.end(),
                                    [&](const Foe& o) { return o.actor == dead.actor && o.idx == dead.idx; }),
                     g_foes.end());
        Kill(dead, slot, at);
        return;
    }
    if (k.midLo > 0) {
        ++f.hitsSinceMid;
        const int64_t now = NowMs();
        if (f.hitsSinceMid >= kMidEvery && now - f.lastMidMs >= kMidGapMs && g_rng() % 100 < kMidChancePct &&
            !coop::story_reactions::Busy()) {
            f.hitsSinceMid = 0;
            f.lastMidMs = now;
            Line(kind, Roll(k.midLo, k.midHi), slot, "a mid-fight hit");
        }
    }
}

// Any peer: its own Goku's blow on the scare `actor` of `kind`, at `at`.
void LocalBlow(int kind, const FVector& at, float damage, const char* why) {
    coop::goku_kit::OnScareHit();   // SS_FIGHT now and then (Kam 12-12)
    const int self = coop::players::Registry::Get().LocalPeerId();
    if (IsAuthority()) {
        HostHit(self < coop::players::kMaxPeers ? self : 0, true, kind, at, damage, why);
        return;
    }
    N::Session* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected()) return;
    N::VegetaEventPayload p{};
    p.op = N::kVegOpScareHit;
    p.scene = static_cast<uint8_t>(kind);
    p.x = at.X;
    p.y = at.Y;
    p.z = at.Z;
    p.yaw = damage;
    s->SendReliable(N::ReliableKind::VegetaEvent, &p, sizeof(p));
    UE_LOGI("scare_fights: %s struck (%s) -- asked the host", kKinds[kind].name, why);
}

}  // namespace

void Install(coop::net::Session* s) { g_session.store(s, std::memory_order_release); }

void OnLocalSwing(void* player) {
    if (!player || !IsGokuSkin(coop::local_body::LocalSkinName())) return;
    FVector me{};
    if (!E::TryGetActorLocation(player, me)) return;
    ue_wrap::FRotator rot{};
    const float yaw = E::TryGetActorRotation(player, rot) ? rot.Yaw * 3.14159265f / 180.f : 0.f;
    const float fx = std::cos(yaw), fy = std::sin(yaw);
    int bestKind = -1;
    float bestD = 1e30f;
    FVector bestAt{};
    for (int kind = 0; kind < N::kScareCount; ++kind) {
        for (void* a : InstancesOf(kind)) {
            FVector p{};
            if (!E::TryGetActorLocation(a, p)) continue;
            const float dx = p.X - me.X, dy = p.Y - me.Y, dz = p.Z - me.Z;
            const float h = std::sqrt(dx * dx + dy * dy);
            if (h > kKinds[kind].reachCm || std::fabs(dz) > kKinds[kind].upCm) continue;
            if (h > kCloseCm && (dx * fx + dy * fy) / h < kFacingCos) continue;
            if (h < bestD) { bestD = h; bestKind = kind; bestAt = p; }
        }
    }
    if (bestKind < 0) return;
    LocalBlow(bestKind, bestAt, IsSsjSkin(coop::local_body::LocalSkinName()) ? 2.f : 1.f, "a punch");
}

void OnLocalKiHit(float x, float y, float z, float radiusCm, float damage) {
    if (!IsGokuSkin(coop::local_body::LocalSkinName()) || !(radiusCm > 0.f)) return;
    const FVector at{x, y, z};
    for (int kind = 0; kind < N::kScareCount; ++kind)
        for (void* a : InstancesOf(kind)) {
            FVector p{};
            if (E::TryGetActorLocation(a, p) && Dist(p, at) <= radiusCm) LocalBlow(kind, p, damage, "a ki blow");
        }
}

void OnLocalKiBeam(float ax, float ay, float az, float bx, float by, float bz, float radiusCm, float damage) {
    if (!IsGokuSkin(coop::local_body::LocalSkinName()) || !(radiusCm > 0.f)) return;
    const float dx = bx - ax, dy = by - ay, dz = bz - az;
    const float len2 = dx * dx + dy * dy + dz * dz;
    for (int kind = 0; kind < N::kScareCount; ++kind)
        for (void* a : InstancesOf(kind)) {
            FVector p{};
            if (!E::TryGetActorLocation(a, p)) continue;
            float t = len2 > 1.f ? ((p.X - ax) * dx + (p.Y - ay) * dy + (p.Z - az) * dz) / len2 : 0.f;
            t = std::clamp(t, 0.f, 1.f);
            const FVector on{ax + dx * t, ay + dy * t, az + dz * t};
            if (Dist(p, on) <= radiusCm) LocalBlow(kind, p, damage, "a Kamehameha");
        }
}

void OnWire(const coop::net::VegetaEventPayload& p, uint8_t senderSlot) {
    if (p.scene >= N::kScareCount || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    const FVector at{p.x, p.y, p.z};
    if (p.op == N::kVegOpScareHit) {
        if (!IsAuthority() || senderSlot >= coop::players::kMaxPeers) return;   // a client's request, on the host alone
        HostHit(senderSlot, false, p.scene, at, p.yaw, "a client's punch");
        return;
    }
    if (p.op == N::kVegOpScareWin) {   // the host's word: our Goku beat it
        if (!IsAuthority() && senderSlot == 0) coop::goku_kit::OnScareWin(p.order != 0);
        return;
    }
    if (p.op == N::kVegOpScareKill) {
        if (IsAuthority() || senderSlot != 0 || p.scene != N::kScareFigura) return;   // the host's order, to a client
        void* best = nullptr;
        float bestD = kKillMatchCm;
        for (void* a : InstancesOf(N::kScareFigura)) {
            if (coop::owner_entity_sync::MirrorOwnerSlot(a) >= 0) continue;   // another peer's copy: not ours to end
            FVector q{};
            if (!E::TryGetActorLocation(a, q)) continue;
            const float d = Dist(q, at);
            if (d <= bestD) { bestD = d; best = a; }
        }
        if (!best) {
            UE_LOGI("scare_fights: the host beat our Shadow Figura, but none of ours is near (%.0f, %.0f, %.0f)", at.X,
                    at.Y, at.Z);
            return;
        }
        const bool ok = E::DestroyActor(best);
        UE_LOGI("scare_fights: our Shadow Figura beaten (the host's word) -- K2_DestroyActor %s", ok ? "ok" : "FAILED");
    }
}

}  // namespace coop::scare_fights
