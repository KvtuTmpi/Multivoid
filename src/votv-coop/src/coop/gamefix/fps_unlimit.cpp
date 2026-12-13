// coop/gamefix/fps_unlimit.cpp -- see coop/gamefix/fps_unlimit.h.

#include "coop/gamefix/fps_unlimit.h"

#include "coop/text/utf8_codec.h"
#include "l10n/l10n.h"
#include "ui/multiplayer_menu.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/ftext_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"

#include <cstdint>
#include <string>

namespace coop::gamefix::fps_unlimit {
namespace {

namespace R  = ue_wrap::reflection;
namespace FT = ue_wrap::ftext_utils;

constexpr int32_t kMaxCap = 360;             // the highest cap the slider offers (the game's was 120)
constexpr int32_t kUnlimited = kMaxCap + 1;  // the step above it: no cap, saved as the game's own 0
constexpr float   kDragFloor = 1.f;          // the slider's own minimum, so a drag never reaches 0
constexpr uint8_t kVarInt = 2;               // enum_settingsVariableType: the int rows
constexpr int32_t kIndexFps = 0;             // save_settings_C.fps among the int rows' indexes
constexpr uint32_t kScanEvery = 32;          // frames between looks for a row not found yet

R::InstanceOffset g_offSettings{L"umg_settings"};          // ui_menu_C -> ui_settings_C
R::InstanceOffset g_offSliders{L"sliders"};                // ui_settings_C -> its uicomp_settingsSlot_C rows
R::InstanceOffset g_offLoaded{L"loadedSettingsObject"};    // ui_settings_C -> save_settings_C
R::InstanceOffset g_offVariable{L"variable"};              // a row's kind
R::InstanceOffset g_offVarIndex{L"variableIndex"};         // its index within the kind
R::InstanceOffset g_offMaxInt{L"max_int"};                 // its top, which `set` copies onto the slider
R::InstanceOffset g_offSlider{L"slider_slider"};
R::InstanceOffset g_offTextBox{L"textbox_value"};
R::InstanceOffset g_offFps{L"fps"};                        // save_settings_C.fps, "t.maxfps <fps>"
R::InstanceOffset g_offMin{L"MinValue"};                   // USlider
R::InstanceOffset g_offMax{L"MaxValue"};
R::InstanceOffset g_offValue{L"Value"};

ue_wrap::CachedObjRef g_slot;      // the FPS row
void*    g_slotSettings = nullptr; // the settings widget it was found in (identity only)
uint32_t g_frames = 0;
uint32_t g_unlimited = 0;          // times the row was set to no cap, for the log

template <class T>
T* At(void* obj, int32_t off) {
    return reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + off);
}

void* SliderFn(const wchar_t* name) {
    void* c = R::FindClass(L"Slider");
    return c ? R::FindFunction(c, name) : nullptr;
}

bool CallSlider(void* slider, void* fn, float v) {
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && f.Set<float>(L"InValue", v) && ue_wrap::Call(slider, f);
}

bool SetMin(void* slider, float v) {
    static void* fn = SliderFn(L"SetMinValue");
    return CallSlider(slider, fn, v);
}
bool SetMax(void* slider, float v) {
    static void* fn = SliderFn(L"SetMaxValue");
    return CallSlider(slider, fn, v);
}
bool SetValue(void* slider, float v) {
    static void* fn = SliderFn(L"SetValue");
    return CallSlider(slider, fn, v);
}

// The row's value box reads "Unlimited", in the player's language.
void LabelUnlimited(void* box) {
    static void* fn = [] {
        void* c = R::FindClass(L"EditableTextBox");
        return c ? R::FindFunction(c, L"SetText") : nullptr;
    }();
    if (!fn) return;
    const std::wstring text = coop::text::FromUtf8Lossy(l10n::T("Unlimited"));
    unsigned char ftext[FT::kFTextSize]{};
    if (!FT::MintFText(text.c_str(), ftext)) return;
    ue_wrap::ParamFrame f(fn);
    if (f.valid() && f.SetRaw(L"InText", ftext, static_cast<int32_t>(sizeof(ftext)))) ue_wrap::Call(box, f);
}

// The settings widget's FPS row: the int row of index 0 among the rows its construct gathered.
void* FindFpsSlot(void* settings) {
    const int32_t off = g_offSliders.Of(settings);
    if (off < 0) return nullptr;
    struct Array {
        void**  data;
        int32_t num;
        int32_t max;
    };
    const Array* a = At<const Array>(settings, off);
    if (!a->data || a->num <= 0 || a->num > a->max) return nullptr;
    for (int32_t i = 0; i < a->num; ++i) {
        void* s = a->data[i];
        if (!s) continue;
        const int32_t ov = g_offVariable.Of(s);
        const int32_t oi = g_offVarIndex.Of(s);
        if (ov < 0 || oi < 0) continue;
        if (*At<uint8_t>(s, ov) == kVarInt && *At<int32_t>(s, oi) == kIndexFps) return s;
    }
    return nullptr;
}

}  // namespace

