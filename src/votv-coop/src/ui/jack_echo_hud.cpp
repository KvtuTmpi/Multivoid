// ui/jack_echo_hud.cpp -- see ui/jack_echo_hud.h.
//
// Reused (template rule): ui/hud's DrawLinkOcarina (pictures beside the paks loaded once on the render thread through
// overlay_backend, kept for the run, reloaded when the folder changes; the Toast font; ui::scale::S; an outlined text).
// Layout in 1080p px (S()), BL2's vending layout (bl2vendui layout.txt: the storage panel 292 x 539 at 1.5x, the
// header bar over it), the same numbers as jack_shop/scripts/make_jack_ui.py's mock.

#include "ui/jack_echo_hud.h"

#include "coop/player/jack_echo_shop.h"
#include "ui/fonts.h"
#include "ui/overlay_backend.h"
#include "ui/scale.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>

namespace ui::jack_echo_hud {
namespace {

using ui::scale::S;

struct Tex {
    std::wstring dir;
    bool tried = false;
    void* panel = nullptr;
    void* header = nullptr;
    void* portrait = nullptr;
    void* logo = nullptr;
    void* icon[2] = {};
};
Tex g_tex;

void LoadTex() {
    const std::wstring dir = coop::jack_echo_shop::UiDir();
    if (g_tex.tried && dir == g_tex.dir) return;
    for (void** t : {&g_tex.panel, &g_tex.header, &g_tex.portrait, &g_tex.logo, &g_tex.icon[0], &g_tex.icon[1]}) {
        if (*t) ui::overlay_backend::DestroyTexture(*t);
        *t = nullptr;
    }
    g_tex.tried = true;
    g_tex.dir = dir;
    if (dir.empty()) return;
    int w = 0, h = 0;
    auto load = [&](const wchar_t* f) {
        return ui::overlay_backend::CreateTextureFromImageFile((dir + f).c_str(), &w, &h);
    };
    g_tex.panel = load(L"panel.png");
    g_tex.header = load(L"header.png");
    g_tex.portrait = load(L"portrait_jack.png");
    g_tex.logo = load(L"logo_hyperion.png");
    g_tex.icon[0] = load(L"icon_claptrap.png");
    g_tex.icon[1] = load(L"icon_loader.png");
}

ImFont* Font() {
    ImFont* f = ui::fonts::FontFor(ui::fonts::Role::Toast);
    return f ? f : ImGui::GetFont();
}

void Text(ImDrawList* dl, float size, const ImVec2& at, ImU32 col, const char* s, bool outline = true) {
    ImFont* f = Font();
    if (outline) {
        const ImU32 o = IM_COL32(0, 0, 0, 200);
        const float d = std::max(1.f, S(1.f));
        for (const ImVec2& off : {ImVec2(-d, 0), ImVec2(d, 0), ImVec2(0, -d), ImVec2(0, d)})
            dl->AddText(f, size, ImVec2(at.x + off.x, at.y + off.y), o, s);
    }
    dl->AddText(f, size, at, col, s);
}

void Image(ImDrawList* dl, void* t, const ImVec2& a, const ImVec2& b) {
    if (t) dl->AddImage(ui::overlay_backend::TextureRef(t), a, b);
}

std::string Points(int n) {
    std::string s = std::to_string(n < 0 ? -n : n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return n < 0 ? "-" + s : s;
}

constexpr ImU32 kYellow = IM_COL32(255, 214, 64, 255);
constexpr ImU32 kInk = IM_COL32(20, 14, 0, 255);
constexpr ImU32 kCream = IM_COL32(240, 230, 200, 255);

}  // namespace

bool Active() {
    const coop::jack_echo_shop::Hud h = coop::jack_echo_shop::GetHud();
    return h.open || h.statusS > 0.f;
}

void Draw() {
    const coop::jack_echo_shop::Hud h = coop::jack_echo_shop::GetHud();
    if (!h.open && h.statusS <= 0.f) return;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!h.open) {   // the answer after the menu closed: a line over the toolbelt
        const float fs = S(20.f);
        const ImVec2 ts = Font()->CalcTextSizeA(fs, FLT_MAX, 0.f, h.status);
        const ImU32 col = h.statusBad ? IM_COL32(255, 120, 90, 255) : kYellow;
        Text(dl, fs, ImVec2(io.DisplaySize.x * 0.5f - ts.x * 0.5f, io.DisplaySize.y - S(170.f)), col, h.status);
        return;
    }
    LoadTex();
    const float pw = S(460.f), ph = S(600.f);
    const float px = io.DisplaySize.x * 0.5f - pw * 0.5f, py = io.DisplaySize.y * 0.5f - ph * 0.5f;
    // the panel and its header bar
    if (g_tex.panel) Image(dl, g_tex.panel, ImVec2(px, py), ImVec2(px + pw, py + ph));
    else {
        dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph), IM_COL32(60, 46, 8, 225), S(10.f));
        dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph), kYellow, S(10.f), 0, std::max(1.f, S(3.f)));
    }
    if (g_tex.header) Image(dl, g_tex.header, ImVec2(px + S(10.f), py + S(8.f)), ImVec2(px + pw - S(10.f), py + S(60.f)));
    else dl->AddRectFilled(ImVec2(px + S(10.f), py + S(8.f)), ImVec2(px + pw - S(10.f), py + S(60.f)),
                           IM_COL32(150, 120, 20, 240), S(6.f));
    Text(dl, S(20.f), ImVec2(px + S(40.f), py + S(20.f)), kInk, "HYPERION ECHO", false);
    // Jack, his points, the logo
    Image(dl, g_tex.portrait, ImVec2(px + S(18.f), py + S(70.f)), ImVec2(px + S(114.f), py + S(166.f)));
    Image(dl, g_tex.logo, ImVec2(px + pw - S(74.f), py + S(78.f)), ImVec2(px + pw - S(18.f), py + S(134.f)));
    Text(dl, S(21.f), ImVec2(px + S(126.f), py + S(80.f)), kYellow, "Handsome Jack");
    char line[96];
    if (h.pointsKnown) std::snprintf(line, sizeof(line), "Points: %s", Points(h.points).c_str());
    else std::snprintf(line, sizeof(line), "Points: --");
    Text(dl, S(17.f), ImVec2(px + S(126.f), py + S(108.f)), kCream, line);
    Text(dl, S(15.f), ImVec2(px + S(126.f), py + S(132.f)), kCream, "Delivered by Moonshot");
    // the stock
    for (int i = 0; i < h.count && i < 2; ++i) {
        const coop::jack_echo_shop::HudItem& it = h.items[i];
        const bool sel = i == h.sel;
        const float cy = py + S(190.f) + i * S(96.f);
        const ImVec2 a(px + S(28.f), cy), b(px + pw - S(28.f), cy + S(84.f));
        dl->AddRectFilled(a, b, sel ? IM_COL32(255, 200, 40, 235) : IM_COL32(40, 30, 4, 210), S(6.f));
        dl->AddRect(a, b, sel ? IM_COL32(255, 230, 120, 255) : IM_COL32(200, 160, 40, 200), S(6.f), 0,
                    std::max(1.f, S(2.f)));
        Image(dl, g_tex.icon[i], ImVec2(a.x + S(8.f), cy + S(10.f)), ImVec2(a.x + S(72.f), cy + S(74.f)));
        const ImU32 ink = sel ? kInk : kYellow;
        Text(dl, S(20.f), ImVec2(a.x + S(84.f), cy + S(10.f)), ink, it.name, !sel);
        if (it.out) std::snprintf(line, sizeof(line), "Deployed");
        else if (it.cooldownS > 0.f) std::snprintf(line, sizeof(line), "Next Moonshot in %d s", static_cast<int>(it.cooldownS + 0.99f));
        else if (it.price > 0) std::snprintf(line, sizeof(line), "%s pts", Points(it.price).c_str());
        else std::snprintf(line, sizeof(line), "pricing...");
        Text(dl, S(16.f), ImVec2(a.x + S(84.f), cy + S(36.f)), sel ? kInk : kCream, line, !sel);
        Text(dl, S(13.f), ImVec2(a.x + S(84.f), cy + S(58.f)), sel ? IM_COL32(60, 44, 0, 255) : IM_COL32(200, 190, 160, 255),
             it.blurb, !sel);
    }
    // the answer and the keys
    if (h.waiting || h.statusS > 0.f) {
        const char* s = h.statusS > 0.f ? h.status : "Placing the order with Hyperion...";
        Text(dl, S(16.f), ImVec2(px + S(32.f), py + ph - S(86.f)), h.statusBad ? IM_COL32(255, 120, 90, 255) : kYellow, s);
    }
    Text(dl, S(15.f), ImVec2(px + S(32.f), py + ph - S(46.f)), kCream, "[Up/Down] Select   [Enter] Buy   [Q/Esc] Close");
}

}  // namespace ui::jack_echo_hud
