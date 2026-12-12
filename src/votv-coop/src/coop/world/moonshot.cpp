// coop/world/moonshot.cpp -- see coop/world/moonshot.h.
//
// Reused (template rule): perfect_cell / majin_buu (each peer runs its own copy of a host-cued visitor from the cue's
// eventMs, the late joiner skipping what is past), ki_crater / ki_fx (VotV's own impact dust: eff_tentacleBallStomp at
// tentacleball_c's place under the feet, eff_hardGroundImpact as goku_quirks' landing, eff_waWarp as arirship_c's
// warp), hero_voice's world channels (vegeta_drop's placed one-shots), link_ocarina_host's Epona spot search (the
// NavMesh point near a player).

#include "coop/world/moonshot.h"

#include "coop/player/hero_voice.h"
#include "coop/world/jack_actors.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/engine_nav.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace coop::moonshot {
namespace {

namespace HV = coop::hero_voice;
namespace JA = coop::jack_actors;
namespace E = ue_wrap::engine;
using ue_wrap::FRotator;
using ue_wrap::FVector;

constexpr const char* kSfx = "bl2_moonshot";
constexpr const wchar_t* kPodMesh = L"/Game/Mods/VOTVCoop/jack/SK_Locker.SK_Locker";
constexpr const wchar_t* kPodClosed = L"/Game/Mods/VOTVCoop/jack/A_Locker_Closed.A_Locker_Closed";
constexpr const wchar_t* kPodOpen = L"/Game/Mods/VOTVCoop/jack/A_Locker_Open.A_Locker_Open";
constexpr const wchar_t* kPodOpened = L"/Game/Mods/VOTVCoop/jack/A_Locker_Opened.A_Locker_Opened";
constexpr const wchar_t* kFire = L"/Game/Mods/VOTVCoop/jack/SM_Jack_Fire.SM_Jack_Fire";
constexpr const wchar_t* kTrail = L"/Game/Mods/VOTVCoop/jack/SM_Jack_Trail.SM_Jack_Trail";
constexpr const wchar_t* kFlash = L"/Game/Mods/VOTVCoop/jack/SM_Jack_Flash.SM_Jack_Flash";
constexpr const wchar_t* kDigi = L"/Game/Mods/VOTVCoop/jack/SM_Jack_Digi.SM_Jack_Digi";
constexpr const wchar_t* kDust = L"/Game/particles/eff_tentacleBallStomp.eff_tentacleBallStomp";
constexpr const wchar_t* kImpact = L"/Game/particles/eff_hardGroundImpact.eff_hardGroundImpact";
constexpr const wchar_t* kWarp = L"/Game/particles/eff_waWarp.eff_waWarp";

constexpr float kPodYawOffset = 0.f;      // BL2's rips face +X (the locker's doors too)
constexpr float kDropHeightCm = 7000.f;   // where the fall starts over the landing place
constexpr float kPodMidCm = 115.f;        // the locker is ~237 cm tall
constexpr float kPodTopCm = 235.f;
constexpr float kFireScale = 2.6f;        // the fire quads are 100 cm
constexpr float kTrailLen = 16.f;         // the trail quads are 100 cm long, 40 wide
constexpr float kTrailWide = 2.2f;
constexpr float kExitCm = 170.f;          // the bot steps out this far in front of the door
constexpr float kSoundRangeCm = 9000.f;   // the fall is heard far off
constexpr int64_t kLateSkipMs = 1000;     // a cue more than this far behind a late Begin is skipped

// The timeline (ms into the fall).
constexpr int64_t kWhooshAt = kFallMs - 1300;
constexpr int64_t kBrakeAt = kFallMs - 700;
constexpr int64_t kSettleAt = kFallMs + 400;
constexpr int64_t kFlashMs = 450;
constexpr int64_t kOpenAt = kFallMs + 1200;
constexpr int64_t kOpenLenMs = 2433;      // A_Locker_Open
constexpr int64_t kDigiAt = kFallMs + 2500;
constexpr int64_t kDigiLenMs = 1600;
constexpr int64_t kLeaveAt = kPodLifeMs - 1200;   // the empty pod's own digistruct out

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

enum Cue : uint32_t {
    kCueStart = 1u << 0, kCueWhoosh = 1u << 1, kCueBrake = 1u << 2, kCueImpact = 1u << 3, kCueSettle = 1u << 4,
    kCueOpen = 1u << 5, kCueDigi = 1u << 6, kCueLeave = 1u << 7,
};

struct Pod {
    uint32_t id = 0;
    FVector land{};
    float yaw = 0.f;
    int64_t t0 = 0;
    uint32_t done = 0;      // the cues fired (or skipped)
    JA::Actor pod, fire, trail, flash, digi;
    int64_t flashAt = 0, digiAt = 0;
    FVector digiPos{};
    bool podTried = false;
};
std::vector<Pod> g_pods;

// A lone digistruct (a bot leaving).
struct Digi { JA::Actor a; FVector at{}; int64_t t0 = 0; };
std::vector<Digi> g_digis;

float Progress(float u) {   // fast, then the air brake's last fifth
    u = std::clamp(u, 0.f, 1.f);
    return u < 0.8f ? u * (0.92f / 0.8f) : 0.92f + (u - 0.8f) * 0.4f;
}

FVector Fwd(float yawDeg) {
    const float r = yawDeg * 3.14159265f / 180.f;
    return FVector{std::cos(r), std::sin(r), 0.f};
}

void Play(int ch, HV::Event e, const FVector& at, float gain) {
    if (HV::WorldPlay(ch, kSfx, e, -1, false, at.X, at.Y, at.Z, gain, 0) >= 0) HV::WorldRange(ch, kSoundRangeCm);
}

// Fires cue `c` once `age` reaches `at`; false (marked done, silent) when it is far behind a late Begin.
bool Due(Pod& p, uint32_t c, int64_t age, int64_t at, int64_t begunAge) {
    if ((p.done & c) || age < at) return false;
    p.done |= c;
    return !(begunAge > at + kLateSkipMs);
}

void DigiScale(JA::Actor& a, const FVector& at, float k) {   // k 0..1..0: the column grows, glows, thins
    const float s = std::max(0.05f, std::sin(std::clamp(k, 0.f, 1.f) * 3.14159265f));
    JA::SetTransform(a, at, FRotator{}, FVector{1.6f * s, 1.6f * s, 2.6f});
}

int64_t g_begunAge = 0;   // per-Begin, read by Due for the pod being ticked

void TickPod(Pod& p, int64_t now) {
    const int64_t age = now - p.t0;
    const int64_t begunAge = g_begunAge;
    if (age < kFallMs) {
        const float u = static_cast<float>(age) / static_cast<float>(kFallMs);
        const FVector feet{p.land.X, p.land.Y, p.land.Z + kDropHeightCm * (1.f - Progress(u))};
        if (!p.pod.Live() && !p.podTried) {
            p.podTried = true;
            if (JA::SpawnSkel(p.pod, kPodMesh, feet, p.yaw, kPodYawOffset)) JA::PlayAnim(p.pod, kPodClosed, true, 1.f, 0);
            JA::SpawnStatic(p.fire, kFire, feet, FRotator{}, FVector{kFireScale, kFireScale, kFireScale});
            JA::SpawnStatic(p.trail, kTrail, feet, FRotator{-90.f, 0.f, 0.f}, FVector{kTrailLen, kTrailWide, kTrailWide});
        }
        JA::Place(p.pod, feet, p.yaw, kPodYawOffset);
        const float spin = static_cast<float>(age % 3600) * 0.1f;
        JA::SetTransform(p.fire, FVector{feet.X, feet.Y, feet.Z + kPodMidCm * 0.6f}, FRotator{0.f, spin, 0.f},
                         FVector{kFireScale, kFireScale, kFireScale});
        const float tl = u < 0.8f ? kTrailLen : kTrailLen * std::max(0.2f, 1.f - (u - 0.8f) * 4.f);
        JA::SetTransform(p.trail, FVector{feet.X, feet.Y, feet.Z + kPodTopCm}, FRotator{-90.f, spin, 0.f},
                         FVector{tl, kTrailWide, kTrailWide});
        HV::WorldMove(kChanB, feet.X, feet.Y, feet.Z);
        if (Due(p, kCueStart, age, 0, begunAge)) {
            Play(kChanA, HV::Event::Rage, p.land, 1.0f);    // MoonShot_Start
            Play(kChanB, HV::Event::Hum, feet, 0.8f);       // the distant fall, carried down with the pod
        }
        if (Due(p, kCueWhoosh, age, kWhooshAt, begunAge)) Play(kChanB, HV::Event::Burst, feet, 1.0f);
        if (Due(p, kCueBrake, age, kBrakeAt, begunAge)) Play(kChanA, HV::Event::Rumble, feet, 1.0f);
        return;
    }
    if (!p.pod.Live() && !p.podTried) {   // a joiner after the impact: the standing pod
        p.podTried = true;
        if (JA::SpawnSkel(p.pod, kPodMesh, p.land, p.yaw, kPodYawOffset))
            JA::PlayAnim(p.pod, age >= kOpenAt ? kPodOpened : kPodClosed, true, 1.f, age >= kOpenAt ? 2 : 0);
    }
    if (!(p.done & kCueImpact)) {
        const bool loud = Due(p, kCueImpact, age, kFallMs, begunAge);
        JA::Place(p.pod, p.land, p.yaw, kPodYawOffset);
        JA::Kill(p.fire);
        JA::Kill(p.trail);
        p.done |= kCueStart | kCueWhoosh | kCueBrake;
        if (loud) {
            HV::WorldStop(kChanB);
            Play(kChanA, HV::Event::Punch, p.land, 1.0f);   // the ground impact
            JA::Emit(kDust, FVector{p.land.X, p.land.Y, p.land.Z - 60.f}, 0.12f);
            JA::Emit(kImpact, p.land, 1.5f);
            if (JA::SpawnStatic(p.flash, kFlash, FVector{p.land.X, p.land.Y, p.land.Z + 60.f}, FRotator{},
                                FVector{0.5f, 0.5f, 0.5f}))
                p.flashAt = now;
        }
    }
    if (p.flash.Live()) {
        const float k = static_cast<float>(now - p.flashAt) / static_cast<float>(kFlashMs);
        if (k >= 1.f) JA::Kill(p.flash);
        else JA::SetTransform(p.flash, FVector{p.land.X, p.land.Y, p.land.Z + 60.f}, FRotator{},
                              FVector{0.5f + 5.5f * k, 0.5f + 5.5f * k, 0.3f + 3.f * k});
    }
    if (Due(p, kCueSettle, age, kSettleAt, begunAge)) Play(kChanB, HV::Event::PowerDown, p.land, 0.9f);
    if (!(p.done & kCueOpen) && age >= kOpenAt) {
        const bool loud = Due(p, kCueOpen, age, kOpenAt, begunAge);
        if (loud) {
            JA::PlayAnim(p.pod, kPodOpen, false, 1.f, 1);
            HV::WorldPlay(kChanA, kSfx, HV::Event::Step, 0, false, p.land.X, p.land.Y, p.land.Z, 1.0f, 0);   // the box
        } else {
            JA::PlayAnim(p.pod, kPodOpened, true, 1.f, 2);
        }
    }
    if (p.pod.shownClip == 1 && age >= kOpenAt + kOpenLenMs) JA::PlayAnim(p.pod, kPodOpened, true, 1.f, 2);
    if (Due(p, kCueDigi, age, kDigiAt, begunAge)) {
        FVector at{};
        float y = 0.f;
        ExitPlace(p.id, &at, &y);
        p.digiPos = at;
        if (JA::SpawnStatic(p.digi, kDigi, at, FRotator{}, FVector{0.1f, 0.1f, 2.6f})) p.digiAt = now;
        JA::Emit(kWarp, FVector{at.X, at.Y, at.Z + 100.f}, 1.f);
        Play(kChanB, HV::Event::Wake, at, 0.9f);   // the New-U digistruct
    }
    if (p.digi.Live()) {
        const float k = static_cast<float>(now - p.digiAt) / static_cast<float>(kDigiLenMs);
        if (k >= 1.f) JA::Kill(p.digi);
        else DigiScale(p.digi, p.digiPos, k);
    }
    if (Due(p, kCueLeave, age, kLeaveAt, begunAge)) Digistruct(p.land);
}

}  // namespace