void Tick() {
    ++g_frames;
    void* menu = coop::multiplayer_menu::GamemodeMenu();
    if (!menu) return;
    const int32_t os = g_offSettings.Of(menu);
    if (os < 0) return;
    void* settings = *At<void*>(menu, os);  // a widget the live menu holds
    if (!settings) return;

    void* slot = g_slotSettings == settings ? g_slot.Get() : nullptr;
    if (!slot) {
        if (g_frames % kScanEvery != 0) return;
        slot = FindFpsSlot(settings);
        if (!slot) return;
        g_slot.Set(slot);
        g_slotSettings = settings;
        UE_LOGI("gamefix[fps_unlimit]: the FPS row %p found; slider 1..%d, %d = no cap (fps 0)", slot, kMaxCap,
                kUnlimited);
    }

    const int32_t oMaxInt = g_offMaxInt.Of(slot);
    const int32_t oSlider = g_offSlider.Of(slot);
    const int32_t oBox = g_offTextBox.Of(slot);
    const int32_t oLoaded = g_offLoaded.Of(settings);
    if (oMaxInt < 0 || oSlider < 0 || oBox < 0 || oLoaded < 0) return;
    void* slider = *At<void*>(slot, oSlider);
    void* box = *At<void*>(slot, oBox);
    void* save = *At<void*>(settings, oLoaded);
    if (!slider || !box || !save) return;
    const int32_t oMin = g_offMin.Of(slider);
    const int32_t oMax = g_offMax.Of(slider);
    const int32_t oValue = g_offValue.Of(slider);
    const int32_t oFps = g_offFps.Of(save);
    if (oMin < 0 || oMax < 0 || oValue < 0 || oFps < 0) return;

    // The range: the row's own top (its `set` and its typed-value clamp read it) and the slider's, which `set`
    // puts back to the row's min_int and max_int whenever the menu starts.
    int32_t* maxInt = At<int32_t>(slot, oMaxInt);
    if (*maxInt != kUnlimited) *maxInt = kUnlimited;
    if (*At<float>(slider, oMax) != static_cast<float>(kUnlimited)) SetMax(slider, static_cast<float>(kUnlimited));
    if (*At<float>(slider, oMin) != kDragFloor) SetMin(slider, kDragFloor);

    // The value. The row's upd writes fps = round(slider) and sets the slider to it after every change, so the
    // slider's Value field is current. At the top: no cap, the game's 0. A 0 (saved, typed, or put there by the
    // menu's start) shows at the top.
    int32_t* fps = At<int32_t>(save, oFps);
    const float v = *At<float>(slider, oValue);
    bool label = false;
    if (v >= static_cast<float>(kUnlimited) - 0.5f) {
        if (*fps != 0) {
            *fps = 0;
            label = true;
        }
    } else if (*fps == 0 && v < 0.5f) {
        SetValue(slider, static_cast<float>(kUnlimited));
        label = true;
    }
    if (!label) return;
    LabelUnlimited(box);
    if (++g_unlimited <= 5) UE_LOGI("gamefix[fps_unlimit]: the FPS row reads Unlimited (fps 0, no cap)");
}

}  // namespace coop::gamefix::fps_unlimit
