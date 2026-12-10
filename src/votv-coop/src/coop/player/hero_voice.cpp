// coop/player/hero_voice.cpp -- see coop/player/hero_voice.h.

#include "coop/player/hero_voice.h"

#include "coop/config/config.h"
#include "coop/net/protocol.h"
#include "coop/player/local_body.h"
#include "coop/player/players_registry.h"
#include "coop/player/puppet_events.h"
#include "coop/player/remote_player.h"
#include "coop/player/skin_registry.h"
#include "coop/session/player_handshake.h"

#include "ue_wrap/actors/vitals.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"

#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop::hero_voice {
namespace {

namespace fs = std::filesystem;
namespace CFG = coop::config;

enum Kind : int { kHurt = 0, kDeath = 1, kJump = 2, kRagdoll = 3, kRareHurt = 4, kKinds = 5 };
const wchar_t* const kKindName[kKinds] = {L"hurt", L"death", L"jump", L"ragdoll", L"rarehurt"};
constexpr unsigned kRareOneIn = 12;       // a rare hurt line takes the place of a hurt clip this seldom
constexpr int64_t kCooldownMs[kKinds] = {1200, 3000, 500, 2000, 1200};

constexpr int     kSampleRate = 48000;
constexpr int     kMaxVoices = 16;
constexpr int     kMaxVariants = 8;
constexpr float   kRangeCm = 3000.0f;        // silent at 30 m, linear
constexpr float   kPi = 3.14159265358979f;
constexpr int     kHurtSteps = 2;            // of 255: smaller drops stay silent
constexpr float   kJumpRiseCm = 6.0f;
constexpr float   kJumpRiseMaxCm = 150.0f;   // more than a jump: a lift, a launch, a teleport
constexpr float   kJumpSpeedMaxCmS = 1200.0f;
constexpr int64_t kJumpWindowMs = 200;
constexpr int64_t kFullSuspectMs = 3000;     // a jump to 255 may be a missed vitals read
constexpr int64_t kUnprovenMs = 10000;       // a first-pose 255 may be the value sent before the save resolves
constexpr int64_t kUnprovenLocalMs = 3000;   // the own body is fed only after a real read: a short settle
constexpr int64_t kAliveProofMs = 1500;      // health above zero this long ends a death
constexpr int64_t kPoseGapMs = 2000;         // a body silent this long starts over
constexpr int64_t kSessionGapMs = 5000;      // no Tick this long: the session ended
// The arrival sound: a body that moves this far between two poses a moment apart was teleported,
// and when it lands beside another player the sound plays where it landed.
constexpr float   kTeleportJumpCm = 250.0f;
constexpr float   kTeleportSpeedCmS = 6000.0f; // faster than anything that moves by itself
constexpr int64_t kTeleportGapMs = 500;      // poses further apart than this are a stall, not a jump
constexpr int64_t kTeleportSettleMs = 150;   // an own teleport waits for the pose that shows where it landed
constexpr float   kTeleportNearCm = 500.0f;  // "beside": a teleport to a player lands a metre behind them
constexpr int64_t kTeleportCooldownMs = 1500;
constexpr int     kTeleportOwner = 0x100;    // its own voice per body, so it never cuts a spoken line
constexpr size_t  kMaxFileBytes = 8u * 1024u * 1024u;
constexpr size_t  kMaxClipFrames = 20u * kSampleRate;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// ---- the rows ----
std::atomic<bool>  g_enabled{true};
std::atomic<float> g_volume{1.0f};
std::atomic<bool>  g_reopen{false};
std::once_flag     g_loadOnce;

void LoadRows() {
    g_enabled.store(CFG::ResolveFlag(coop::config_registry::rows::voice_hero_enabled));
    g_volume.store(CFG::ResolveFloat(coop::config_registry::rows::voice_hero_volume));
}
void EnsureLoaded() { std::call_once(g_loadOnce, &LoadRows); }
// The lazy load runs first, so a call_once still resolving on another thread cannot store an
// older read after these.
void OnEnabledRow() {
    EnsureLoaded();
    g_enabled.store(CFG::ResolveFlag(coop::config_registry::rows::voice_hero_enabled));
}
void OnVolumeRow() {
    EnsureLoaded();
    g_volume.store(CFG::ResolveFloat(coop::config_registry::rows::voice_hero_volume));
}
void OnDeviceRow() { g_reopen.store(true); }

// ---- the mixer (the callback thread reads; the game thread starts voices) ----
struct Voice {
    std::atomic<bool> active{false};
    std::atomic<bool> stop{false};  // the game thread asks; the callback fades the clip out and frees the voice
    // Written by the game thread before active goes true; cursor is the callback's afterwards.
    const int16_t* pcm = nullptr;
    uint32_t frames = 0;
    uint32_t cursor = 0;
    bool  spatial = false;
    float x = 0, y = 0, z = 0;
    float gain = 1.0f;
    int   owner = -1;  // the body it speaks for; game thread only
};
Voice g_voices[kMaxVoices];
std::atomic<float> g_lx{0}, g_ly{0}, g_lz{0}, g_lyaw{0};
float g_prevMaster = 0.0f;  // callback thread only

void Mix(float* out, uint32_t frameCount) {
    std::memset(out, 0, sizeof(float) * 2 * frameCount);
    if (frameCount == 0) return;
    const float master = g_enabled.load(std::memory_order_relaxed)
                             ? g_volume.load(std::memory_order_relaxed) : 0.0f;
    // The master moves across the block, so the off switch and the slider never click.
    const float m0 = g_prevMaster;
    const float mStep = (master - m0) / static_cast<float>(frameCount);
    g_prevMaster = master;
    const float lx = g_lx.load(std::memory_order_relaxed);
    const float ly = g_ly.load(std::memory_order_relaxed);
    const float lz = g_lz.load(std::memory_order_relaxed);
    const float yawRad = g_lyaw.load(std::memory_order_relaxed) * kPi / 180.0f;
    for (Voice& v : g_voices) {
        if (!v.active.load(std::memory_order_acquire)) continue;
        float gainL = 1.0f, gainR = 1.0f;
        if (v.spatial) {
            // The voice chat mixer's maths: 1 - distance / range, and a pan held within +-0.5.
            const float dx = v.x - lx, dy = v.y - ly, dz = v.z - lz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            float att = 1.0f - dist / kRangeCm;
            if (!(att > 0.0f)) att = 0.0f;  // also a NaN
            const float fwd = dx * std::cos(yawRad) + dy * std::sin(yawRad);
            const float lat = -dx * std::sin(yawRad) + dy * std::cos(yawRad);
            float pan = 0.0f;
            if (dist > 1.0f) {
                pan = std::atan2(lat, fwd) / kPi;
                if (pan > 0.5f) pan = 0.5f;
                if (pan < -0.5f) pan = -0.5f;
            }
            float volL = 1.0f - pan * 1.4f, volR = 1.0f + pan * 1.4f;
            if (volL > 1) volL = 1;
            if (volL < 0.3f) volL = 0.3f;
            if (volR > 1) volR = 1;
            if (volR < 0.3f) volR = 0.3f;
            gainL = att * volL;
            gainR = att * volR;
        }
        gainL *= v.gain;
        gainR *= v.gain;
        const bool stopping = v.stop.load(std::memory_order_relaxed);
        const uint32_t left = v.frames - v.cursor;
        const uint32_t take = left < frameCount ? left : frameCount;
        for (uint32_t i = 0; i < take; ++i) {
            float s = static_cast<float>(v.pcm[v.cursor + i]) / 32768.0f;
            s *= m0 + mStep * static_cast<float>(i);
            if (stopping) s *= 1.0f - static_cast<float>(i) / static_cast<float>(take);
            out[2 * i + 0] += s * gainL;
            out[2 * i + 1] += s * gainR;
        }
        v.cursor += take;
        if (stopping || v.cursor >= v.frames) v.active.store(false, std::memory_order_release);
    }
    // A soft knee above 0.7 that never passes 1, so layered clips do not clip hard.
    const uint32_t n = 2 * frameCount;
    for (uint32_t i = 0; i < n; ++i) {
        float a = std::fabs(out[i]);
        if (!(a == a)) { out[i] = 0.0f; continue; }
        if (a > 0.7f) {
            a = 0.7f + (a - 0.7f) / (1.0f + (a - 0.7f) / 0.3f);
            out[i] = out[i] < 0.0f ? -a : a;
        }
    }
}

void DataCallback(ma_device* /*dev*/, void* out, const void* /*in*/, ma_uint32 frameCount) {
    if (out) Mix(static_cast<float*>(out), frameCount);
}

// ---- the device (game thread) ----
ma_context* g_ctx = nullptr;
ma_device*  g_dev = nullptr;
bool g_deviceFailed = false;  // one try per session, or per change of the device row

void StopDevice() {
    if (g_dev) { ma_device_uninit(g_dev); delete g_dev; g_dev = nullptr; }  // joins the callback
    if (g_ctx) { ma_context_uninit(g_ctx); delete g_ctx; g_ctx = nullptr; }
    for (Voice& v : g_voices) {
        v.active.store(false, std::memory_order_release);
        v.stop.store(false, std::memory_order_relaxed);
        v.owner = -1;
    }
}

bool EnsureDevice() {
    if (g_dev) return true;
    if (g_deviceFailed) return false;
    const std::string want = CFG::ResolveString(coop::config_registry::rows::voice_output_device);
    auto* ctx = new ma_context();
    if (ma_context_init(nullptr, 0, nullptr, ctx) != MA_SUCCESS) {
        UE_LOGW("hero_voice: ma_context_init failed -- hero voices are silent this session");
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    ma_device_id chosen{};
    bool haveId = false;
    if (!want.empty()) {
        ma_device_info* outs = nullptr;
        ma_uint32 outCount = 0;
        if (ma_context_get_devices(ctx, &outs, &outCount, nullptr, nullptr) == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < outCount; ++i) {
                if (std::strstr(outs[i].name, want.c_str())) { chosen = outs[i].id; haveId = true; break; }
            }
        }
    }
    ma_device_config dc = ma_device_config_init(ma_device_type_playback);
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.sampleRate = kSampleRate;
    dc.dataCallback = &DataCallback;
    if (haveId) dc.playback.pDeviceID = &chosen;
    auto* dev = new ma_device();
    if (ma_device_init(ctx, &dc, dev) != MA_SUCCESS) {
        UE_LOGW("hero_voice: output device did not open -- hero voices are silent this session");
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    if (ma_device_start(dev) != MA_SUCCESS) {
        UE_LOGW("hero_voice: output device did not start -- hero voices are silent this session");
        ma_device_uninit(dev);
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        g_deviceFailed = true;
        return false;
    }
    g_ctx = ctx;
    g_dev = dev;
    UE_LOGI("hero_voice: output running (48 kHz stereo f32)");
    return true;
}

// ---- the clips (game thread) ----
struct SkinClips {
    std::vector<std::unique_ptr<std::vector<int16_t>>> k[kKinds];
    int last[kKinds] = {-1, -1, -1, -1, -1};
};
struct SkinFiles { std::vector<fs::path> k[kKinds]; };
// Both keyed by the lowercase skin name. The index is one listing of the pak folders per session;
// a skin gets a clips entry only when the index names files for it, so a name from the wire that
// no file matches costs one lookup and keeps nothing.
std::unordered_map<std::string, SkinClips> g_clips;
std::unordered_map<std::string, SkinFiles> g_index;
bool g_indexed = false;
std::vector<std::string> g_warmQueue;  // skins whose files are still to load
bool g_deviceWanted = false;           // some loaded skin has a clip
std::minstd_rand g_rng{std::random_device{}()};

uint32_t RdU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t RdU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// RIFF/WAVE, PCM 16-bit, 1 or 2 channels, 8..96 kHz -> mono s16 at 48 kHz with 5 ms fades.
bool LoadWav(const fs::path& path, std::vector<int16_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff len = f.tellg();
    if (len < 44 || static_cast<size_t>(len) > kMaxFileBytes) return false;
    std::vector<uint8_t> b(static_cast<size_t>(len));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(b.data()), len)) return false;
    if (std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0) return false;
    uint16_t tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t* data = nullptr;
    size_t dataBytes = 0;
    size_t at = 12;
    while (at + 8 <= b.size()) {
        const uint8_t* c = b.data() + at;
        size_t sz = RdU32(c + 4);
        if (sz > b.size() - at - 8) sz = b.size() - at - 8;  // a truncated last chunk
        if (std::memcmp(c, "fmt ", 4) == 0 && sz >= 16) {
            tag = RdU16(c + 8);
            ch = RdU16(c + 10);
            rate = RdU32(c + 12);
            bits = RdU16(c + 22);
            if (tag == 0xFFFE && sz >= 26) tag = RdU16(c + 8 + 24);  // extensible: the sub-format
        } else if (std::memcmp(c, "data", 4) == 0) {
            data = c + 8;
            dataBytes = sz;
        }
        at += 8 + sz + (sz & 1);
    }
    if (!data || tag != 1 || bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 96000) return false;
    const size_t inFrames = dataBytes / (2u * ch);
    if (inFrames < 2) return false;
    std::vector<float> mono(inFrames);
    for (size_t i = 0; i < inFrames; ++i) {
        float s = 0;
        for (uint16_t c2 = 0; c2 < ch; ++c2)
            s += static_cast<float>(static_cast<int16_t>(RdU16(data + (i * ch + c2) * 2)));
        mono[i] = s / static_cast<float>(ch);
    }
    size_t outFrames = static_cast<size_t>(static_cast<uint64_t>(inFrames) * kSampleRate / rate);
    if (outFrames > kMaxClipFrames) outFrames = kMaxClipFrames;
    if (outFrames < 2) return false;
    out.resize(outFrames);
    const double step = static_cast<double>(rate) / kSampleRate;
    const size_t fade = std::min<size_t>(kSampleRate / 200, outFrames / 2);
    for (size_t i = 0; i < outFrames; ++i) {
        const double pos = static_cast<double>(i) * step;
        size_t i0 = static_cast<size_t>(pos);
        if (i0 >= inFrames - 1) i0 = inFrames - 2;
        const float fr = static_cast<float>(pos - static_cast<double>(i0));
        float s = mono[i0] + (mono[i0 + 1] - mono[i0]) * fr;
        if (i < fade) s *= static_cast<float>(i) / static_cast<float>(fade);
        if (outFrames - 1 - i < fade) s *= static_cast<float>(outFrames - 1 - i) / static_cast<float>(fade);
        if (s > 32767.f) s = 32767.f;
        if (s < -32768.f) s = -32768.f;
        out[i] = static_cast<int16_t>(s);
    }
    return true;
}

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// The map key of a skin name: lowercase, or empty when the name is not a valid skin name.
std::string Key(const std::string& skin) {
    if (!coop::skins::IsValidSkinName(skin)) return {};
    std::string key = skin;
    for (char& c : key)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return key;
}

