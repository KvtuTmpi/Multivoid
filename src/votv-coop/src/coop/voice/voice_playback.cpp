// coop/voice/voice_playback.cpp -- see coop/voice/voice_playback.h.

#include "coop/voice/voice_playback.h"

#include "coop/voice/mod_volume.h"

#include "ue_wrap/core/log.h"

#include <filesystem>
#include <fstream>
#include <chrono>
#include <cmath>
#include <cstring>

#include <miniaudio.h>
#include <opus.h>

namespace coop::voice {

namespace {

constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 960;       // 20 ms
constexpr int kMaxPlcFrames = 5;         // SVC output_buffer_size: gap compensation cap
constexpr int64_t kTalkTimeoutMs = 250;  // SVC TalkCache
constexpr float kPi = 3.14159265358979f;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// miniaudio playback callback (pUserData = the Playback*); f32 stereo out.
void PlaybackDataCallback(void* dev, void* out, const void* /*in*/, unsigned int frameCount) {
    auto* device = static_cast<ma_device*>(dev);
    auto* self = static_cast<Playback*>(device->pUserData);
    if (!self || !out) return;
    self->MixOutput(static_cast<float*>(out), frameCount);
}

bool Playback::Start(const PlaybackConfig& cfg) {
    if (running_) return true;
    masterVolume_.store(cfg.volume, std::memory_order_relaxed);
    distanceCm_.store(cfg.distanceCm, std::memory_order_relaxed);
    jitterThreshold_ = cfg.jitterThreshold;
    prebufferFrames_ = cfg.prebufferFrames;

    auto* ctx = new ma_context();
    if (ma_context_init(nullptr, 0, nullptr, ctx) != MA_SUCCESS) {
        UE_LOGW("voice_playback: ma_context_init failed");
        delete ctx;
        return false;
    }
    context_ = ctx;

    ma_device_id chosenId{};
    bool haveId = false;
    if (!cfg.device.empty()) {
        ma_device_info* outs = nullptr;
        ma_uint32 outCount = 0;
        if (ma_context_get_devices(ctx, &outs, &outCount, nullptr, nullptr) == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < outCount; ++i) {
                if (std::strstr(outs[i].name, cfg.device.c_str())) {
                    chosenId = outs[i].id;
                    haveId = true;
                    UE_LOGI("voice_playback: device '%s'", outs[i].name);
                    break;
                }
            }
        }
        if (!haveId)
            UE_LOGW("voice_playback: no output device matches '%s' -- using default",
                    cfg.device.c_str());
    }

    ma_device_config dc = ma_device_config_init(ma_device_type_playback);
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.sampleRate = kSampleRate;
    dc.dataCallback = [](ma_device* d, void* o, const void* i, ma_uint32 n) {
        PlaybackDataCallback(d, o, i, n);
    };
    dc.pUserData = this;
    if (haveId) dc.playback.pDeviceID = &chosenId;

