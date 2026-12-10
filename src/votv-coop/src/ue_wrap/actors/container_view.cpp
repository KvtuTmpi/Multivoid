// ue_wrap/actors/container_view.cpp -- see container_view.h.
#include "ue_wrap/actors/container_view.h"

#include "ue_wrap/actors/container_inventory.h"
#include "ue_wrap/actors/save_record.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/world/world_singleton.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace ue_wrap::container_view {
namespace {

namespace R  = reflection;
namespace II = inventory_item;

// Offsets only -- a class's layout is the same in every world -- resolved per class object, so a class a world change
// replaced resolves again. The functions go through the memoised dispatch lookup.
struct Fields {
    void* gmCls = nullptr;
    int32_t screen = -1;       // mainGamemode_C.ui_FLI_inventory
    void* screenCls = nullptr;
    int32_t component = -1;    // ui_FreeLayoutInventory_C.containerInventoryComponent
    int32_t dragging = -1;     // ui_FreeLayoutInventory_C.currentlyDragging
    int32_t massSelect = -1;   // ui_FreeLayoutInventory_C.massSelect
    int32_t player = -1;       // ui_FreeLayoutInventory_C.playerInventoryComponent
    void* activeCls = nullptr;
    int32_t activeOff = -1;    // ui_FreeLayoutInventory_C.inventoryActive, a bitfield: its byte and mask
    uint8_t activeMask = 0;
    void* itemCls = nullptr;
    int32_t itemData = -1;     // uicomp_FLI_item_C.dataReference
    int32_t itemOwner = -1;    // uicomp_FLI_item_C.ownerComponent
    int32_t itemIndex = -1;    // uicomp_FLI_item_C.index
};
Fields g;

void* PointerAt(const void* obj, int32_t off) {
    void* p = nullptr;
    if (obj && off >= 0) std::memcpy(&p, static_cast<const uint8_t*>(obj) + off, sizeof(p));
    return p;
}

// The live screen, its fields resolved.
void* ResolvedScreen() {
    void* const gm = world_singleton::Gamemode();
    if (!gm) return nullptr;
    if (void* const cls = R::ClassOf(gm); cls != g.gmCls) {
        g.gmCls = cls;
        g.screen = R::FindPropertyOffset(cls, L"ui_FLI_inventory");
    }
    void* const screen = PointerAt(gm, g.screen);
    if (!screen || !R::IsLive(screen)) return nullptr;
    if (void* const cls = R::ClassOf(screen); cls != g.screenCls) {
        g.screenCls = cls;
        g.component = R::FindPropertyOffset(cls, L"containerInventoryComponent");
        g.dragging = R::FindPropertyOffset(cls, L"currentlyDragging");
        g.massSelect = R::FindPropertyOffset(cls, L"massSelect");
        g.player = R::FindPropertyOffset(cls, L"playerInventoryComponent");
    }
    if (void* const cls = R::ClassOf(screen); cls != g.activeCls) {
        g.activeCls = cls;
        if (!R::FindBoolProperty(cls, L"inventoryActive", g.activeOff, g.activeMask)) g.activeOff = -1;
    }
    return screen;
}

bool Active(void* screen) {
    return screen && g.activeOff >= 0 && g.activeMask != 0 &&
           (*(static_cast<const uint8_t*>(screen) + g.activeOff) & g.activeMask) != 0;
}

bool CallNoArgs(void* obj, const wchar_t* name) {
    void* const fn = obj ? R::FindDispatchFunctionCached(R::ClassOf(obj), name) : nullptr;
    if (!fn) return false;
    ParamFrame f(fn);
    return f.valid() && Call(obj, f);
}

bool ResolveItemFields(void* item) {
    if (void* const cls = R::ClassOf(item); cls != g.itemCls) {
        g.itemCls = cls;
        g.itemData = R::FindPropertyOffset(cls, L"dataReference");
        g.itemOwner = R::FindPropertyOffset(cls, L"ownerComponent");
        g.itemIndex = R::FindPropertyOffset(cls, L"index");
    }
    return g.itemData >= 0 && g.itemOwner >= 0;
}

// The same item: what an entry stands for, not where it lies on its canvas.
bool SameItem(const II::Item& a, const II::Item& b) {
    return a.classPath == b.classPath && a.name == b.name && a.tag == b.tag && a.key == b.key &&
           a.attachKey == b.attachKey && a.actorData == b.actorData && a.amount == b.amount;
}

// Is `item` a widget holding `taken`'s item in a component other than `from`?
bool HoldsCopy(void* item, const II::Item& taken, void* from) {
    if (!item || !R::IsLive(item) || !ResolveItemFields(item) || PointerAt(item, g.itemOwner) == from) return false;
    II::Item held;
    return II::Read(static_cast<const uint8_t*>(item) + g.itemData, held) && SameItem(held, taken);
}

}  // namespace