// <skin>.<kind>[digits].wav in every pak folder, listed once per session. The iterator is stepped
// with an error code, so a folder that changes under the listing ends it instead of throwing.
void BuildIndex() {
    g_indexed = true;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        std::error_code ec;
        fs::directory_iterator it(fs::path(dir), ec);
        const fs::directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code fe;
            if (!it->is_regular_file(fe) || fe) continue;
            const fs::path p = it->path();
            if (Lower(p.extension().wstring()) != L".wav") continue;
            const std::wstring stem = Lower(p.stem().wstring());  // "<skin>.<kind><n>"
            const size_t dot = stem.rfind(L'.');
            if (dot == std::wstring::npos || dot == 0 || dot > 48) continue;
            std::string skin;
            bool ascii = true;
            for (size_t i = 0; i < dot; ++i) {
                if (stem[i] > 0x7F) { ascii = false; break; }
                skin.push_back(static_cast<char>(stem[i]));
            }
            if (!ascii || !coop::skins::IsValidSkinName(skin)) continue;
            const std::wstring rest = stem.substr(dot + 1);
            for (int k = 0; k < kKinds; ++k) {
                const std::wstring name = kKindName[k];
                if (rest.compare(0, name.size(), name) != 0) continue;
                const std::wstring digits = rest.substr(name.size());
                if (digits.size() > 2 || !std::all_of(digits.begin(), digits.end(),
                                                      [](wchar_t d) { return d >= L'0' && d <= L'9'; }))
                    continue;
                auto& list = g_index[skin].k[k];
                if (list.size() < 64) list.push_back(p);
            }
        }
    }
    UE_LOGI("hero_voice: %d skin(s) have voice clips beside their paks", static_cast<int>(g_index.size()));
}