    auto* dev = new ma_device();
    if (ma_device_init(ctx, &dc, dev) != MA_SUCCESS) {
        UE_LOGW("voice_playback: ma_device_init(playback) failed -- voice muted locally");
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        context_ = nullptr;
        return false;
    }
    if (ma_device_start(dev) != MA_SUCCESS) {
        UE_LOGW("voice_playback: ma_device_start(playback) failed");
        ma_device_uninit(dev);
        delete dev;
        ma_context_uninit(ctx);
        delete ctx;
        context_ = nullptr;
        return false;
    }
    device_ = dev;
    running_ = true;
    UE_LOGI("voice_playback: output running (48 kHz stereo f32, radius %.0f cm, "
            "jitter %d, prebuffer %d)",
            distanceCm_.load(std::memory_order_relaxed), jitterThreshold_, prebufferFrames_);
    return true;
}

void Playback::Stop() {
    if (!running_) return;
    running_ = false;
    if (device_) {
        auto* dev = static_cast<ma_device*>(device_);
        ma_device_uninit(dev);  // joins the callback; rings are safe to reset after
        delete dev;
        device_ = nullptr;
    }
    if (context_) {
        auto* ctx = static_cast<ma_context*>(context_);
        ma_context_uninit(ctx);
        delete ctx;
        context_ = nullptr;
    }
    for (int i = 0; i < coop::players::kMaxPeers; ++i) ResetSlot(i);
}

void Playback::ResetSlot(int slot) {
    if (slot < 0 || slot >= coop::players::kMaxPeers) return;
    Channel& ch = channels_[slot];
    ch.bufCount = 0;
    ch.flushing = false;
    ch.lastSeq = -1;
    if (ch.decoder) {
        opus_decoder_destroy(static_cast<OpusDecoder*>(ch.decoder));
        ch.decoder = nullptr;
    }
    ch.ringWrite.store(0);
    ch.ringRead.store(0);
    ch.primed.store(false);
    ch.lastFrameMs.store(0);
    ch.whispering.store(false);
    ch.posValid.store(false);
}

void Playback::SetListener(float x, float y, float z, float yawDeg) {
    listenerX_.store(x, std::memory_order_relaxed);
    listenerY_.store(y, std::memory_order_relaxed);
    listenerZ_.store(z, std::memory_order_relaxed);
    listenerYaw_.store(yawDeg, std::memory_order_relaxed);
}

void Playback::SetSpeaker(int slot, float x, float y, float z, bool valid) {
    if (slot < 0 || slot >= coop::players::kMaxPeers) return;
    Channel& ch = channels_[slot];
    ch.posX.store(x, std::memory_order_relaxed);
    ch.posY.store(y, std::memory_order_relaxed);
    ch.posZ.store(z, std::memory_order_relaxed);
    ch.posValid.store(valid, std::memory_order_relaxed);
}

void Playback::SetSlotVolume(int slot, float v) {
    if (slot < 0 || slot >= coop::players::kMaxPeers) return;
    channels_[slot].volume.store(v, std::memory_order_relaxed);
}

float Playback::SlotVolume(int slot) const {
    if (slot < 0 || slot >= coop::players::kMaxPeers) return 1.0f;
    return channels_[slot].volume.load(std::memory_order_relaxed);
}

bool Playback::IsTalking(int slot, bool* whispering) const {
    // `whispering` is written on EVERY return, not only the talking one: an out-param the caller
    // has to pre-initialise to read it safely is one a future caller will not.
    if (whispering) *whispering = false;
    if (slot < 0 || slot >= coop::players::kMaxPeers) return false;
    const Channel& ch = channels_[slot];
    const int64_t last = ch.lastFrameMs.load(std::memory_order_relaxed);
    if (last == 0 || NowMs() - last >= kTalkTimeoutMs) return false;
    if (whispering) *whispering = ch.whispering.load(std::memory_order_relaxed);
    return true;
}

// ---- jitter buffer (the SVC AudioPacketBuffer port; GT only) ----

void Playback::OnFrame(int slot, const coop::net::VoiceFramePayload& f) {
    if (slot < 0 || slot >= coop::players::kMaxPeers || !running_) return;
    Channel& ch = channels_[slot];

    if (jitterThreshold_ <= 0) {
        DeliverInOrder(ch, f);
        return;
    }
    // Stop marker: flag a full drain (deliver everything buffered, in order,
    // then the stop itself resets the stream state).
    if ((f.flags & coop::net::kVoiceFlagStop) != 0) ch.flushing = true;

    // In-order fast path: empty buffer + exactly-next (or first) seq.
    if (ch.bufCount == 0 && !ch.flushing &&
        (ch.lastSeq < 0 || static_cast<int64_t>(f.seq) == ch.lastSeq + 1)) {
        DeliverInOrder(ch, f);
        return;
    }
    // Insert sorted by seq (drop if full pre-pop fails -- shouldn't happen).
    if (ch.bufCount >= 16) {
        DeliverInOrder(ch, ch.buf[0]);  // pop oldest (accept the gap)
        std::memmove(&ch.buf[0], &ch.buf[1], sizeof(ch.buf[0]) * (--ch.bufCount));
    }
    int at = ch.bufCount;
    while (at > 0 && ch.buf[at - 1].seq > f.seq) --at;
    std::memmove(&ch.buf[at + 1], &ch.buf[at], sizeof(ch.buf[0]) * (ch.bufCount - at));
    ch.buf[at] = f;
    ++ch.bufCount;

    // Past the threshold (or flushing): deliver from the front.
    while (ch.bufCount > 0 && (ch.flushing || ch.bufCount > jitterThreshold_)) {
        coop::net::VoiceFramePayload head = ch.buf[0];
        std::memmove(&ch.buf[0], &ch.buf[1], sizeof(ch.buf[0]) * (--ch.bufCount));
        DeliverInOrder(ch, head);
    }
    if (ch.bufCount == 0) ch.flushing = false;
}

void Playback::TickDecode() {
    if (!running_) return;
    // The jitter buffer delivers eagerly from OnFrame; this drain covers the
    // threshold residue when a burst pauses (deliver aged frames so a short
    // utterance under the threshold still plays out).
    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        Channel& ch = channels_[slot];
        if (ch.bufCount == 0) continue;
        const int64_t last = ch.lastFrameMs.load(std::memory_order_relaxed);
        // No new frame for ~100 ms but residue buffered: drain it.
        if (last != 0 && NowMs() - last > 100) {
            while (ch.bufCount > 0) {
                coop::net::VoiceFramePayload head = ch.buf[0];
                std::memmove(&ch.buf[0], &ch.buf[1], sizeof(ch.buf[0]) * (--ch.bufCount));
                DeliverInOrder(ch, head);
            }
            ch.flushing = false;
        }
    }
}

