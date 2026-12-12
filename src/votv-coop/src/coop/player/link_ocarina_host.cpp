// coop/player/link_ocarina_host.cpp -- the host's judgement and effects of Link's songs. See the header.
//
// Templates reused: restore_vitals (the host names a peer, that peer writes its own vitals), atv_spawn_near (the
// NavMesh projection and lift for an ATV set down by a player), majin_buu (a slot's body and skin on the host).

#include "coop/player/link_ocarina_host.h"

#include "coop/dev/force_weather.h"
#include "coop/dev/set_clock.h"
#include "coop/interactables/interactable_sync.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/link_ocarina.h"
#include "coop/player/players_registry.h"
#include "coop/player/local_body.h"
#include "coop/player/remote_player.h"
#include "coop/session/player_handshake.h"
#include "coop/world/link_time_rewind.h"
#include "coop/world/weather_rain.h"
#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/door.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_nav.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>

namespace coop::link_ocarina_host {

namespace {

namespace N  = coop::net;
namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace AT = ue_wrap::atv;
namespace DR = ue_wrap::door;
namespace V  = ue_wrap::vitals;

constexpr float kClaimSlackCm = 600.f;    // the claimed feet may lag the host's view of the body this much
constexpr float kDoorRangeCm  = 600.f;    // Zelda's Lullaby: the door looked at must be within 6 m
constexpr float kHealRangeCm  = 1000.f;   // Song of Healing: players within 10 m, Link included
constexpr float kHealAmount   = 50.f;
constexpr float kAtvBesideCm  = 350.f;    // Epona: 3.5 m to the player's right
constexpr float kAtvProjectCm = 300.f;    // atv_spawn_near's NavMesh search box
constexpr float kAtvLiftCm    = 50.f;     // and its lift, so the wheels settle rather than sink
constexpr float kRewindRangeCm = 1500.f;  // Song of Time: 15 m
// Kam 12-11: a short cooldown per song against spam; Sun's Song and the Song of Storms 60 s.
// Kam 12-12: the Song of Storms about 10 min, and world-wide (g_lastStorm) so two Links can't chain storms.
constexpr int kCooldownS[N::kLinkSongCount] = {60, 600, 20, 20, 20, 20, 20};
constexpr int kStormWorldCooldownS = 600;

using Clock = std::chrono::steady_clock;
Clock::time_point g_lastUse[coop::players::kMaxPeers][N::kLinkSongCount];
bool g_used[coop::players::kMaxPeers][N::kLinkSongCount] = {};
Clock::time_point g_lastStorm;   // the world-wide Song of Storms cooldown
bool g_stormUsed = false;

float Dist(const ue_wrap::FVector& a, const ue_wrap::FVector& b) {
    const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The body of peer slot `slot` on this (host) machine: the own pawn or that player's puppet. Null when none lives.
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

const std::string& SkinOfSlot(int slot) {
    return slot == coop::players::Registry::Get().LocalPeerId() ? coop::local_body::LocalSkinName()
                                                                : coop::player_handshake::SkinForSlot(slot);
}

N::Session* g_session = nullptr;   // link_ocarina::Install hands it over

uint8_t Suns() {
    int h = 0, m = 0, d = 0;
    float frac = 0.f;
    if (!coop::dev::set_clock::ReadCurrent(h, m, d, frac)) return N::kLinkResultNothing;
    // Always forward: night -> 07:00 (the next day after 20:00), day -> 20:00. A forward jump fires the skipped
    // scheduled rows natively (settime), which the event lane mirrors.
    if (h >= 20) coop::dev::set_clock::SetClock(d + 1, 7, 0);
    else if (h < 7) coop::dev::set_clock::SetClock(d, 7, 0);
    else coop::dev::set_clock::SetClock(d, 20, 0);
    UE_LOGI("link_ocarina_host: Sun's Song at %02d:%02d (day %d) -> %s", h, m, d, (h >= 20 || h < 7) ? "07:00" : "20:00");
    return N::kLinkResultOk;
}

// Kam 12-12: the Song of Storms STARTS a rain or a thunderstorm (no longer a toggle), through force_weather (the
// cycle's own causeRain; the weather lane carries it to every peer). Dry -> rain or a storm, a coin flip; already
// raining -> the rain grows into a thunderstorm. One storm per kStormWorldCooldownS for the whole world, whoever plays.
uint8_t Storms() {
    bool found = false;
    const bool raining = coop::weather_rain::ReadLocalIsRaining(&found);
    if (!found) return N::kLinkResultNothing;
    const bool thunder = raining || (std::rand() & 1);
    const bool ok = coop::dev::force_weather::StartStorm(thunder);
    UE_LOGI("link_ocarina_host: Song of Storms (was %s) -> %s (%s)", raining ? "raining" : "dry",
            thunder ? "thunderstorm" : "rain", ok ? "ok" : "refused");
    return ok ? N::kLinkResultOk : N::kLinkResultNothing;
}

struct AtvPick { void* best = nullptr; float d = 1e30f; ue_wrap::FVector at{}; int ridden = 0; };

uint8_t Epona(void* body, const ue_wrap::FVector& at) {
    AtvPick pk;
    pk.at = at;
    AT::ForEachAtv([](void* ctx, void* atv, int32_t) {
        auto* p = static_cast<AtvPick*>(ctx);
        if (AT::IsDriven(atv) || AT::GetOccupantPlayer(atv)) { ++p->ridden; return; }   // never take a ridden ATV
        ue_wrap::FVector loc{};
        ue_wrap::FRotator rot{};
        if (!AT::GetRootTransform(atv, loc, rot)) return;
        const float d = Dist(loc, p->at);
        if (d < p->d) { p->d = d; p->best = atv; }
    }, &pk);
    if (!pk.best) return pk.ridden ? N::kLinkResultRidden : N::kLinkResultNothing;
    ue_wrap::FRotator face{};
    E::TryGetActorRotation(body, face);
    const float yaw = face.Yaw * 3.14159265f / 180.f;
    // The player's right: forward (cos, sin) turned a quarter to the right.
    const ue_wrap::FVector want{at.X - std::sin(yaw) * kAtvBesideCm, at.Y + std::cos(yaw) * kAtvBesideCm, at.Z};
    ue_wrap::FVector place = want;
    if (E::ProjectToNav(body, want, ue_wrap::FVector{kAtvProjectCm, kAtvProjectCm, kAtvProjectCm}, &place)) place.Z += kAtvLiftCm;
    else place.Z += kAtvLiftCm + 30.f;   // no NavMesh there: the raw spot, a little higher
    const bool ok = AT::TeleportRig(pk.best, place, ue_wrap::FRotator{0.f, face.Yaw, 0.f});
    UE_LOGI("link_ocarina_host: Epona's Song -> ATV %.0f m away set down beside the player (%s)",
            static_cast<double>(pk.d / 100.f), ok ? "ok" : "failed");
    return ok ? N::kLinkResultOk : N::kLinkResultNothing;
}

uint8_t Zelda(const N::LinkOcarinaPayload& in, const ue_wrap::FVector& at) {
    const std::wstring key = N::StringFromWireKey(in.door);
    if (key.empty()) return N::kLinkResultNothing;
    void* door = coop::interactable_sync::ResolveDoor(key);
    if (!door || !R::IsLive(door)) return N::kLinkResultNothing;
    ue_wrap::FVector dl{};
    if (!E::TryGetActorLocation(door, dl) || Dist(dl, at) > kDoorRangeCm) return N::kLinkResultNothing;
    bool open = false;
    if (DR::TryReadOpen(door, open) && open) return N::kLinkResultNothing;
    const bool ok = DR::CallDoorOpen(door, /*bypass*/ true);   // keycard, password and jam guards skipped
    UE_LOGI("link_ocarina_host: Zelda's Lullaby -> door %ls opened (%s)", key.c_str(), ok ? "ok" : "failed");
    return ok ? N::kLinkResultOk : N::kLinkResultNothing;
}

uint8_t Healing(const ue_wrap::FVector& at, uint8_t linkSlot) {
    int healed = 0;
    const int self = coop::players::Registry::Get().LocalPeerId();
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        void* body = BodyOf(slot);
        ue_wrap::FVector p{};
        if (!body || !E::TryGetActorLocation(body, p) || Dist(p, at) > kHealRangeCm) continue;
        if (slot == self) {
            ApplyHealLocally(kHealAmount);
        } else if (g_session && g_session->connected()) {
            N::LinkOcarinaPayload h{};
            h.op = N::kLinkOpHeal;
            h.song = N::kLinkSongHealing;
            h.slot = linkSlot;
            h.amount = kHealAmount;
            g_session->SendReliableToSlot(slot, N::ReliableKind::LinkOcarina, &h, sizeof(h));
        } else {
            continue;
        }
        ++healed;
    }
    UE_LOGI("link_ocarina_host: Song of Healing -> %d player(s) healed", healed);
    return healed ? N::kLinkResultOk : N::kLinkResultNothing;
}

}  // namespace

void SetSession(N::Session* s) { g_session = s; }

void ApplyHealLocally(float amount) {
    float h = 0.f, mx = 0.f;
    if (!V::Read(V::Field::Health, &h)) return;
    if (!V::Read(V::Field::MaxHealth, &mx) || !(mx > 0.f)) mx = 100.f;
    if (h <= 0.f) return;   // the dead are not raised by a song
    const float nh = std::min(mx, h + amount);
    V::Write(V::Field::Health, nh);
    UE_LOGI("link_ocarina_host: healed %.0f -> %.0f (max %.0f)", static_cast<double>(h), static_cast<double>(nh),
            static_cast<double>(mx));
}

void OnSongRequest(uint8_t slot, const N::LinkOcarinaPayload& in) {
    N::LinkOcarinaPayload out = in;
    out.op = N::kLinkOpSongResult;
    out.slot = slot;
    out.amount = 0.f;
    out.door = N::WireKey{};
    const uint8_t song = in.song;
    uint8_t r = N::kLinkResultOk;
    // 1) only a Link plays: the slot's skin on the host's own table, never the sender's word.
    if (slot >= coop::players::kMaxPeers || song >= N::kLinkSongCount || !coop::link_ocarina::IsLinkSkin(SkinOfSlot(slot)))
        r = N::kLinkResultNotLink;
    // 2) the claimed place must be where the host sees that body.
    const ue_wrap::FVector at{in.x, in.y, in.z};
    void* body = r == N::kLinkResultOk ? BodyOf(slot) : nullptr;
    ue_wrap::FVector seen{};
    if (r == N::kLinkResultOk && (!body || !E::TryGetActorLocation(body, seen) || Dist(seen, at) > kClaimSlackCm))
        r = N::kLinkResultTooFar;
    // 3) the song's cooldown, per player.
    const auto now = Clock::now();
    if (r == N::kLinkResultOk && g_used[slot][song]) {
        const float since = std::chrono::duration<float>(now - g_lastUse[slot][song]).count();
        if (since < static_cast<float>(kCooldownS[song])) {
            r = N::kLinkResultCooldown;
            out.amount = static_cast<float>(kCooldownS[song]) - since;
        }
    }
    if (r == N::kLinkResultOk && song == N::kLinkSongStorms && g_stormUsed) {
        const float since = std::chrono::duration<float>(now - g_lastStorm).count();
        if (since < static_cast<float>(kStormWorldCooldownS)) {
            r = N::kLinkResultCooldown;
            out.amount = static_cast<float>(kStormWorldCooldownS) - since;
        }
    }
    if (r == N::kLinkResultOk) {
        switch (song) {
        case N::kLinkSongSuns:    r = Suns(); break;
        case N::kLinkSongStorms:  r = Storms(); break;
        case N::kLinkSongEpona:   r = Epona(body, seen); break;
        case N::kLinkSongZelda:   r = Zelda(in, seen); break;
        case N::kLinkSongHealing: r = Healing(seen, slot); break;
        case N::kLinkSongSaria:   r = N::kLinkResultOk; break;   // the music is the Link's cue
        case N::kLinkSongTime:
            r = coop::link_time_rewind::Rewind(seen, kRewindRangeCm) > 0 ? N::kLinkResultOk : N::kLinkResultNothing;
            break;
        default: break;
        }
        if (r == N::kLinkResultOk) { g_lastUse[slot][song] = now; g_used[slot][song] = true; }
        if (r == N::kLinkResultOk && song == N::kLinkSongStorms) { g_lastStorm = now; g_stormUsed = true; }
    }
    out.result = r;
    UE_LOGI("link_ocarina_host: slot %u played %s -> %u", (unsigned)slot, coop::link_ocarina::SongName(song), (unsigned)r);
    if (g_session && g_session->running() && g_session->connected())
        g_session->SendReliable(N::ReliableKind::LinkOcarina, &out, sizeof(out));
    coop::link_ocarina::OnResult(out);   // the host's own player
}

void OnDisconnect() {
    for (auto& row : g_used)
        for (bool& u : row) u = false;
    g_stormUsed = false;
}

}  // namespace coop::link_ocarina_host