bool FindSpot(const FVector& feet, float yawDeg, FVector* out, float* outYaw) {
    void* ctx = JA::WorldCtx();
    if (!ctx || !out) return false;
    constexpr float kRings[] = {450.f, 700.f, 1000.f, 1400.f};
    constexpr int kSteps = 12;
    for (float r : kRings) {
        for (int i = 0; i < kSteps; ++i) {
            // in front first, then alternating left and right of it
            const int k = (i + 1) / 2 * ((i % 2) ? 1 : -1);
            const float a = yawDeg + k * (360.f / kSteps);
            const FVector f = Fwd(a);
            FVector want{feet.X + f.X * r, feet.Y + f.Y * r, feet.Z};
            FVector nav = want;
            if (E::ProjectToNav(ctx, want, FVector{200.f, 200.f, 400.f}, &nav)) want = nav;
            float gz = 0.f, nz = 0.f;
            if (!JA::Ground(want, 300.f, 800.f, &gz, &nz) || nz < 0.8f) continue;
            const FVector ground{want.X, want.Y, gz};
            if (std::fabs(gz - feet.Z) > 600.f) continue;
            // open sky over it (the fall) and room for the pod beside it
            if (!JA::Clear(FVector{ground.X, ground.Y, ground.Z + 60.f}, FVector{ground.X, ground.Y, ground.Z + 5000.f}))
                continue;
            if (!JA::Clear(FVector{ground.X + 90.f, ground.Y, ground.Z + 120.f},
                           FVector{ground.X + 90.f, ground.Y, ground.Z + 3000.f}) ||
                !JA::Clear(FVector{ground.X - 90.f, ground.Y, ground.Z + 120.f},
                           FVector{ground.X - 90.f, ground.Y, ground.Z + 3000.f}))
                continue;
            *out = ground;
            if (outYaw)
                *outYaw = std::atan2(feet.Y - ground.Y, feet.X - ground.X) * 180.f / 3.14159265f;   // the door at him
            UE_LOGI("moonshot: landing place (%.0f, %.0f, %.0f), %.0f m from the buyer", ground.X, ground.Y, ground.Z,
                    r / 100.f);
            return true;
        }
    }
    UE_LOGW("moonshot: no open-sky landing place within 14 m of (%.0f, %.0f, %.0f)", feet.X, feet.Y, feet.Z);
    return false;
}

