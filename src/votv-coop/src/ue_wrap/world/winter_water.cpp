// ue_wrap/world/winter_water.cpp -- see ue_wrap/world/winter_water.h.

#include "ue_wrap/world/winter_water.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/sdk_profile_names.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/world_instances.h"
#include "ue_wrap/world/world_singleton.h"

#include <cstdint>
#include <vector>

namespace ue_wrap::winter_water {
namespace {

namespace R = reflection;
namespace P = profile;
namespace CC = component_calls;

constexpr const wchar_t* kWaterVolumeClass = L"waterVolume_C";
constexpr const wchar_t* kRiverFlowClass   = L"riverFlow_C";
constexpr const wchar_t* kAmbientSound     = L"AmbientSound";
constexpr const wchar_t* kLandscape        = L"Landscape";
constexpr const wchar_t* kSplineMesh       = L"SplineMeshComponent";
constexpr const wchar_t* kLakeTag          = L"snd_lake";

// Up to this many of one class per pass: the main map holds 85 river spline meshes and a few dozen of the others.
constexpr int32_t kCap = 4096;

// A bool field's place on the class of the instance it is read on, looked up again when another class comes (a
// subclass of the volume carries the same field at the same place, but the class pointer is what is checked).
struct BoolField {
    const wchar_t* name;
    void* cls = nullptr;
    int32_t off = -1;
    uint8_t mask = 0;
    bool Read(void* obj, bool& out) {
        if (!obj) return false;
        void* c = R::ClassOf(obj);
        if (c != cls) {
            cls = c;
            if (!R::FindBoolProperty(c, name, off, mask)) off = -1;
        }
        if (off < 0) return false;
        out = (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
        return true;
    }
};

BoolField g_isWinter{L"isWinter"};
BoolField g_frozen{L"frozen"};
R::InstanceOffset g_waterRiver{L"water_river"};
R::InstanceOffset g_audioComponent{L"AudioComponent"};

void* ComponentAt(void* actor, R::InstanceOffset& field) {
    const int32_t off = field.Of(actor);
    if (off < 0) return nullptr;
    return *reinterpret_cast<void**>(static_cast<uint8_t*>(actor) + off);
}

// The waterVolume_C family: the base and every loaded class under it, rebuilt when the class set moves.
std::vector<void*> g_family;
uint64_t g_familyVersion = 0;
void* g_familyBase = nullptr;

const std::vector<void*>& Family() {
    void* base = object_index::ClassByName(kWaterVolumeClass);
    const uint64_t version = object_index::ClassSetVersion();
    if (base == g_familyBase && version == g_familyVersion) return g_family;
    g_familyBase = base;
    g_familyVersion = version;
    g_family.clear();
    if (!base) return g_family;
    struct Ctx {
        void* base;
        std::vector<void*>* out;
    } ctx{base, &g_family};
    object_index::ForEachClass([](void* c, void* cls, void*) {
        Ctx& x = *static_cast<Ctx*>(c);
        if (cls && R::IsDescendantOfAny(cls, &x.base, 1)) x.out->push_back(cls);
    }, &ctx);
    return g_family;
}

// Takeable instances of exactly `cls` in the running world, appended to `out` up to `cap`.
void AppendInstances(void* cls, std::vector<void*>& out, size_t cap) {
    struct Ctx {
        std::vector<void*>* out;
        size_t cap;
        bool actor;
        void* world;
    } ctx{&out, cap, world_instances::IsActorClass(cls), world_identity::CurrentWorld()};
    object_index::ForEachInstance(cls, [](void* c, void* obj, int32_t index) {
        Ctx& x = *static_cast<Ctx*>(c);
        if (x.out->size() < x.cap && world_instances::IsTakeable(obj, index, x.actor, x.world)) x.out->push_back(obj);
    }, &ctx);
}

std::vector<void*> Instances(const wchar_t* className) {
    std::vector<void*> out;
    void* cls = object_index::ClassByName(className);
    if (cls) AppendInstances(cls, out, kCap);
    return out;
}

// AActor::Tags (TArray<FName>), resolved once on the native class.
int32_t TagsOffset() {
    static int32_t s_off = -2;
    if (s_off == -2) {
        void* actor = object_index::ClassByName(P::name::ActorClass);
        if (!actor) return -1;
        s_off = R::FindPropertyOffset(actor, L"Tags");
        if (s_off < 0) UE_LOGW("winter_water: Actor.Tags did not resolve -- the lake's ambient sound is left as winter set it");
    }
    return s_off;
}

bool HasTag(void* actor, const wchar_t* tag) {
    const int32_t off = TagsOffset();
    if (off < 0 || !actor) return false;
    struct NameArray {
        const R::FName* data;
        int32_t num;
        int32_t max;
    };
    const NameArray& a = *reinterpret_cast<const NameArray*>(static_cast<const uint8_t*>(actor) + off);
    if (!a.data || a.num <= 0 || a.num > a.max) return false;
    for (int32_t i = 0; i < a.num; ++i)
        if (R::NameEquals(a.data[i], tag)) return true;
    return false;
}

}  // namespace

bool ReadIsWinter(bool& winter) {
    UE_ASSERT_GAME_THREAD("winter_water::ReadIsWinter");
    void* gm = world_singleton::Gamemode();
    if (!gm) return false;
    if (!g_isWinter.Read(gm, winter)) {
        static bool s_warned = false;
        if (!s_warned) UE_LOGW("winter_water: mainGamemode_C.isWinter did not resolve -- the winter water is left as the game set it");
        s_warned = true;
        return false;
    }
    return true;
}

int32_t CollectWaterVolumes(void** out, int32_t cap) {
    UE_ASSERT_GAME_THREAD("winter_water::CollectWaterVolumes");
    if (!out || cap <= 0) return 0;
    std::vector<void*> found;
    for (void* cls : Family()) AppendInstances(cls, found, static_cast<size_t>(cap));
    int32_t n = 0;
    for (void* v : found) out[n++] = v;
    return n;
}

bool ReadFrozen(void* volume, bool& frozen) { return g_frozen.Read(volume, frozen); }

bool CallFreeze(void* volume, bool frozen) {
    if (!volume) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(volume), L"freeze");
    if (!fn) return false;
    ParamFrame f(fn);
    if (!f.valid() || !f.Set<bool>(L"frozen", frozen)) return false;
    return Call(volume, f);
}

int32_t SetRiverVisible(bool visible) {
    UE_ASSERT_GAME_THREAD("winter_water::SetRiverVisible");
    void* landscape = world_singleton::Find(kLandscape);
    if (!landscape) return 0;
    int32_t n = 0;
    for (void* comp : Instances(kSplineMesh)) {
        if (R::OuterOf(comp) != landscape) continue;
        void* fn = R::FindDispatchFunctionCached(R::ClassOf(comp), P::name::SetVisibilityFn);
        if (!fn) break;
        ParamFrame f(fn);
        if (!f.valid()) break;
        f.Set<bool>(L"bNewVisibility", visible);
        f.Set<bool>(L"bPropagateToChildren", false);
        if (Call(comp, f)) ++n;
    }
    return n;
}

int32_t SetWaterSoundsActive(bool active) {
    UE_ASSERT_GAME_THREAD("winter_water::SetWaterSoundsActive");
    int32_t n = 0;
    for (void* river : Instances(kRiverFlowClass)) {
        void* comp = ComponentAt(river, g_waterRiver);
        if (comp && R::IsLive(comp) && CC::SetActive(comp, active, false)) ++n;
    }
    for (void* sound : Instances(kAmbientSound)) {
        if (!HasTag(sound, kLakeTag)) continue;
        void* comp = ComponentAt(sound, g_audioComponent);
        if (comp && R::IsLive(comp) && CC::SetActive(comp, active, true)) ++n;
    }
    return n;
}

}  // namespace ue_wrap::winter_water