// ---- seq handling + decode (the SVC AudioChannel port; GT only) ----

void Playback::DeliverInOrder(Channel& ch, const coop::net::VoiceFramePayload& f) {
    if ((f.flags & coop::net::kVoiceFlagStop) != 0 || f.opusLen == 0) {
        // Burst end: reset stream state; the decoder starts the next burst fresh.
        ch.lastSeq = -1;
        if (ch.decoder)
            opus_decoder_ctl(static_cast<OpusDecoder*>(ch.decoder), OPUS_RESET_STATE);
        // A radio burst ends with the sender letting go of the key: the click on every radio that carried it.
        if (ch.radioBurst) {
            bool cross = false;
            if (RadioAudible(ch.radioByte.load(std::memory_order_relaxed), &cross) && !cross)
                PlayRadioClip(kRadioRelease, 0.7f);
            ch.radioBurst = false;
        }
        return;
    }
    if (!ch.decoder) {
        int err = 0;
        ch.decoder = opus_decoder_create(kSampleRate, 1, &err);
        if (!ch.decoder || err != OPUS_OK) {
            ch.decoder = nullptr;
            return;
        }
    }
    const int64_t seq = static_cast<int64_t>(f.seq);
    if (ch.lastSeq >= 0 && seq <= ch.lastSeq) {
        // A HUGE backward jump is the u32 wire seq wrapping (or a sender stream reset that lost its
        // stop marker) -- a new burst, not a late duplicate. Reset the stream state and decode this
        // frame fresh.
        if (ch.lastSeq - seq <= (int64_t{1} << 30)) return;  // dupe / too-late reorder
        ch.lastSeq = -1;
        opus_decoder_ctl(static_cast<OpusDecoder*>(ch.decoder), OPUS_RESET_STATE);
    }
    if (ch.lastSeq >= 0) {
        const int64_t gap = seq - (ch.lastSeq + 1);
        if (gap > 0 && gap <= kMaxPlcFrames) {
            // Opus PLC for the missing frames.
            int16_t plc[kFrameSamples];
            for (int64_t i = 0; i < gap; ++i) {
                const int n = opus_decode(static_cast<OpusDecoder*>(ch.decoder), nullptr, 0,
                                          plc, kFrameSamples, 0);
                if (n > 0) PushPcm(ch, plc, n);
            }
        } else if (gap > kMaxPlcFrames) {
            opus_decoder_ctl(static_cast<OpusDecoder*>(ch.decoder), OPUS_RESET_STATE);
        }
    }
    ch.lastSeq = seq;

    int16_t pcm[kFrameSamples];
    const int n = opus_decode(static_cast<OpusDecoder*>(ch.decoder), f.opus, f.opusLen,
                              pcm, kFrameSamples, 0);
    if (n <= 0) return;
    PushPcm(ch, pcm, n);

    ch.whispering.store((f.flags & coop::net::kVoiceFlagWhisper) != 0,
                        std::memory_order_relaxed);
    // The radio: the frame's own word, and the key-down click at the start of a burst (a burst whose stop marker
    // was lost ends by silence).
    const bool isRadio = (f.flags & coop::net::kVoiceFlagRadio) != 0;
    const int64_t nowMs = NowMs();
    if (nowMs - ch.lastFrameMs.load(std::memory_order_relaxed) > 300) ch.radioBurst = false;
    ch.radioByte.store(isRadio ? f.radio : 0, std::memory_order_relaxed);
    ch.radio.store(isRadio, std::memory_order_relaxed);
    if (isRadio && !ch.radioBurst) {
        bool cross = false;
        const bool audible = RadioAudible(f.radio, &cross);
        if (audible && !cross) PlayRadioClip(kRadioPress, 0.7f);
        UE_LOGI("voice_playback: radio burst in on ch %d (static %d, dim %d) -- %s", coop::net::RadioChannelOf(f.radio),
                coop::net::RadioStaticOf(f.radio), coop::net::RadioDimOf(f.radio),
                !audible ? "not heard (no set, off, or another channel)" : cross ? "heard as lost-comms static" : "heard");
    }
    ch.radioBurst = isRadio;
    ch.lastFrameMs.store(nowMs, std::memory_order_relaxed);
}

