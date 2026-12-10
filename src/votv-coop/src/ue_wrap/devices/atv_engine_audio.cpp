// ue_wrap/devices/atv_engine_audio.cpp -- see ue_wrap/devices/atv_engine_audio.h.

#include "ue_wrap/devices/atv_engine_audio.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"

#include <cstdint>

namespace ue_wrap::atv_engine_audio {
namespace {

namespace R = reflection;

constexpr float kIdleVolume = 0.12f;  // the mod's own floor: the game's timeline gives 0 at rest
constexpr float kFullVolume = 0.5f;   // the top of the game's throttle volume
constexpr float kIdlePitch  = 0.5f;   // the game's throttle pitch range
constexpr float kFullPitch  = 1.0f;

R::InstanceOffset s_loopOff{L"audio_car_drive_loop"};
R::InstanceOffset s_startOff{L"audio_car_start_cue"};
R::InstanceOffset s_stopOff{L"audio_car_stop"};
R::InstanceOffset s_exhaustOff{L"eff_atvExhaust"};
R::InstanceOffset s_volPropOff{L"VolumeMultiplier"};  // the audio component's own, asked with the loop component
R::InstanceOffset s_pitchPropOff{L"PitchMultiplier"};

void* Comp(void* atv, R::InstanceOffset& off) {
    if (!atv || !R::IsLive(atv)) return nullptr;
    const int32_t o = off.Of(atv);
    if (o < 0) return nullptr;
    void* const c = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(atv) + o);
    return c && R::IsLive(c) ? c : nullptr;
}

bool SetActive(void* comp, bool value) {
    void* const fn = comp ? R::FindDispatchFunctionCached(R::ClassOf(comp), L"SetActive") : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<bool>(L"bNewActive", value);
    f.Set<bool>(L"bReset", true);
    return ue_wrap::Call(comp, f);
}

bool CallFloat(void* comp, const wchar_t* fnName, const wchar_t* param, float v) {
    void* const fn = comp ? R::FindDispatchFunctionCached(R::ClassOf(comp), fnName) : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid() || !f.Set<float>(param, v)) return false;
    return ue_wrap::Call(comp, f);
}

// A function of `obj` that takes nothing and returns a bool. False on any miss.
bool CallBool(void* obj, const wchar_t* fnName) {
    void* const fn = obj ? R::FindDispatchFunctionCached(R::ClassOf(obj), fnName) : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && ue_wrap::Call(obj, f) && f.Get<bool>(L"ReturnValue");
}

bool ReadFloat(void* obj, R::InstanceOffset& off, float& out) {
    const int32_t o = off.Of(obj);
    if (o < 0) return false;
    out = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(obj) + o);
    return true;
}

}  // namespace

bool Start(void* atv, Saved& saved) {
    void* const loop = Comp(atv, s_loopOff);
    if (!loop) {
        static bool sSaid = false;
        if (!sSaid) { sSaid = true;
            UE_LOGW("atv: engine sound -- audio_car_drive_loop did not resolve; a driven mirror stays silent"); }
        return false;
    }
    saved = Saved{};
    saved.valid = ReadFloat(loop, s_volPropOff, saved.volume) && ReadFloat(loop, s_pitchPropOff, saved.pitch);
    if (!SetActive(loop, true)) {
        static bool sSaid = false;
        if (!sSaid) { sSaid = true;
            UE_LOGW("atv: engine sound -- SetActive did not dispatch on the loop; a driven mirror stays silent"); }
        return false;
    }
    SetActive(Comp(atv, s_startOff), true);
    SetActive(Comp(atv, s_exhaustOff), true);
    static bool sLogged = false;
    if (!sLogged) { sLogged = true; UE_LOGI("atv: engine sound -- a mirror's engine started from the wire"); }
    return true;
}

void SetLoad(void* atv, float load) {
    void* const loop = Comp(atv, s_loopOff);
    if (!loop) return;
    if (!(load > 0.f)) load = 0.f;
    if (load > 1.f) load = 1.f;
    CallFloat(loop, L"SetVolumeMultiplier", L"NewVolumeMultiplier", kIdleVolume + (kFullVolume - kIdleVolume) * load);
    CallFloat(loop, L"SetPitchMultiplier", L"NewPitchMultiplier", kIdlePitch + (kFullPitch - kIdlePitch) * load);
}

void Stop(void* atv, const Saved& saved, bool stopCue) {
    if (void* const loop = Comp(atv, s_loopOff)) {
        SetActive(loop, false);
        if (saved.valid) {
            CallFloat(loop, L"SetVolumeMultiplier", L"NewVolumeMultiplier", saved.volume);
            CallFloat(loop, L"SetPitchMultiplier", L"NewPitchMultiplier", saved.pitch);
        }
    }
    SetActive(Comp(atv, s_startOff), false);
    SetActive(Comp(atv, s_exhaustOff), false);
    if (stopCue) SetActive(Comp(atv, s_stopOff), true);
}

bool LoopActive(void* atv) {
    return CallBool(Comp(atv, s_loopOff), L"IsActive");
}

void Reassert(void* atv) {
    SetActive(Comp(atv, s_loopOff), true);
    SetActive(Comp(atv, s_exhaustOff), true);
}

bool Lights(void* atv) {
    static R::InstanceOffset sOff{L"lights"};
    if (!atv || !R::IsLive(atv)) return false;
    const int32_t o = sOff.Of(atv);
    return o >= 0 && *reinterpret_cast<const bool*>(static_cast<const uint8_t*>(atv) + o);
}

bool SetLights(void* atv, bool on) {
    static R::InstanceOffset sOff{L"lights"};
    if (!atv || !R::IsLive(atv)) return false;
    const int32_t o = sOff.Of(atv);
    void* const fn = R::FindDispatchFunctionCached(R::ClassOf(atv), L"upd lights");
    if (o < 0 || !fn) {
        static bool sSaid = false;
        if (!sSaid) { sSaid = true; UE_LOGW("atv: lights -- the flag or its update did not resolve; a mirror's lamps stay as they are"); }
        return false;
    }
    *reinterpret_cast<bool*>(static_cast<uint8_t*>(atv) + o) = on;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && ue_wrap::Call(atv, f);
}

bool IsDown(void* atv) {
    return atv && R::IsLive(atv) && CallBool(atv, L"isDown");
}

}  // namespace ue_wrap::atv_engine_audio