void QueueWarm(const std::string& key) {
    if (key.empty() || g_clips.count(key)) return;
    if (g_indexed && !g_index.count(key)) return;  // no files for it
    if (std::find(g_warmQueue.begin(), g_warmQueue.end(), key) == g_warmQueue.end())
        g_warmQueue.push_back(key);
}

void LoadSkin(const std::string& key) {
    auto fi = g_index.find(key);
    if (fi == g_index.end() || g_clips.count(key)) return;
    SkinClips& sc = g_clips[key];
    for (int k = 0; k < kKinds; ++k) {
        std::sort(fi->second.k[k].begin(), fi->second.k[k].end());
        for (const fs::path& p : fi->second.k[k]) {
            if (static_cast<int>(sc.k[k].size()) >= kMaxVariants) break;
            auto clip = std::make_unique<std::vector<int16_t>>();
            if (LoadWav(p, *clip)) { sc.k[k].push_back(std::move(clip)); g_deviceWanted = true; }
            else UE_LOGW("hero_voice: a clip of '%s' is not 16-bit PCM WAV -- skipped", key.c_str());
        }
    }
    UE_LOGI("hero_voice: skin '%s' -> %d hurt, %d death, %d jump, %d ragdoll, %d rare hurt clip(s)", key.c_str(),
            static_cast<int>(sc.k[kHurt].size()), static_cast<int>(sc.k[kDeath].size()),
            static_cast<int>(sc.k[kJump].size()), static_cast<int>(sc.k[kRagdoll].size()),
            static_cast<int>(sc.k[kRareHurt].size()));
}