// ---- the hand-held radio ----

bool Playback::RadioAudible(uint8_t radioByte, bool* crossDim) const {
    if (!radioOn_.load(std::memory_order_relaxed)) return false;
    if (radioGain_.load(std::memory_order_relaxed) <= 0.0f) return false;
    if (coop::net::RadioChannelOf(radioByte) != radioChannel_.load(std::memory_order_relaxed)) return false;
    if (crossDim) *crossDim = coop::net::RadioDimOf(radioByte) != radioDim_.load(std::memory_order_relaxed);
    return true;
}

void Playback::SetRadioListen(bool on, uint8_t channel, uint8_t dim, float gain, uint8_t staticLvl) {
    radioOn_.store(on, std::memory_order_relaxed);
    radioChannel_.store(channel, std::memory_order_relaxed);
    radioDim_.store(dim, std::memory_order_relaxed);
    radioGain_.store(gain < 0 ? 0 : (gain > 1 ? 1 : gain), std::memory_order_relaxed);
    radioStatic_.store(staticLvl > 3 ? 3 : staticLvl, std::memory_order_relaxed);
}

void Playback::PlayRadioClip(RadioClip clip, float gain) {
    if (clip < 0 || clip >= kRadioClipCount || clip == kRadioLost) return;
    radioClipGain_[clip].store(gain, std::memory_order_relaxed);
    radioClipPos_[clip].store(0, std::memory_order_release);
}

void Playback::LoadRadioClips(const std::vector<std::wstring>& dirs) {
    if (running_) return;   // the mixer reads the clips without a lock
    static const wchar_t* const kNames[kRadioClipCount] = {L"radio.ptt_press.wav", L"radio.ptt_release.wav",
                                                           L"radio.low_battery.wav", L"radio.lost_static.wav"};
    for (int c = 0; c < kRadioClipCount; ++c) {
        radioClipPos_[c].store(-1, std::memory_order_relaxed);
        if (!radioClips_[c].empty()) continue;
        for (const std::wstring& dir : dirs) {
            std::ifstream f(std::filesystem::path(dir) / kNames[c], std::ios::binary | std::ios::ate);
            if (!f) continue;
            const std::streamoff len = f.tellg();
            if (len < 44 || len > 8 * 1024 * 1024) continue;
            std::vector<uint8_t> b(static_cast<size_t>(len));
            f.seekg(0);
            if (!f.read(reinterpret_cast<char*>(b.data()), len)) continue;
            // The pack's own converter writes 48 kHz mono 16-bit PCM; anything else is skipped, not resampled.
            auto u16 = [&](size_t at) { return static_cast<uint32_t>(b[at] | (b[at + 1] << 8)); };
            auto u32 = [&](size_t at) { return u16(at) | (u16(at + 2) << 16); };
            if (std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0) continue;
            bool fmtOk = false;
            for (size_t at = 12; at + 8 <= b.size();) {
                size_t sz = u32(at + 4);
                if (sz > b.size() - at - 8) sz = b.size() - at - 8;
                if (std::memcmp(b.data() + at, "fmt ", 4) == 0 && sz >= 16)
                    fmtOk = u16(at + 8) == 1 && u16(at + 10) == 1 && u32(at + 12) == 48000 && u16(at + 22) == 16;
                if (std::memcmp(b.data() + at, "data", 4) == 0 && fmtOk) {
                    radioClips_[c].resize(sz / 2);
                    std::memcpy(radioClips_[c].data(), b.data() + at + 8, radioClips_[c].size() * 2);
                    break;
                }
                at += 8 + sz + (sz & 1);
            }
            if (!radioClips_[c].empty()) break;
        }
    }
}