void* Screen() { return ResolvedScreen(); }

void* Viewed() {
    void* const screen = ResolvedScreen();
    if (!Active(screen)) return nullptr;
    void* const owner = container_inventory::OwnerOf(PointerAt(screen, g.component));
    return owner && container_inventory::IsContainer(owner) ? owner : nullptr;
}

void* ViewedInventory() {
    void* const screen = ResolvedScreen();
    if (!Active(screen)) return nullptr;
    void* const comp = PointerAt(screen, g.component);
    return comp && R::IsLive(comp) ? comp : nullptr;
}

bool OpenInventory(void* component) {
    void* const screen = ResolvedScreen();
    void* const fn = screen && component ? R::FindDispatchFunctionCached(R::ClassOf(screen), L"begin") : nullptr;
    ParamFrame f(fn);
    return fn && f.valid() && f.Set<void*>(L"containerInventoryComponent", component) && Call(screen, f);
}

bool DropOnViewed(void* bagItem) {
    void* const screen = ResolvedScreen();
    if (!Active(screen) || !bagItem || g.dragging < 0) return false;
    int32_t hoverOff = -1;
    uint8_t hoverMask = 0;
    if (!R::FindBoolProperty(R::ClassOf(screen), L"hoverContainer", hoverOff, hoverMask) || hoverOff < 0 || hoverMask == 0)
        return false;
    uint8_t* const hover = static_cast<uint8_t*>(screen) + hoverOff;
    std::memcpy(static_cast<uint8_t*>(screen) + g.dragging, &bagItem, sizeof(bagItem));
    *hover = static_cast<uint8_t>(*hover | hoverMask);
    const bool ran = CallNoArgs(screen, L"enddrag");
    *hover = static_cast<uint8_t>(*hover & ~hoverMask);
    return ran;
}

bool CanClose() {
    void* const screen = ResolvedScreen();
    return Active(screen) && R::FindDispatchFunctionCached(R::ClassOf(screen), L"end");
}

bool Close() {
    void* const screen = ResolvedScreen();
    return Active(screen) && CallNoArgs(screen, L"end");
}

bool Open(void* container) { return CallNoArgs(container, L"openContainer"); }

void* PlayerComponent() {
    void* const screen = ResolvedScreen();
    void* const comp = screen ? PointerAt(screen, g.player) : nullptr;
    return comp && R::IsLive(comp) ? comp : nullptr;
}

bool ReadWidget(void* widget, WidgetEntry& out) {
    if (!widget || !R::IsLive(widget) || !ResolveItemFields(widget) || g.itemIndex < 0) return false;
    if (!II::Read(static_cast<const uint8_t*>(widget) + g.itemData, out.item)) return false;
    out.owner = PointerAt(widget, g.itemOwner);
    std::memcpy(&out.index, static_cast<const uint8_t*>(widget) + g.itemIndex, sizeof(out.index));
    return true;
}

void* SourceOf(const II::Item& item) { return CopyOf(item, nullptr); }

void* CopyOf(const II::Item& taken, void* from) {
    void* const screen = ResolvedScreen();
    if (!screen || II::IsEmpty(taken)) return nullptr;
    if (void* const dragged = PointerAt(screen, g.dragging); HoldsCopy(dragged, taken, from)) return dragged;
    if (g.massSelect < 0) return nullptr;
    const save_record::Arr selected = save_record::ReadArr(screen, g.massSelect);
    for (int32_t i = 0; selected.data && i < selected.num; ++i) {
        void* const item = PointerAt(selected.data, i * static_cast<int32_t>(sizeof(void*)));
        if (HoldsCopy(item, taken, from)) return item;
    }
    return nullptr;
}

