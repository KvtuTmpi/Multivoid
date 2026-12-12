// coop/player/link_bag.cpp -- Link's bottomless bag. See the header.
//
// Template reused: prop_act_drill_honest's read of mainPlayer_C.inventoryComponent_player, miku_quirks'
// ParamFrame call of a Blueprint function on the own pawn.

#include "coop/player/link_bag.h"

#include "coop/player/players_registry.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"

#include <chrono>
#include <cstdint>

namespace coop::link_bag {
namespace {

namespace R = ue_wrap::reflection;

void* g_comp = nullptr;      // the component last switched on
int32_t g_compIdx = -1;
bool g_ours = false;         // this module switched g_comp's bag to bottomless
int g_failLogged = 0;

void* InventoryOf(void* pawn) {
    static R::InstanceOffset sComp{L"inventoryComponent_player"};
    const int32_t o = pawn ? sComp.Of(pawn) : -1;
    void* const comp = o < 0 ? nullptr : *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(pawn) + o);
    return comp && R::IsLive(comp) ? comp : nullptr;
}

bool ReadInfinite(void* comp, bool& out) {
    int32_t byte = -1;
    uint8_t mask = 0;
    if (!R::FindBoolProperty(R::ClassOf(comp), L"infiniteVolume", byte, mask) || byte < 0) return false;
    out = (static_cast<const uint8_t*>(comp)[byte] & mask) != 0;
    return true;
}

bool CallOn(void* comp, const wchar_t* fnName, const wchar_t* boolParam, bool v) {
    void* decl = nullptr;
    void* fn = R::FindDispatchFunction(R::ClassOf(comp), fnName, &decl);
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (boolParam && !f.Set(boolParam, v)) return false;
    return ue_wrap::Call(comp, f);
}

}  // namespace

void Tick(bool isLink) {
    void* me = coop::players::Registry::Get().Local();
    void* comp = me ? InventoryOf(me) : nullptr;
    if (!comp) return;   // no pawn yet (or between pawns): the next one is set when it comes
    if (comp != g_comp || !R::IsLiveByIndex(g_comp, g_compIdx)) {
        g_comp = comp;   // a new pawn's bag: the game's own setting until a Link needs it
        g_compIdx = R::InternalIndexOf(comp);
        g_ours = false;
    }
    if (isLink && !g_ours) {
        // At most every 250 ms (Kam 12-12 fps pass): a bag the game already made bottomless, or a call that does
        // not dispatch, otherwise repeated an uncached property-name walk (and a dispatch lookup) every frame.
        static std::chrono::steady_clock::time_point s_nextTry{};
        const auto nowTp = std::chrono::steady_clock::now();
        if (nowTp < s_nextTry) return;
        s_nextTry = nowTp + std::chrono::milliseconds(250);
        bool cur = false;
        if (ReadInfinite(comp, cur) && cur) return;   // already bottomless (the game's own switch): nothing to undo later
        if (!CallOn(comp, L"setInfiniteVolume", L"infiniteVolume", true)) {
            if (g_failLogged++ == 0) UE_LOGW("link_bag: setInfiniteVolume did not dispatch -- Link's bag keeps its limit");
            return;
        }
        g_ours = true;
        UE_LOGI("link_bag: infinite bag ON (Link)");
    } else if (!isLink && g_ours) {
        g_ours = false;
        CallOn(comp, L"setInfiniteVolume", L"infiniteVolume", false);
        // Kam 12-11: normal limits come back at once -- what no longer fits drops at the player's feet now, as the
        // game's own equipment change would drop it.
        const bool dropped = CallOn(comp, L"dropOverflowing", nullptr, false);
        UE_LOGI("link_bag: infinite bag OFF (hero swapped) -- overflow dropped (%s)", dropped ? "ok" : "the call failed");
    }
}

}  // namespace coop::link_bag