void Playback::PushPcm(Channel& ch, const int16_t* samples, int count) {
    const uint64_t write = ch.ringWrite.load(std::memory_order_relaxed);
    const uint64_t read = ch.ringRead.load(std::memory_order_acquire);
    const uint64_t free = Channel::kRingSamples - (write - read);
    if (static_cast<uint64_t>(count) > free) return;  // overrun: drop (jitter-buffer-grade loss)
    for (int i = 0; i < count; ++i)
        ch.ring[(write + i) % Channel::kRingSamples] = samples[i];
    ch.ringWrite.store(write + count, std::memory_order_release);
    // Prebuffer: start the mixer only once ~100 ms is queued (SVC's silence
    // pre-fill equivalent -- absorbs network jitter without mid-word gaps).
    if (!ch.primed.load(std::memory_order_relaxed) &&
        (write + count - read) >= static_cast<uint64_t>(prebufferFrames_ * kFrameSamples)) {
        ch.primed.store(true, std::memory_order_release);
    }
}

// ---- the mixer (miniaudio callback thread) ----

void Playback::MixOutput(float* out, uint32_t frameCount) {
    std::memset(out, 0, sizeof(float) * 2 * frameCount);
    const float lx = listenerX_.load(std::memory_order_relaxed);
    const float ly = listenerY_.load(std::memory_order_relaxed);
    const float lz = listenerZ_.load(std::memory_order_relaxed);
    const float yawRad = listenerYaw_.load(std::memory_order_relaxed) * kPi / 180.0f;
    const float master = masterVolume_.load(std::memory_order_relaxed);
    // The walkie's level on this machine (Kam 12-12 "too loud"): the game's master and effects sliders times the
    // player's own "Walkie / radio" slider (mod_volume), on the voices heard over it and on its own clips.
    const float radioLevel = coop::mod_volume::Gain(coop::mod_volume::Group::Radio);
    // The session's range (0 = unlimited), read once per block; never resolved here.
    const float range = distanceCm_.load(std::memory_order_relaxed);
    bool lostComms = false;

    for (int slot = 0; slot < coop::players::kMaxPeers; ++slot) {
        Channel& ch = channels_[slot];
        if (!ch.primed.load(std::memory_order_acquire)) continue;
        const uint64_t write = ch.ringWrite.load(std::memory_order_acquire);
        const uint64_t read = ch.ringRead.load(std::memory_order_relaxed);
        const uint64_t avail = write - read;
        if (avail == 0) {
            // Underrun: re-prebuffer before this channel speaks again.
            ch.primed.store(false, std::memory_order_release);
            continue;
        }

        // Spatial params once per callback block (~10 ms).
        float gainL = 1.0f, gainR = 1.0f;
        if (ch.posValid.load(std::memory_order_relaxed)) {
            const float dx = ch.posX.load(std::memory_order_relaxed) - lx;
            const float dy = ch.posY.load(std::memory_order_relaxed) - ly;
            const float dz = ch.posZ.load(std::memory_order_relaxed) - lz;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            // The range, four cases. range > 0, speaking: maxDist = range, the vertical fade
            // spans range * kVerticalFadeRatio. range > 0, whispering: maxDist = range / 2 and
            // the same fade (a whisper halves the reach, not the fade). range == 0 (unlimited),
            // speaking: no attenuation and no fade. range == 0, whispering: as under the row's
            // default range, so a whisper stays local on a server with global voice.
            const bool whispering = ch.whispering.load(std::memory_order_relaxed);
            float att = 1.0f;    // SVC AL_LINEAR_DISTANCE: 1 - dist / maxDist
            float vfade = 1.0f;  // SVC vertical fade: 1 - |dz| / fade
            if (range > 0.0f || whispering) {
                const float base = range > 0.0f ? range : DefaultRangeCm();
                const float maxDist = whispering ? base * 0.5f : base;
                att = 1.0f - dist / maxDist;
                if (att < 0) att = 0;
                if (att > 1) att = 1;
                vfade = 1.0f - std::fabs(dz) / (base * kVerticalFadeRatio);
                if (vfade < 0) vfade = 0;
            }
            // SVC REDUCED-mode pan: lateral/forward in listener space (UE:
            // yaw 0 = +X, right = (-sin yaw, cos yaw)).
            const float fwd = dx * std::cos(yawRad) + dy * std::sin(yawRad);
            const float lat = -dx * std::sin(yawRad) + dy * std::cos(yawRad);
            float pan = 0.0f;
            if (dist > 1.0f) {
                pan = std::atan2(lat, fwd) / kPi;  // [-1, 1]
                if (pan > 0.5f) pan = 0.5f;        // SVC clamps to +-0.5
                if (pan < -0.5f) pan = -0.5f;
            }
            float volL = 1.0f - pan * 1.4f;
            float volR = 1.0f + pan * 1.4f;
            if (volL > 1) volL = 1;
            if (volL < 0.3f) volL = 0.3f;
            if (volR > 1) volR = 1;
            if (volR < 0.3f) volR = 0.3f;
            const float g = att * vfade;
            gainL = g * volL;
            gainR = g * volR;
        }
        // The radio path: a frame sent over a radio, heard on this player's own, wherever the speaker stands. It
        // takes over only where it is louder than the speaker's plain voice, so someone beside you still sounds
        // like themselves.
        bool viaRadio = false;
        float noiseAmp = 0.0f, voiceCut = 1.0f;
        if (ch.radio.load(std::memory_order_relaxed)) {
            const uint8_t rb = ch.radioByte.load(std::memory_order_relaxed);
            bool cross = false;
            if (RadioAudible(rb, &cross)) {
                if (cross) {
                    lostComms = true;
                } else {
                    const float rg = radioGain_.load(std::memory_order_relaxed);
                    if (rg > (gainL > gainR ? gainL : gainR)) {
                        viaRadio = true;
                        gainL = gainR = rg * radioLevel;
                        const uint8_t mine = radioStatic_.load(std::memory_order_relaxed);
                        const uint8_t st = coop::net::RadioStaticOf(rb) > mine ? coop::net::RadioStaticOf(rb) : mine;
                        // Kam 12-12: "the Radio Static ... should be 60% less loud than the person talking when MIC
                        // is locked open or being used". The static bed follows the speaker's voice (0.4 x its level,
                        // set per sample below); only a dying battery's static adds on top of it, as before.
                        static const float kLowBattery[4] = {0.0f, 0.045f, 0.125f, 0.265f};
                        noiseAmp = kLowBattery[st];
                        voiceCut = 1.0f - 0.2f * static_cast<float>(st);
                    }
                }
            }
        }
        const float vol = master * ch.volume.load(std::memory_order_relaxed);
        gainL *= vol;
        gainR *= vol;

        const uint32_t take =
            avail < frameCount ? static_cast<uint32_t>(avail) : frameCount;
        for (uint32_t i = 0; i < take; ++i) {
            float s =
                static_cast<float>(ch.ring[(read + i) % Channel::kRingSamples]) / 32768.0f;
            if (viaRadio) {
                // A cheap walkie speaker (Kam 12-10: "sounds too clean"): 650 Hz high-pass twice, 2.3 kHz low-pass
                // three times, driven hard into a clipper, then a lo-fi crunch (held to 8 kHz, 5-bit steps), with
                // hiss that never goes fully quiet.
                float hp = 0.9407f * (ch.fHp + s - ch.fHpIn);
                ch.fHpIn = s;
                ch.fHp = hp;
                const float hp2 = 0.9407f * (ch.fHp2 + hp - ch.fHp2In);
                ch.fHp2In = hp;
                ch.fHp2 = hp2;
                ch.fLp1 += 0.262f * (hp2 - ch.fLp1);
                ch.fLp2 += 0.262f * (ch.fLp1 - ch.fLp2);
                ch.fLp3 += 0.262f * (ch.fLp2 - ch.fLp3);
                float d = ch.fLp3 * 9.0f;
                d = d / (1.0f + std::fabs(d));
                if (d > 0.7f) d = 0.7f; else if (d < -0.7f) d = -0.7f;
                if (ch.holdN == 0) { ch.fHold = std::round(d * 16.0f) / 16.0f; ch.holdN = 6; }
                --ch.holdN;
                d = ch.fHold * 1.25f * voiceCut;
                // The voice's level: mean square, fast attack (~5 ms) and slow release (~400 ms) so the bed does not
                // pump between words. Uniform noise of amplitude a has RMS a / sqrt(3), so a = 0.4 * sqrt(3) * RMS
                // puts the static bed at 0.4 x the voice (both take the same gain below).
                const float sq = d * d;
                ch.fVoiceMs += (sq > ch.fVoiceMs ? 0.0042f : 0.000052f) * (sq - ch.fVoiceMs);
                constexpr float kBedOfVoice = 0.0f;  // Kam 12-13: "a HISSING sound ... get rid of it": no hiss bed; a dying battery still adds static
                const float bed = kBedOfVoice * std::sqrt(ch.fVoiceMs);
                radioNoise_ ^= radioNoise_ << 13; radioNoise_ ^= radioNoise_ >> 17; radioNoise_ ^= radioNoise_ << 5;
                s = d + (bed + noiseAmp) * (static_cast<float>(radioNoise_ & 0xFFFF) / 32768.0f - 1.0f);
            }
            out[2 * i + 0] += s * gainL;
            out[2 * i + 1] += s * gainR;
        }
        ch.ringRead.store(read + take, std::memory_order_release);
        // (take < frameCount leaves silence for the tail -- the underrun
        // re-prime triggers on the next callback when avail hits 0.)
    }

    // The radio's own sounds: the one-shots, and the lost-comms static looped while a burst on this channel comes
    // from another dimension.
    for (int c = 0; c < kRadioClipCount; ++c) {
        const std::vector<int16_t>& clip = radioClips_[c];
        if (clip.empty()) continue;
        int64_t pos = radioClipPos_[c].load(std::memory_order_acquire);
        const int64_t loaded = pos;
        float g = master * radioLevel;
        if (c == kRadioLost) {
            if (!lostComms) { radioClipPos_[c].store(-1, std::memory_order_relaxed); continue; }
            if (pos < 0) pos = 0;
            g *= 0.5f * radioGain_.load(std::memory_order_relaxed);
        } else {
            if (pos < 0) continue;
            g *= radioClipGain_[c].load(std::memory_order_relaxed);
        }
        for (uint32_t i = 0; i < frameCount; ++i) {
            if (pos >= static_cast<int64_t>(clip.size())) {
                if (c != kRadioLost) { pos = -1; break; }
                pos = 0;
            }
            const float s = static_cast<float>(clip[static_cast<size_t>(pos++)]) / 32768.0f * g;
            out[2 * i + 0] += s;
            out[2 * i + 1] += s;
        }
        // A one-shot the game thread re-armed during this block keeps its restart.
        int64_t expect = loaded;
        radioClipPos_[c].compare_exchange_strong(expect, pos, std::memory_order_release, std::memory_order_relaxed);
    }

    // Soft clip.
    const uint32_t n = 2 * frameCount;
    for (uint32_t i = 0; i < n; ++i) {
        if (out[i] > 1.0f) out[i] = 1.0f;
        else if (out[i] < -1.0f) out[i] = -1.0f;
    }
}

std::vector<std::string> Playback::EnumerateDevices() {
    std::vector<std::string> names;
    ma_context ctx;
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS) return names;
    ma_device_info* outs = nullptr;
    ma_uint32 outCount = 0;
    if (ma_context_get_devices(&ctx, &outs, &outCount, nullptr, nullptr) == MA_SUCCESS) {
        names.reserve(outCount);
        for (ma_uint32 i = 0; i < outCount; ++i) names.emplace_back(outs[i].name);
    }
    ma_context_uninit(&ctx);
    return names;
}

}  // namespace coop::voice