// ---- the detector (game thread). Index kMaxPeers is the own body. ----
constexpr int kLocalIdx = coop::players::kMaxPeers;
struct Body {
    bool    seeded = false;
    uint8_t health = 255;
    bool    unproven = false;  // health has read 255 since the first pose
    int64_t seededAt = 0;
    uint8_t preFull = 255;
    int64_t fullSuspectUntil = 0;
    bool    deadSaid = false;
    int64_t aliveAt = 0;
    bool    inAir = false;
    bool    jumpArmed = false;
    float   airZ = 0;
    int64_t airAt = 0;
    int64_t lastFeedMs = 0;
    int64_t lastMs[kKinds] = {0, 0, 0, 0, 0};
    bool    ragdoll = false;
    uint8_t pending = 0;  // bit per Kind
    bool    teleported = false;
    int64_t lastTeleportMs = 0;
    float   x = 0, y = 0, z = 0;
};
Body g_body[coop::players::kMaxPeers + 1];
std::string g_lastSkin[coop::players::kMaxPeers + 1];
bool    g_installed = false;
int64_t g_lastTickMs = 0;

void Feed(Body& b, const coop::net::PoseSnapshot& pose, bool seated, int64_t unprovenMs) {
    if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z)) return;
    const int64_t now = NowMs();
    if (b.seeded && now - b.lastFeedMs > kPoseGapMs) b = Body{};  // a leave, a rebuilt puppet, a long stall
    if (b.seeded && now - b.lastFeedMs < kTeleportGapMs) {
        const float jx = pose.x - b.x, jy = pose.y - b.y, jz = pose.z - b.z;
        const float j2 = jx * jx + jy * jy + jz * jz;
        const float dtS = static_cast<float>(now - b.lastFeedMs > 1 ? now - b.lastFeedMs : 1) / 1000.0f;
        const float reach = kTeleportSpeedCmS * dtS;
        if (j2 > kTeleportJumpCm * kTeleportJumpCm && j2 > reach * reach) b.teleported = true;
    }
    b.lastFeedMs = now;
    const bool air = (pose.stateBits & coop::net::kStateBitInAir) != 0;
    const bool ragdoll = (pose.stateBits & coop::net::kStateBitRagdoll) != 0;
    b.x = pose.x; b.y = pose.y; b.z = pose.z;
    const uint8_t h = pose.healthFrac;
    if (!b.seeded) {  // the first pose only sets the state
        b.seeded = true;
        b.health = h;
        b.inAir = air;
        b.ragdoll = ragdoll;
        b.unproven = (h == 255);
        b.seededAt = now;
        b.deadSaid = (h == 0);
        return;
    }
    const uint8_t was = b.health;
    b.health = h;
    // A sender packs 255 until its save resolves, so the first drop from a first-pose 255 is the
    // real value arriving, not a hit.
    const bool placeholder = was == 255 && b.unproven && now - b.seededAt < unprovenMs;
    if (h == 0) {
        b.aliveAt = 0;
        if (was != 0) {
            b.unproven = false;
            b.fullSuspectUntil = 0;
            if (!placeholder && !b.deadSaid) b.pending |= 1u << kDeath;
            b.deadSaid = true;  // until health has stayed above zero: a flicker does not die twice
        }
    } else {
        if (b.deadSaid) {
            if (b.aliveAt == 0) b.aliveAt = now;
            else if (now - b.aliveAt > kAliveProofMs) b.deadSaid = false;
        }
        if (h < was) {
            const bool restore = was == 255 && now < b.fullSuspectUntil && h + 1 >= b.preFull;
            b.unproven = false;
            b.fullSuspectUntil = 0;
            if (!placeholder && !restore && was - h >= kHurtSteps) b.pending |= 1u << kHurt;
        } else if (h > was && h == 255) {
            b.preFull = was;
            b.fullSuspectUntil = now + kFullSuspectMs;
        }
    }
    // Going down: the edge into the ragdoll, while alive (a death has its own cue).
    if (ragdoll && !b.ragdoll && h > 0) b.pending |= 1u << kRagdoll;
    b.ragdoll = ragdoll;
    if (air && !b.inAir) {
        b.jumpArmed = !ragdoll && !seated && h > 0;
        b.airZ = pose.z;
        b.airAt = now;
    } else if (air && b.jumpArmed) {
        const int64_t dt = now - b.airAt;
        const float rise = pose.z - b.airZ;
        if (ragdoll || seated || dt > kJumpWindowMs || rise > kJumpRiseMaxCm) {
            b.jumpArmed = false;
        } else if (rise > kJumpRiseCm && dt > 0 &&
                   rise * 1000.0f / static_cast<float>(dt) < kJumpSpeedMaxCmS) {
            b.pending |= 1u << kJump;
            b.jumpArmed = false;
        }
    } else if (!air) {
        b.jumpArmed = false;
    }
    b.inAir = air;
}

