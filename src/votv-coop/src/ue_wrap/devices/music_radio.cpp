// ue_wrap/devices/music_radio.cpp -- see ue_wrap/devices/music_radio.h.

#include "ue_wrap/devices/music_radio.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/world_singleton.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>

namespace ue_wrap::music_radio {
namespace {

namespace R = ue_wrap::reflection;

// Looked up on every call: a class can be a new object in every world.
void* RadioClass() { return ue_wrap::object_index::ClassByName(L"prop_radio_internet_C"); }

int32_t Off(void* obj, const wchar_t* member) { return obj ? R::FindPropertyOffset(R::ClassOf(obj), member) : -1; }

void* Member(void* obj, const wchar_t* name) {
    const int32_t off = Off(obj, name);
    if (off < 0) return nullptr;
    void* m = *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(obj) + off);
    return (m && R::IsLive(m)) ? m : nullptr;
}

struct Walk {
    void* base;
    void* world;
    std::vector<void*>* out;
};

}  // namespace

bool IsRadio(void* obj) {
    void* base = RadioClass();
    if (!obj || !base || !R::IsLive(obj)) return false;
    return R::IsDescendantOfAny(R::ClassOf(obj), &base, 1);
}

std::vector<void*> FindAll() {
    std::vector<void*> out;
    Walk walk{RadioClass(), ue_wrap::world_identity::CurrentWorld(), &out};
    if (!walk.base || !walk.world) return out;
    ue_wrap::object_index::ForEachClass([](void* ctx, void* cls, void* /*anyInstance*/) {
        Walk* w = static_cast<Walk*>(ctx);
        if (!R::IsDescendantOfAny(cls, &w->base, 1)) return;
        ue_wrap::object_index::ForEachInstance(cls, [](void* c, void* obj, int32_t) {
            Walk* inner = static_cast<Walk*>(c);
            if (!obj || !R::IsLive(obj)) return;
            if (R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
            if (ue_wrap::world_identity::WorldOf(obj) != inner->world) return;
            inner->out->push_back(obj);
        }, w);
    }, &walk);
    return out;
}

void* RemoteRadio(void* ui) {
    void* radio = Member(ui, L"radio");
    return IsRadio(radio) ? radio : nullptr;
}

void* InterfaceRadio() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    return RemoteRadio(Member(gm, L"onlineRadio"));
}

int PlayMode(void* radio) {
    const int32_t off = IsRadio(radio) ? Off(radio, L"playmode") : -1;
    return off < 0 ? -1 : static_cast<int>(*(reinterpret_cast<const uint8_t*>(radio) + off));
}

std::wstring DefaultAssetFolder() {
    // lib_C.getAssetFolder: "C:\Users\" + the user's name + "\AppData\Local\VotV\Assets".
    wchar_t user[257] = {};
    DWORD n = 257;
    if (::GetUserNameW(user, &n) && user[0]) return std::wstring(L"C:\\Users\\") + user + L"\\AppData\\Local\\VotV\\Assets";
    wchar_t local[MAX_PATH] = {};
    const DWORD m = ::GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (m == 0 || m >= MAX_PATH) return std::wstring();
    return std::wstring(local, m) + L"\\VotV\\Assets";
}

std::wstring AssetFolder() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    const int32_t off = Off(gm, L"assetFolder");
    std::wstring set = off >= 0 ? ue_wrap::field_io::ReadFStringAt(gm, off) : std::wstring();
    while (!set.empty() && (set.back() == L'\\' || set.back() == L'/')) set.pop_back();
    return set.empty() ? DefaultAssetFolder() : set;
}

bool ImportRadio() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    void* fn = gm ? R::FindDispatchFunctionCached(R::ClassOf(gm), L"import_radio") : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && ue_wrap::Call(gm, f);
}

void* Player(void* radio) { return IsRadio(radio) ? Member(radio, L"MediaPlayer") : nullptr; }

bool SetPlayerMember(void* radio, void* player) {
    const int32_t off = IsRadio(radio) ? Off(radio, L"MediaPlayer") : -1;
    if (off < 0) return false;
    *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(radio) + off) = player;
    return true;
}

bool BindSound(void* radio, void* player) {
    void* sound = IsRadio(radio) ? Member(radio, L"MediaSound") : nullptr;
    void* fn = sound ? R::FindDispatchFunctionCached(R::ClassOf(sound), L"SetMediaPlayer") : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && f.Set<void*>(L"NewMediaPlayer", player) && ue_wrap::Call(sound, f);
}

bool UnbindSound(void* radio) {
    void* sound = IsRadio(radio) ? Member(radio, L"MediaSound") : nullptr;
    void* set = sound ? R::FindDispatchFunctionCached(R::ClassOf(sound), L"SetMediaPlayer") : nullptr;
    void* off = sound ? R::FindDispatchFunctionCached(R::ClassOf(sound), L"Deactivate") : nullptr;
    if (!set || !off) return false;
    ue_wrap::ParamFrame f(set);
    const bool unset = f.valid() && f.Set<void*>(L"NewMediaPlayer", nullptr) && ue_wrap::Call(sound, f);
    ue_wrap::ParamFrame d(off);
    return unset && d.valid() && ue_wrap::Call(sound, d);
}

}  // namespace ue_wrap::music_radio