namespace {

constexpr size_t kStoredCap = 4096;

// The entry a widget stands for against the record its owner stores: what it is and how many. The serialised state is
// left out, since the owner may store it again in its own form.
bool SameEntry(const II::Item& a, const II::Item& b) {
    return a.classPath == b.classPath && a.name == b.name && a.tag == b.tag && a.key == b.key &&
           a.attachKey == b.attachKey && a.amount == b.amount;
}

}  // namespace

bool StillStored(void* widget) {
    WidgetEntry e;
    if (!ReadWidget(widget, e) || !e.owner || !R::IsLive(e.owner) || e.index < 0) return false;
    std::vector<II::Item> recs;
    if (!container_inventory::ReadContents(e.owner, recs, kStoredCap)) return false;
    const size_t i = static_cast<size_t>(e.index);
    return i < recs.size() && !II::IsEmpty(recs[i]) && SameEntry(recs[i], e.item);
}

bool Discard(void* copy) {
    if (!copy || !R::IsLive(copy)) return false;
    // Already out of its inventory: removeItem blanks by index, and that index may be another entry's now.
    if (!StillStored(copy)) return false;
    void* const screen = ResolvedScreen();
    const bool dragging = screen && PointerAt(screen, g.dragging) == copy;
    if (!CallNoArgs(copy, L"removeItem")) return false;
    if (dragging) CallNoArgs(screen, L"dropDragged");
    return true;
}

// ---- The screen driven without the mouse. ----
namespace {

constexpr uint8_t kCollapsed = 1;   // ESlateVisibility::Collapsed, what dropDragged gives the drag visual

struct BoolField {
    int32_t off = -1;
    uint8_t mask = 0;
};

struct ListFields {
    void* screenCls = nullptr;
    bool screenOk = false;
    BoolField dragRmb, stackCtrl, hoverArmLeft, hoverArmRight, hoverDelete;
    BoolField boxSelect;           // ui_FreeLayoutInventory_C.boxselect_selected; optional
    int32_t hoverHotbar = -1;      // ui_FreeLayoutInventory_C.hoverHotbarSlot
    int32_t hoverEquipment = -1;   // ui_FreeLayoutInventory_C.hoverEquipmentSlot
    int32_t cursorOffset = -1;     // ui_FreeLayoutInventory_C.itemCursorOffset, two floats
    int32_t cursorDelta = -1;      // ui_FreeLayoutInventory_C.cursorDeltaInterp, two floats; optional
    int32_t dragVisual = -1;       // ui_FreeLayoutInventory_C.itemDragVisual; optional
    void* invCls = nullptr;
    int32_t display = -1;          // inventoryComponent_C.activeDisplayCanvas
    void* canvasCls = nullptr;
    int32_t attached = -1;         // uicomp_FLI_canvas_C.itemsAttached
    int32_t canvasSize = -1;       // uicomp_FLI_canvas_C.canvasSize, two floats
};
ListFields l;

bool ResolveBool(void* cls, const wchar_t* name, BoolField& f) {
    if (R::FindBoolProperty(cls, name, f.off, f.mask) && f.off >= 0 && f.mask != 0) return true;
    f.off = -1;
    f.mask = 0;
    return false;
}

bool GetBool(const void* obj, const BoolField& f) {
    return f.off >= 0 && (*(static_cast<const uint8_t*>(obj) + f.off) & f.mask) != 0;
}

void SetBool(void* obj, const BoolField& f, bool on) {
    if (f.off < 0) return;
    uint8_t* const b = static_cast<uint8_t*>(obj) + f.off;
    *b = on ? static_cast<uint8_t>(*b | f.mask) : static_cast<uint8_t>(*b & ~f.mask);
}

void SetPointer(void* obj, int32_t off, void* value) {
    std::memcpy(static_cast<uint8_t*>(obj) + off, &value, sizeof(value));
}

bool ResolveList(void* screen) {
    void* const cls = R::ClassOf(screen);
    if (cls != l.screenCls) {
        l.screenCls = cls;
        l.hoverHotbar = R::FindPropertyOffset(cls, L"hoverHotbarSlot");
        l.hoverEquipment = R::FindPropertyOffset(cls, L"hoverEquipmentSlot");
        l.cursorOffset = R::FindPropertyOffset(cls, L"itemCursorOffset");
        l.cursorDelta = R::FindPropertyOffset(cls, L"cursorDeltaInterp");
        l.dragVisual = R::FindPropertyOffset(cls, L"itemDragVisual");
        ResolveBool(cls, L"boxselect_selected", l.boxSelect);
        bool ok = ResolveBool(cls, L"dragRMB", l.dragRmb);
        ok = ResolveBool(cls, L"canStack_ctrl", l.stackCtrl) && ok;
        ok = ResolveBool(cls, L"hoverArm_left", l.hoverArmLeft) && ok;
        ok = ResolveBool(cls, L"hoverArm_right", l.hoverArmRight) && ok;
        ok = ResolveBool(cls, L"hoverDelete", l.hoverDelete) && ok;
        l.screenOk = ok && l.hoverHotbar >= 0 && l.hoverEquipment >= 0 && l.cursorOffset >= 0;
    }
    return l.screenOk;
}

// The canvas an inventory is shown on, its fields resolved; null when it is shown on none.
void* DisplayCanvasOf(void* inventory) {
    if (!inventory || !R::IsLive(inventory)) return nullptr;
    if (void* const cls = R::ClassOf(inventory); cls != l.invCls) {
        l.invCls = cls;
        l.display = R::FindPropertyOffset(cls, L"activeDisplayCanvas");
    }
    void* const canvas = PointerAt(inventory, l.display);
    if (!canvas || !R::IsLive(canvas)) return nullptr;
    if (void* const cls = R::ClassOf(canvas); cls != l.canvasCls) {
        l.canvasCls = cls;
        l.attached = R::FindPropertyOffset(cls, L"itemsAttached");
        l.canvasSize = R::FindPropertyOffset(cls, L"canvasSize");
    }
    return canvas;
}

bool Sane(float v) { return v == v && v > -1.0e7f && v < 1.0e7f; }

// The picture of the dragged item: beginDrag shows it, and dropDragged hides it only for a drag that began.
void HideDragVisual(void* screen) {
    void* const visual = PointerAt(screen, l.dragVisual);
    if (!visual || !R::IsLive(visual)) return;
    void* const fn = R::FindDispatchFunctionCached(R::ClassOf(visual), L"SetVisibility");
    if (!fn) return;
    ParamFrame f(fn);
    if (f.valid() && f.Set<uint8_t>(L"InVisibility", kCollapsed)) Call(visual, f);
}

}  // namespace