void Begin(uint32_t id, const FVector& land, float yaw, uint32_t eventMs) {
    for (const Pod& p : g_pods)
        if (p.id == id) return;
    if (eventMs >= static_cast<uint32_t>(kPodLifeMs)) return;
    HV::WorldWarm(kSfx);
    Pod p;
    p.id = id;
    p.land = land;
    p.yaw = yaw;
    p.t0 = NowMs() - static_cast<int64_t>(eventMs);
    g_pods.push_back(p);
    g_begunAge = 0;
    UE_LOGI("moonshot: pod %u falls to (%.0f, %.0f, %.0f), %u ms in", id, land.X, land.Y, land.Z, eventMs);
}

int64_t AgeMs(uint32_t id) {
    for (const Pod& p : g_pods)
        if (p.id == id) return NowMs() - p.t0;
    return -1;
}

bool ExitPlace(uint32_t id, FVector* out, float* yaw) {
    for (const Pod& p : g_pods) {
        if (p.id != id) continue;
        const FVector f = Fwd(p.yaw);
        FVector at{p.land.X + f.X * kExitCm, p.land.Y + f.Y * kExitCm, p.land.Z};
        float gz = 0.f;
        if (JA::Ground(at, 150.f, 300.f, &gz, nullptr)) at.Z = gz;
        if (out) *out = at;
        if (yaw) *yaw = p.yaw;
        return true;
    }
    return false;
}

