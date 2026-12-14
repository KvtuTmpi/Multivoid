// coop/items/item_icon.cpp -- see coop/items/item_icon.h. Lifted from radio_item's PatchIcon (the walkie, 12-10, and
// its bounds + GC pin fix 1f1d902), made one walk for every item.

#include "coop/items/item_icon.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/ftext_utils.h"
#include "ue_wrap/core/gc_pin.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/world/world_singleton.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <string>

namespace coop::item_icon {
namespace {

namespace R  = ue_wrap::reflection;
namespace TX = ue_wrap::ftext_utils;

constexpr int kLookTicks = 120;        // ~1 s between looks
constexpr int kStableLooks = 2;        // the lists read the same lengths this many looks running before they are touched
constexpr int kWaitSayLooks = 10;      // a renderer still not ready after ~10 s is said, then every ~60 s
constexpr int kWaitSayEvery = 60;
// A renderer that finished short (Update 7.5: names=2653 totex=2651 for 6 min+, our two rows never drawn) never runs
// its lists together; once they hold still this long, the item's own icon goes in anyway.
constexpr int kShortStableLooks = 10;

struct Arr { uint8_t* data; int32_t num, max; };

Arr* ArrAt(void* obj, int32_t off) {
    if (!obj || off < 0) return nullptr;
    auto* a = reinterpret_cast<Arr*>(static_cast<uint8_t*>(obj) + off);
    if (a->num < 0 || a->num > a->max || a->max > 100000 || (a->num > 0 && !a->data)) return nullptr;
    return a;
}

// One element onto an engine TArray, growing it from the engine's heap.
bool Append(Arr* a, const void* elem, size_t size) {
    if (!a) return false;
    if (a->num >= a->max) {
        const int32_t grown = a->num + 16;
        auto* nd = static_cast<uint8_t*>(R::EngineAlloc(static_cast<size_t>(grown) * size, 0));
        if (!nd) return false;
        if (a->data && a->num > 0) std::memcpy(nd, a->data, static_cast<size_t>(a->num) * size);
        if (a->data) R::EngineFree(a->data);
        a->data = nd;
        a->max = grown;
    }
    std::memcpy(a->data + static_cast<size_t>(a->num) * size, elem, size);
    ++a->num;
    return true;
}

template <typename T>
T& At(Arr* a, int32_t i) { return *reinterpret_cast<T*>(a->data + static_cast<size_t>(i) * sizeof(T)); }

const R::FName& NameAt(const Arr* a, int32_t i) {
    return *reinterpret_cast<const R::FName*>(a->data + static_cast<size_t>(i) * sizeof(R::FName));
}

bool IsNone(const R::FName& n) { return n.ComparisonIndex == 0 && n.Number == 0; }

int32_t IndexOfName(const Arr* a, const wchar_t* name) {
    for (int32_t i = 0; a && i < a->num; ++i)
        if (R::NameEquals(NameAt(a, i), name)) return i;
    return -1;
}

std::wstring ObjName(void* o) { return o && R::IsLive(o) ? R::ToString(R::NameOf(o)) : std::wstring(L"none"); }

struct State {
    ue_wrap::CachedObjRef doneFor;    // the renderer the icon was last put into
    int32_t idx = -1;                 // the item's index in that renderer's lists
    void* icon = nullptr;
    ue_wrap::GcPin pin;
    void* pinned = nullptr;
    int ticks = 0;
    // The readiness watch for the renderer being looked at.
    void* watching = nullptr;
    int32_t lastN = -1, lastNames = -1, lastTex = -1;
    int stable = 0, waitLooks = 0, misses = 0;
};

std::map<std::wstring, State>& States() {
    static std::map<std::wstring, State> s;
    return s;
}

void* Renderer() {
    void* gm = ue_wrap::world_singleton::Gamemode();
    const int32_t oRen = gm ? R::FindPropertyOffset(R::ClassOf(gm), L"propRenderer") : -1;
    void* ren = oRen >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(gm) + oRen) : nullptr;
    return ren && R::IsLive(ren) ? ren : nullptr;
}

// The fallback row's FAnchors in itemiconbounds, else the whole slot.
void FallbackAnchors(const Spec& sp, const Arr* propsNames, const Arr* bounds, float out[4]) {
    out[0] = out[1] = 0.f;
    out[2] = out[3] = 1.f;
    const int32_t r = IndexOfName(propsNames, sp.fallbackRow);
    if (bounds && r >= 0 && r < bounds->num) std::memcpy(out, bounds->data + static_cast<size_t>(r) * 16, 16);
    if (out[2] <= out[0] || out[3] <= out[1]) {
        out[0] = out[1] = 0.f;
        out[2] = out[3] = 1.f;
    }
}

// The renderer's lists for one look.
struct Lists {
    Arr *propsNames, *names, *totex, *bounds, *dispNames, *dispNamesD, *dispDesc, *texsGi;
};

Lists ReadLists(void* ren) {
    void* rc = R::ClassOf(ren);
    Lists l{};
    l.propsNames = ArrAt(ren, R::FindPropertyOffset(rc, L"propsnames"));
    l.names = ArrAt(ren, R::FindPropertyOffset(rc, L"names"));
    l.totex = ArrAt(ren, R::FindPropertyOffset(rc, L"totex"));
    l.bounds = ArrAt(ren, R::FindPropertyOffset(rc, L"itemiconbounds"));
    l.dispNames = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispNames"));
    l.dispNamesD = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispNames_d"));
    l.dispDesc = ArrAt(ren, R::FindPropertyOffset(rc, L"objectDispDesc"));
    void* gi = ue_wrap::world_singleton::GameInstance();
    l.texsGi = gi ? ArrAt(gi, R::FindPropertyOffset(R::ClassOf(gi), L"texs_GAMEINST")) : nullptr;
    return l;
}

// The item's own icon from the pak, pinned. Never another row's texture: a borrowed one showed as that item (Kam 12-14).
void* Icon(const Spec& sp, State& st, const Lists&) {
    void* icon = ue_wrap::asset_load::LoadObjectByPath(sp.iconPath);
    if (icon && icon != st.pinned && st.pin.Pin(icon)) st.pinned = icon;
    return icon;
}

// Puts `value` at index `idx` of `a`: pads a list that stops short with `filler`, appends at its end, or (`overwrite`)
// replaces what is there. Returns what it did, for the log.
const char* PadSet(Arr* a, int32_t idx, const void* filler, const void* value, size_t size, bool overwrite) {
    if (!a) return "absent";
    const char* said = "kept";
    if (a->num < idx) said = "padded";
    while (a->num < idx)
        if (!Append(a, filler, size)) return "pad failed";
    if (a->num == idx) return Append(a, value, size) ? (said[0] == 'p' ? "padded+appended" : "appended") : "append failed";
    if (overwrite) {
        std::memcpy(a->data + static_cast<size_t>(idx) * size, value, size);
        return "replaced";
    }
    return said;
}

// The first patch into a renderer (or a re-patch after a rebuild). The caller saw the lists ready.
void Patch(const Spec& sp, State& st, void* ren, const Lists& l, const char* why) {
    void* icon = Icon(sp, st, l);
    if (!icon) {
        if (st.misses++ == 0)
            UE_LOGW("%s: no icon in the pak -- '%ls' keeps the placeholder (retrying)", sp.tag, sp.key);
        if (st.misses >= 10) {
            st.doneFor.Set(ren);
            st.idx = -1;
            UE_LOGW("%s: gave up on '%ls''s icon in this renderer", sp.tag, sp.key);
        }
        return;
    }
    const int32_t n0 = l.propsNames->num, names0 = l.names->num, tex0 = l.totex->num;
    int32_t idx = IndexOfName(l.propsNames, sp.key);
    // Misplaced: the names list holds another item at our index -- the lists do not run together, and nothing is touched.
    if (idx >= 0 && idx < l.names->num) {
        const R::FName& at = NameAt(l.names, idx);
        if (!IsNone(at) && !R::NameEquals(at, sp.key)) {
            st.doneFor.Set(ren);
            st.idx = -1;
            UE_LOGW("%s: '%ls' is at %d in propsnames but names[%d] is '%ls' -- the lists do not line up; icon left "
                    "(propsnames=%d names=%d totex=%d)", sp.tag, sp.key, idx, idx, R::ToString(at).c_str(), n0, names0,
                    tex0);
            return;
        }
    }
    const R::FName key = ue_wrap::fname_utils::StringToFName(sp.key);
    const R::FName none{};
    bool ok = true;
    const char* propsSaid = "listed";
    if (idx < 0) {   // the renderer never read the row
        idx = n0;
        ok &= Append(l.propsNames, &key, sizeof key);
        propsSaid = ok ? "appended" : "append failed";
    }
    // names: our key at idx (a None left by another item's padding is ours to fill).
    const bool nameIsOurs = idx < l.names->num && R::NameEquals(NameAt(l.names, idx), sp.key);
    const char* namesSaid = PadSet(l.names, idx, &none, &key, sizeof key, !nameIsOurs);
    // totex: the item's icon, whatever the renderer drew or was handed for it.
    void* const was = idx < l.totex->num ? At<void*>(l.totex, idx) : nullptr;
    const void* nul = nullptr;
    const char* texSaid = PadSet(l.totex, idx, &nul, &icon, sizeof icon, true);
    // bounds: an empty entry draws an empty box (Kam 12-11, the walkie); lend the fallback row's.
    float anchors[4];
    FallbackAnchors(sp, l.propsNames, l.bounds, anchors);
    const char* boundsSaid = PadSet(l.bounds, idx, anchors, anchors, 16, false);
    if (l.bounds && idx < l.bounds->num) {
        float* a = reinterpret_cast<float*>(l.bounds->data + static_cast<size_t>(idx) * 16);
        if (a[2] <= a[0] || a[3] <= a[1]) {
            std::memcpy(a, anchors, 16);
            boundsSaid = "empty -> the fallback's";
        }
    }
    // The display lists, only when they run together and need extending (each FText minted fresh, one owner each).
    const char* dispSaid = "kept";
    if (!l.dispNames || !l.dispNamesD || !l.dispDesc) {
        dispSaid = "absent";
    } else if (l.dispNames->num != l.dispNamesD->num || l.dispNames->num != l.dispDesc->num) {
        dispSaid = "uneven -- left";
    } else if (l.dispNames->num <= idx) {
        bool d = true;
        while (d && l.dispNames->num <= idx) {
            const bool mine = l.dispNames->num == idx;
            uint8_t nameText[24] = {}, descText[24] = {};
            d = TX::MintFText(sp.displayName, nameText) && TX::MintFText(sp.description, descText) &&
                Append(l.dispNames, mine ? &key : &none, sizeof key) && Append(l.dispNamesD, nameText, 24) &&
                Append(l.dispDesc, descText, 24);
        }
        dispSaid = d ? "extended" : "extend failed";
        ok &= d;
    } else if (IsNone(NameAt(l.dispNames, idx))) {   // a slot another item padded: ours to fill
        uint8_t nameText[24] = {}, descText[24] = {};
        if (TX::MintFText(sp.displayName, nameText) && TX::MintFText(sp.description, descText)) {
            std::memcpy(l.dispNames->data + static_cast<size_t>(idx) * sizeof key, &key, sizeof key);
            std::memcpy(l.dispNamesD->data + static_cast<size_t>(idx) * 24, nameText, 24);
            std::memcpy(l.dispDesc->data + static_cast<size_t>(idx) * 24, descText, 24);
            dispSaid = "filled a padded slot";
        } else {
            dispSaid = "mint failed";
        }
    }
    // texs_GAMEINST: the next world's renderer copies totex from it, so it mirrors this one when it did before.
    const char* giSaid = "absent";
    if (l.texsGi) {
        if (l.texsGi->num == tex0 || (l.texsGi->num > idx && l.texsGi->num == l.totex->num)) {
            giSaid = PadSet(l.texsGi, idx, &nul, &icon, sizeof icon, true);
        } else {
            giSaid = "length differs -- left";
        }
    }
    ok &= std::strstr(namesSaid, "failed") == nullptr && std::strstr(texSaid, "failed") == nullptr;
    st.doneFor.Set(ren);
    st.idx = idx;
    st.icon = icon;
    st.misses = 0;
    UE_LOGI("%s: %s -- '%ls' icon '%ls' at index %d (ok=%d; propsnames %s of %d, names %s of %d, totex %s of %d, "
            "texture was %ls; bounds %s; display %s; gameinst %s)", sp.tag, why, sp.key, ObjName(icon).c_str(), idx,
            ok ? 1 : 0, propsSaid, n0, namesSaid, names0, texSaid, tex0, ObjName(was).c_str(), boundsSaid, dispSaid,
            giSaid);
}

}  // namespace