// The pose listener: it only records, as the listener contract asks.
void OnPuppetPose(uint8_t slot, const coop::net::PoseSnapshot& pose) {
    if (slot >= coop::players::kMaxPeers) return;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    Feed(g_body[slot], pose, rp && rp->IsSeated(), kUnprovenMs);
}

const std::string& SkinOf(int idx) {
    return idx == kLocalIdx ? coop::local_body::LocalSkinName()
                            : coop::player_handshake::SkinForSlot(idx);
}

// Starts a clip. It never reads a file or opens a device: a skin not loaded yet is queued and
// this one cue stays silent.
// Whether the body's skin has a loaded clip of this kind.
bool HasClip(int idx, Kind kind) {
    const std::string key = Key(SkinOf(idx));
    if (key.empty()) return false;
    const auto it = g_clips.find(key);
    return it != g_clips.end() && !it->second.k[kind].empty();
}

void Play(int idx, Kind kind) {
    const bool local = idx == kLocalIdx;
    const std::string key = Key(SkinOf(idx));
    if (key.empty()) return;
    const Body& b = g_body[idx];
    if (!local) {
        const float dx = b.x - g_lx.load(std::memory_order_relaxed);
        const float dy = b.y - g_ly.load(std::memory_order_relaxed);
        const float dz = b.z - g_lz.load(std::memory_order_relaxed);
        if (!(dx * dx + dy * dy + dz * dz < kRangeCm * kRangeCm)) return;  // out of earshot, or a NaN
    }
    auto it = g_clips.find(key);
    if (it == g_clips.end()) { QueueWarm(key); return; }
    SkinClips& sc = it->second;
    auto& list = sc.k[kind];
    if (list.empty() || !g_dev) return;
    int pick = 0;
    const int n = static_cast<int>(list.size());
    if (n > 1) {
        pick = static_cast<int>(g_rng() % static_cast<unsigned>(n - (sc.last[kind] >= 0 ? 1 : 0)));
        if (sc.last[kind] >= 0 && pick >= sc.last[kind]) ++pick;  // never the same take twice running
    }
    sc.last[kind] = pick;
    const std::vector<int16_t>& clip = *list[pick];
    // One voice per body: its running clip is faded out by the callback, never cut from here.
    for (Voice& v : g_voices)
        if (v.owner == idx && v.active.load(std::memory_order_acquire))
            v.stop.store(true, std::memory_order_relaxed);
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.owner = idx;
        v.pcm = clip.data();
        v.frames = static_cast<uint32_t>(clip.size());
        v.cursor = 0;
        v.spatial = !local;
        v.x = b.x; v.y = b.y; v.z = b.z;
        v.gain = local ? 0.8f : 1.0f;
        v.active.store(true, std::memory_order_release);
        return;
    }
}