void Digistruct(const FVector& at) {
    Digi d;
    d.at = at;
    d.t0 = NowMs();
    JA::SpawnStatic(d.a, kDigi, at, FRotator{}, FVector{0.1f, 0.1f, 2.6f});
    JA::Emit(kWarp, FVector{at.X, at.Y, at.Z + 100.f}, 1.f);
    Play(kChanB, HV::Event::Wake, at, 0.9f);
    g_digis.push_back(d);
}

void Tick() {
    if (g_pods.empty() && g_digis.empty()) return;
    if (!JA::WorldCtx()) {   // the world went: its actors went with it
        Clear();
        return;
    }
    const int64_t now = NowMs();
    for (Pod& p : g_pods) {
        // a late joiner's Begin: what was due more than a second before it is skipped, once
        g_begunAge = p.done == 0 ? now - p.t0 : 0;
        TickPod(p, now);
    }
    g_begunAge = 0;
    for (auto it = g_pods.begin(); it != g_pods.end();) {
        if (now - it->t0 >= kPodLifeMs) {
            JA::Kill(it->pod); JA::Kill(it->fire); JA::Kill(it->trail); JA::Kill(it->flash); JA::Kill(it->digi);
            UE_LOGI("moonshot: pod %u gone", it->id);
            it = g_pods.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = g_digis.begin(); it != g_digis.end();) {
        const float k = static_cast<float>(now - it->t0) / static_cast<float>(kDigiLenMs);
        if (k >= 1.f) {
            JA::Kill(it->a);
            it = g_digis.erase(it);
        } else {
            DigiScale(it->a, it->at, k);
            ++it;
        }
    }
}

void Clear() {
    for (Pod& p : g_pods) { JA::Kill(p.pod); JA::Kill(p.fire); JA::Kill(p.trail); JA::Kill(p.flash); JA::Kill(p.digi); }
    for (Digi& d : g_digis) JA::Kill(d.a);
    g_pods.clear();
    g_digis.clear();
}

}  // namespace coop::moonshot