bool IsOpen() { return Active(ResolvedScreen()); }

bool IsDragging() {
    void* const screen = ResolvedScreen();
    if (!screen) return false;
    if (g.dragging >= 0 && PointerAt(screen, g.dragging)) return true;
    ResolveList(screen);
    if (GetBool(screen, l.boxSelect)) return true;
    return g.massSelect >= 0 && save_record::ReadArr(screen, g.massSelect).num > 0;
}

void* WidgetAt(void* inventory, int32_t index) {
    void* const canvas = DisplayCanvasOf(inventory);
    if (!canvas || l.attached < 0 || index < 0) return nullptr;
    const save_record::Arr held = save_record::ReadArr(canvas, l.attached);
    if (!held.data || index >= held.num) return nullptr;
    void* const widget = PointerAt(held.data, index * static_cast<int32_t>(sizeof(void*)));
    WidgetEntry entry;
    return widget && ReadWidget(widget, entry) && entry.owner == inventory && entry.index == index ? widget : nullptr;
}

bool ViewedCanvasSize(float& width, float& height) {
    void* const screen = ResolvedScreen();
    if (!Active(screen)) return false;
    void* const canvas = DisplayCanvasOf(PointerAt(screen, g.component));
    if (!canvas || l.canvasSize < 0) return false;
    float size[2] = {};
    std::memcpy(size, static_cast<const uint8_t*>(canvas) + l.canvasSize, sizeof(size));
    if (!Sane(size[0]) || !Sane(size[1]) || size[0] <= 0.f || size[1] <= 0.f) return false;
    width = size[0];
    height = size[1];
    return true;
}