// teleport.wav in a pak folder: one clip for every player, looked for once per session.
std::unique_ptr<std::vector<int16_t>> g_teleportClip;
std::atomic<int64_t> g_localTeleportAt{0};  // an own teleport was applied at this time; 0 none
bool g_teleportTried = false;
void LoadTeleportClip() {
    g_teleportTried = true;
    for (const std::wstring& dir : coop::skins::PakDirs()) {
        const fs::path p = fs::path(dir) / L"teleport.wav";
        std::error_code ec;
        if (!fs::is_regular_file(p, ec) || ec) continue;
        auto clip = std::make_unique<std::vector<int16_t>>();
        if (!LoadWav(p, *clip)) { UE_LOGW("hero_voice: teleport.wav is not 16-bit PCM WAV -- skipped"); continue; }
        g_teleportClip = std::move(clip);
        g_deviceWanted = true;
        UE_LOGI("hero_voice: the teleport arrival sound is loaded");
        return;
    }
}

// The arrival sound for body idx, if it landed beside another player.
void PlayTeleport(int idx, int64_t now) {
    Body& b = g_body[idx];
    if (!g_teleportClip || !g_dev || now - b.lastTeleportMs < kTeleportCooldownMs) return;
    bool beside = false;
    for (int j = 0; j <= kLocalIdx && !beside; ++j) {
        const Body& o = g_body[j];
        if (j == idx || !o.seeded || now - o.lastFeedMs > kPoseGapMs) continue;
        const float dx = o.x - b.x, dy = o.y - b.y, dz = o.z - b.z;
        beside = dx * dx + dy * dy + dz * dz < kTeleportNearCm * kTeleportNearCm;
    }
    if (!beside) return;
    const bool local = idx == kLocalIdx;
    if (!local) {
        const float dx = b.x - g_lx.load(std::memory_order_relaxed);
        const float dy = b.y - g_ly.load(std::memory_order_relaxed);
        const float dz = b.z - g_lz.load(std::memory_order_relaxed);
        if (!(dx * dx + dy * dy + dz * dz < kRangeCm * kRangeCm)) return;
    }
    b.lastTeleportMs = now;
    for (Voice& v : g_voices) {
        if (v.active.load(std::memory_order_acquire)) continue;
        v.stop.store(false, std::memory_order_relaxed);
        v.owner = kTeleportOwner + idx;
        v.pcm = g_teleportClip->data();
        v.frames = static_cast<uint32_t>(g_teleportClip->size());
        v.cursor = 0;
        v.spatial = !local;
        v.x = b.x; v.y = b.y; v.z = b.z;
        v.gain = local ? 0.8f : 1.0f;
        v.active.store(true, std::memory_order_release);
        UE_LOGI("hero_voice: teleport arrival sound for body %d", idx);
        return;
    }
}

