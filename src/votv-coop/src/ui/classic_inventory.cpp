// ui/classic_inventory.cpp -- see ui/classic_inventory.h.
#include "ui/classic_inventory.h"

#include "coop/items/classic_inventory.h"
#include "l10n/l10n.h"
#include "ui/scale.h"

#include <windows.h>

#include <atomic>
#include <vector>

#include "imgui.h"

namespace ui::classic_inventory {
namespace {

namespace CI = coop::classic_inventory;
using ui::scale::S;

std::atomic<bool>     g_faulted{false};
std::atomic<int>      g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};   // the window's rectangle, client pixels
std::atomic<unsigned> g_held{0};                            // the buttons the list took down

// Render thread only.
CI::Snapshot g_snap;
uint32_t     g_serial = 0;
uint64_t     g_clickMs = 0;   // the last click that asked a move

bool Inside(int x, int y) {
    return x >= g_x0.load(std::memory_order_relaxed) && x < g_x1.load(std::memory_order_relaxed) &&
           y >= g_y0.load(std::memory_order_relaxed) && y < g_y1.load(std::memory_order_relaxed);
}

const char* StatusText(CI::Status s) {
    switch (s) {
    case CI::Status::None:        return " ";
    case CI::Status::NoContainer: return l10n::T("Open a container to move items.");
    case CI::Status::Busy:        return l10n::T("A drag or a selection is active on the grid.");
    case CI::Status::Wait:        return l10n::T("One moment, the last move is still going through.");
    case CI::Status::Changed:     return l10n::T("The list changed, try again.");
    case CI::Status::Unavailable: return l10n::T("That can't be moved from the list right now.");
    case CI::Status::TooMany:     return l10n::T("Too many items to move from the list.");
    case CI::Status::NotMovedYet: return l10n::T("Not moved yet: waiting for the host, or there is no room.");
    case CI::Status::TakeFailed:  return l10n::T("Could not take it (no room in your bag, or the host refused).");
    }
    return " ";
}

void Header(const char* title, const CI::Totals& t) {
    if (t.known) ImGui::Text("%s   %.1f / %.1f", title, t.used, t.max);
    else         ImGui::TextUnformatted(title);
}

// One click asks one move. The rows shift up under the pointer when an entry leaves, so the second click of a double
// click would move the next entry.
void AskMove(CI::Side side, const CI::Row& r) {
    const uint64_t now = ::GetTickCount64();
    if (now - g_clickMs < ::GetDoubleClickTime()) return;
    g_clickMs = now;
    CI::RequestMove(side, r.index, r.hash);
}

void DrawRows(const char* id, const std::vector<CI::Row>& rows, CI::Side side, const ImVec2& size) {
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV;
    if (!ImGui::BeginTable(id, 3, flags, size)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(l10n::Label(l10n::T("Item"), "item"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(l10n::Label(l10n::T("Count"), "count"), ImGuiTableColumnFlags_WidthFixed, S(56.f));
    ImGui::TableSetupColumn(l10n::Label(l10n::T("Volume"), "volume"), ImGuiTableColumnFlags_WidthFixed, S(72.f));
    ImGui::TableHeadersRow();
    for (const CI::Row& r : rows) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(r.index);
        if (ImGui::Selectable(r.name.empty() ? "?" : r.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns))
            AskMove(side, r);
        ImGui::PopID();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", static_cast<unsigned>(r.amount));
        ImGui::TableSetColumnIndex(2);
        if (r.volumeKnown) ImGui::Text("%.1f", r.volume);
        else               ImGui::TextDisabled("--");
    }
    ImGui::EndTable();
}

void DrawSide(const char* title, const char* id, const std::vector<CI::Row>& rows, bool readable,
              const CI::Totals& totals, CI::Side side, const ImVec2& size) {
    ImGui::BeginGroup();
    Header(title, totals);
    if (readable) DrawRows(id, rows, side, size);
    else          ImGui::TextDisabled("%s", l10n::T("Too many items to list."));
    ImGui::EndGroup();
}

}  // namespace

bool IsShown() {
    return !g_faulted.load(std::memory_order_relaxed) && CI::Shown();
}

void DisableAfterFault() {
    g_faulted.store(true, std::memory_order_relaxed);
    g_held.store(0, std::memory_order_relaxed);
}

bool MouseHeld() { return g_held.load(std::memory_order_relaxed) != 0; }

void DropMouse() { g_held.store(0, std::memory_order_relaxed); }

int RouteMouse(void* hwndRaw, unsigned msg, intptr_t lParam, bool shown) {
    unsigned bit = 0;
    bool down = false;
    switch (msg) {
    case WM_MOUSEMOVE:
        return shown ? 1 : 0;
    case WM_MOUSEWHEEL: {
        if (!shown) return 0;
        POINT pt{static_cast<int>(static_cast<short>(LOWORD(lParam))), static_cast<int>(static_cast<short>(HIWORD(lParam)))};
        if (!::ScreenToClient(static_cast<HWND>(hwndRaw), &pt)) return 0;
        return Inside(pt.x, pt.y) ? 2 : 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: bit = 1; down = true; break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: bit = 2; down = true; break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: bit = 4; down = true; break;
    case WM_LBUTTONUP: bit = 1; break;
    case WM_RBUTTONUP: bit = 2; break;
    case WM_MBUTTONUP: bit = 4; break;
    default:
        return 0;
    }
    if (down) {
        const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        if (!shown || !Inside(x, y)) return 0;
        g_held.fetch_or(bit, std::memory_order_relaxed);
        return 2;
    }
    if ((g_held.load(std::memory_order_relaxed) & bit) == 0) return 0;
    g_held.fetch_and(~bit, std::memory_order_relaxed);
    return 2;
}

void Render() {
    CI::CopySnapshotIfNewer(g_serial, g_snap);
    const CI::Snapshot& s = g_snap;

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 pos(io.DisplaySize.x * 0.14f, io.DisplaySize.y * 0.08f);
    const ImVec2 size(io.DisplaySize.x * 0.72f, io.DisplaySize.y * 0.66f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(1.0f);
    g_x0.store(static_cast<int>(pos.x), std::memory_order_relaxed);
    g_y0.store(static_cast<int>(pos.y), std::memory_order_relaxed);
    g_x1.store(static_cast<int>(pos.x + size.x), std::memory_order_relaxed);
    g_y1.store(static_cast<int>(pos.y + size.y), std::memory_order_relaxed);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##coop_classic_inventory", nullptr, flags)) {
        ImGui::TextUnformatted(l10n::T("Inventory"));
        ImGui::SameLine();
        ImGui::TextDisabled("%s", s.hasBox ? l10n::T("Click an item to move it to the other side.")
                                           : l10n::T("Open a container to move items."));
        ImGui::TextUnformatted(StatusText(s.status));

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float colW = s.hasBox ? (avail.x - gap) * 0.5f : avail.x;
        const float listH = avail.y - ImGui::GetTextLineHeightWithSpacing();
        const ImVec2 listSize(colW, listH > S(40.f) ? listH : S(40.f));
        DrawSide(l10n::T("You carry"), "##classic_bag", s.bag, s.bagReadable, s.bagVolume, CI::Side::Bag, listSize);
        if (s.hasBox) {
            ImGui::SameLine();
            DrawSide(l10n::T("Container"), "##classic_box", s.box, s.boxReadable, s.boxVolume, CI::Side::Box,
                     listSize);
        }
    }
    ImGui::End();
}

}  // namespace ui::classic_inventory