bool PutOnViewed(void* bagItem, float x, float y) {
    void* const screen = ResolvedScreen();
    if (!Active(screen) || !bagItem || !R::IsLive(bagItem) || g.dragging < 0 || !ResolveList(screen)) return false;
    if (PointerAt(screen, g.dragging)) return false;
    void* const canvas = DisplayCanvasOf(PointerAt(screen, g.component));
    void* const fn = canvas ? R::FindDispatchFunctionCached(R::ClassOf(screen), L"getMousePositionOnCanvas") : nullptr;
    if (!fn) return false;
    ParamFrame f(fn);
    float mouse[2] = {};
    if (!f.valid() || !f.Set<void*>(L"target", canvas) || !Call(screen, f) ||
        !f.GetRaw(L"ReturnValue", mouse, static_cast<int32_t>(sizeof(mouse))) || !Sane(mouse[0]) || !Sane(mouse[1]))
        return false;

    uint8_t* const base = static_cast<uint8_t*>(screen);
    float savedOffset[2] = {};
    float savedDelta[2] = {};
    std::memcpy(savedOffset, base + l.cursorOffset, sizeof(savedOffset));
    if (l.cursorDelta >= 0) std::memcpy(savedDelta, base + l.cursorDelta, sizeof(savedDelta));
    void* const savedHotbar = PointerAt(screen, l.hoverHotbar);
    void* const savedEquipment = PointerAt(screen, l.hoverEquipment);
    const bool savedRmb = GetBool(screen, l.dragRmb);
    const bool savedArmLeft = GetBool(screen, l.hoverArmLeft);
    const bool savedArmRight = GetBool(screen, l.hoverArmRight);
    const bool savedDelete = GetBool(screen, l.hoverDelete);

    const float offset[2] = {mouse[0] - x, mouse[1] - y};
    const float still[2] = {0.f, 0.f};
    std::memcpy(base + l.cursorOffset, offset, sizeof(offset));
    // The drop throws the widget by the cursor's speed before it is judged; a list click has none.
    if (l.cursorDelta >= 0) std::memcpy(base + l.cursorDelta, still, sizeof(still));
    SetPointer(screen, l.hoverHotbar, nullptr);
    SetPointer(screen, l.hoverEquipment, nullptr);
    SetBool(screen, l.dragRmb, false);
    SetBool(screen, l.hoverArmLeft, false);
    SetBool(screen, l.hoverArmRight, false);
    SetBool(screen, l.hoverDelete, false);

    const bool ran = DropOnViewed(bagItem);
    // The drop's own last step clears the drag; when the drop did not run, nothing did.
    if (!ran) SetPointer(screen, g.dragging, nullptr);

    std::memcpy(base + l.cursorOffset, savedOffset, sizeof(savedOffset));
    if (l.cursorDelta >= 0) std::memcpy(base + l.cursorDelta, savedDelta, sizeof(savedDelta));
    SetPointer(screen, l.hoverHotbar, savedHotbar);
    SetPointer(screen, l.hoverEquipment, savedEquipment);
    SetBool(screen, l.dragRmb, savedRmb);
    SetBool(screen, l.hoverArmLeft, savedArmLeft);
    SetBool(screen, l.hoverArmRight, savedArmRight);
    SetBool(screen, l.hoverDelete, savedDelete);
    return ran;
}

bool TakeFromViewed(void* containerItem) {
    void* const screen = ResolvedScreen();
    if (!Active(screen) || !containerItem || !R::IsLive(containerItem) || g.dragging < 0 || !ResolveList(screen))
        return false;
    if (PointerAt(screen, g.dragging)) return false;
    void* const fn = R::FindDispatchFunctionCached(R::ClassOf(screen), L"beginDrag");
    if (!fn || !R::FindDispatchFunctionCached(R::ClassOf(screen), L"dropDragged")) return false;
    ParamFrame f(fn);
    if (!f.valid() || !f.Set<void*>(L"item", containerItem)) return false;
    // A whole-entry press: the right-button and stack-split forms take units off the stack before the bag is asked.
    const bool savedRmb = GetBool(screen, l.dragRmb);
    const bool savedCtrl = GetBool(screen, l.stackCtrl);
    SetBool(screen, l.dragRmb, false);
    SetBool(screen, l.stackCtrl, false);
    const bool ran = Call(screen, f);
    SetBool(screen, l.dragRmb, savedRmb);
    SetBool(screen, l.stackCtrl, savedCtrl);
    const bool began = ran && PointerAt(screen, g.dragging) != nullptr;
    if (began) CallNoArgs(screen, L"dropDragged");
    else HideDragVisual(screen);
    CallNoArgs(screen, L"calculateAdditionalContainerVolume");
    return began;
}

}  // namespace ue_wrap::container_view