// A session ended and another began: nothing of the old one is kept, and the folder is listed again.
void ResetSession() {
    StopDevice();  // the callback is joined before any clip is freed
    g_clips.clear();
    g_teleportClip.reset();
    g_teleportTried = false;
    g_index.clear();
    g_indexed = false;
    g_warmQueue.clear();
    g_deviceWanted = false;
    g_deviceFailed = false;
    for (Body& b : g_body) b = Body{};
    for (std::string& s : g_lastSkin) s.clear();
}

}  // namespace

void SubscribeRows() {
    CFG::Subscribe(::coop::config_registry::rows::voice_hero_enabled, &OnEnabledRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_hero_volume, &OnVolumeRow);
    CFG::Subscribe(::coop::config_registry::rows::voice_output_device, &OnDeviceRow);
}

void FeedLocalPose(const coop::net::PoseSnapshot& pose) {
    if (!g_installed) return;
    if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z) ||
        !std::isfinite(pose.yaw))
        return;
    g_lx.store(pose.x, std::memory_order_relaxed);
    g_ly.store(pose.y, std::memory_order_relaxed);
    g_lz.store(pose.z, std::memory_order_relaxed);
    g_lyaw.store(pose.yaw, std::memory_order_relaxed);
    // The pose packs 255 while the vitals do not read; seeding from that would mute the first real hit.
    float hp = 0.f;
    if (!ue_wrap::vitals::Read(ue_wrap::vitals::Field::Health, &hp)) return;
    static bool sSaid = false;
    if (!sSaid) {
        sSaid = true;
        UE_LOGI("hero_voice: own body fed after a real vitals read (h=%u)",
                static_cast<unsigned>(pose.healthFrac));
    }
    Feed(g_body[kLocalIdx], pose, false, kUnprovenLocalMs);
}