void PatchRendererIcon(const Spec& sp) {
    State& st = States()[sp.key];
    if (++st.ticks < kLookTicks) return;
    st.ticks = 0;
    void* ren = Renderer();
    if (!ren) return;
    // Patched into this renderer: is it still there? A rebuild of the lists, or another writer, is patched again.
    if (st.doneFor.Alive() && st.doneFor.Get() == ren) {
        if (st.idx < 0) return;   // given up on, or misplaced: said once
        const Lists l = ReadLists(ren);
        if (!l.propsNames || !l.totex) return;
        const bool named = st.idx < l.propsNames->num && R::NameEquals(NameAt(l.propsNames, st.idx), sp.key);
        const bool drawn = st.idx < l.totex->num && At<void*>(l.totex, st.idx) == st.icon;
        if (named && drawn) return;
        UE_LOGI("%s: '%ls' is no longer at %d in the renderer's lists (named=%d drawn=%d; propsnames=%d totex=%d) -- "
                "patching again", sp.tag, sp.key, st.idx, named ? 1 : 0, drawn ? 1 : 0, l.propsNames->num, l.totex->num);
        st.doneFor.Reset();
        st.watching = nullptr;   // wait for the lists to hold still again
    }
    const Lists l = ReadLists(ren);
    if (ren != st.watching) {
        st.watching = ren;
        st.lastN = st.lastNames = st.lastTex = -1;
        st.stable = st.waitLooks = st.misses = 0;
    }
    const int32_t n = l.propsNames ? l.propsNames->num : -1, nn = l.names ? l.names->num : -1,
                  nt = l.totex ? l.totex->num : -1;
    // Ready: the three lists read, the renderer's names and textures run together (its build is done, or it copied
    // both whole), and nothing moved for two looks.
    const bool even = n > 0 && nn > 0 && nn == nt;
    const bool shortDone = n > 0 && nn > 0 && nt >= 0 && nt < nn;   // finished short: our rows were never drawn
    if ((even || shortDone) && n == st.lastN && nn == st.lastNames && nt == st.lastTex) ++st.stable;
    else st.stable = 0;
    const bool shaped = even || (shortDone && st.stable >= kShortStableLooks);
    st.lastN = n;
    st.lastNames = nn;
    st.lastTex = nt;
    if (!shaped || st.stable < kStableLooks) {
        ++st.waitLooks;
        if (st.waitLooks == kWaitSayLooks || (st.waitLooks > kWaitSayLooks && st.waitLooks % kWaitSayEvery == 0))
            UE_LOGI("%s: waiting on the renderer for '%ls''s icon (%d s; propsnames=%d names=%d totex=%d, stable %d)",
                    sp.tag, sp.key, st.waitLooks, n, nn, nt, st.stable);
        return;
    }
    Patch(sp, st, ren, l, st.waitLooks > kWaitSayLooks + kStableLooks ? "renderer ready (late)" : "renderer ready");
}

}  // namespace coop::item_icon