void NoteLocalTeleport() { g_localTeleportAt.store(NowMs(), std::memory_order_relaxed); }

void Tick() {
    UE_ASSERT_GAME_THREAD("hero_voice::Tick");
    const int64_t now = NowMs();
    if (!g_installed) {
        g_installed = true;
        EnsureLoaded();
        if (!coop::puppet_events::AddPoseListener(&OnPuppetPose))
            UE_LOGW("hero_voice: the pose listener list is full -- other players' hero voices are silent");
    }
    if (g_lastTickMs != 0 && now - g_lastTickMs > kSessionGapMs) ResetSession();
    g_lastTickMs = now;
    if (g_reopen.exchange(false)) { StopDevice(); g_deviceFailed = false; }  // reopened below
    const bool on = Enabled();
    if (on) {
        // A new or changed skin is queued, then one step per tick: the folder listing, one skin's
        // files, the device. All of it happens when a player appears, not at the first hit.
        for (int i = 0; i <= kLocalIdx; ++i) {
            const std::string& s = SkinOf(i);
            if (s != g_lastSkin[i]) { g_lastSkin[i] = s; QueueWarm(Key(s)); }
        }
        if (!g_teleportTried) {
            LoadTeleportClip();
        } else if (!g_warmQueue.empty()) {
            if (!g_indexed) {
                BuildIndex();
            } else {
                const std::string key = g_warmQueue.back();
                g_warmQueue.pop_back();
                LoadSkin(key);
            }
        } else if (g_deviceWanted && !g_dev && !g_deviceFailed) {
            EnsureDevice();
        }
    }
    for (int i = 0; i <= kLocalIdx; ++i) {
        Body& b = g_body[i];
        if (i == kLocalIdx) {
            const int64_t at = g_localTeleportAt.load(std::memory_order_relaxed);
            if (at != 0 && now - at >= kTeleportSettleMs) {
                g_localTeleportAt.store(0, std::memory_order_relaxed);
                b.teleported = true;
            }
        }
        if (b.teleported) {
            b.teleported = false;
            if (on) PlayTeleport(i, now);
        }
        const uint8_t pend = b.pending;
        if (!pend) continue;
        b.pending = 0;
        if (!on) continue;
        // One cue per tick: a death first, then going down (a skin without those clips falls
        // through to its hurt clip), then a hit, then a jump.
        const Kind kind = (pend & (1u << kDeath)) ? kDeath
                        : ((pend & (1u << kRagdoll)) && HasClip(i, kRagdoll)) ? kRagdoll
                        : (pend & ((1u << kHurt) | (1u << kRagdoll))) ? kHurt : kJump;
        if (kind == kHurt && !(pend & (1u << kHurt)) && !HasClip(i, kHurt)) continue;
        if (now - b.lastMs[kind] < kCooldownMs[kind]) continue;
        b.lastMs[kind] = now;
        const bool rare = kind == kHurt && HasClip(i, kRareHurt) && g_rng() % kRareOneIn == 0;
        Play(i, rare ? kRareHurt : kind);
    }
}

bool Enabled() { EnsureLoaded(); return g_enabled.load(std::memory_order_relaxed); }
float Volume() { EnsureLoaded(); return g_volume.load(std::memory_order_relaxed); }
void PreviewVolume(float v) { EnsureLoaded(); g_volume.store(v, std::memory_order_relaxed); }

}  // namespace coop::hero_voice
