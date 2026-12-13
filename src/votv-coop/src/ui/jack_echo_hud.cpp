// ui/jack_echo_hud.cpp -- see ui/jack_echo_hud.h.
//
// Reused (template rule): ui/hud's DrawLinkOcarina (pictures beside the paks loaded once on the render thread through
// overlay_backend, kept for the run, reloaded when the folder changes; the Toast font; ui::scale::S; an outlined text).
// Layout in 1080p px (S()), BL2's vending layout (bl2vendui layout.txt: the storage panel 292 x 539 at 1.5x, the
// header bar over it), the same numbers as jack_shop/scripts/make_jack_ui.py's mock.

#include "ui/jack_echo_hud.h"

#include "coop/player/jack_echo_shop.h"
#include "coop/world/hyperion_bots.h"
#include "l10n/l10n.h"
#include "ui/fonts.h"
#include "ui/overlay_backend.h"
#include "ui/scale.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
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

// The Hyperion bots' hold-E radial (coop/world/hyperion_bots), after VotV's own interaction radial (the Omega
// Kerfur's): a ring round the crosshair cut into one slice per command, the picked slice lit, the bot's present mode
// marked, its name in the middle. Not hold: the bot's name and the E hint under the crosshair.
void DrawBotMenu() {
    const coop::hyperion_bots::MenuHud m = coop::hyperion_bots::GetMenuHud();
    if (!m.aim && !m.open) return;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 c(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    if (!m.open) {
        char hint[96];
        if (m.hunt) l10n::Fmt(hint, sizeof(hint), l10n::T("Jack's EXP-Loader!   [Left click] hit it"));
        else if (m.busy) std::snprintf(hint, sizeof(hint), "%s is busy being stupid", m.name);
        else std::snprintf(hint, sizeof(hint), "%s   [hold E]", m.name);
        const float fs = S(17.f);
        const ImVec2 ts = Font()->CalcTextSizeA(fs, FLT_MAX, 0.f, hint);
        Text(dl, fs, ImVec2(c.x - ts.x * 0.5f, c.y + S(28.f)), m.hunt ? IM_COL32(255, 120, 90, 245) : IM_COL32(235, 235, 235, 235),
             hint);
        return;
    }
    const int n = std::max(1, std::min(10, m.count));
    const bool many = n > 4;   // the CL4P unit's Omega set: a wider ring so two-line labels fit their slices
    const float r0 = S(many ? 72.f : 62.f), r1 = S(many ? 200.f : 150.f), pi = 3.14159265f;
    const float slice = 2.f * pi / static_cast<float>(n);
    const float gap = 0.035f;
    for (int i = 0; i < n; ++i) {   // slice i is centred at i * slice, 0 straight up, clockwise
        const float mid = -pi * 0.5f + i * slice;
        const float a0 = mid - slice * 0.5f + gap, a1 = mid + slice * 0.5f - gap;
        const bool sel = i == m.sel;
        const bool off = m.off[i];   // greyed, as The Boss in the shop (Fix Power with nothing broken)
        dl->PathClear();
        dl->PathArcTo(c, r1, a0, a1, 32);
        dl->PathArcTo(c, r0, a1, a0, 32);
        dl->PathFillConcave(sel ? (off ? IM_COL32(110, 108, 104, 200) : IM_COL32(235, 235, 235, 215)) : IM_COL32(12, 12, 12, off ? 110 : 165));
        dl->PathClear();
        dl->PathArcTo(c, r1, a0, a1, 32);
        dl->PathArcTo(c, r0, a1, a0, 32);
        dl->PathStroke(IM_COL32(235, 235, 235, sel ? (off ? 150 : 255) : off ? 60 : 120), std::max(1.f, S(1.5f)), ImDrawFlags_Closed);
        const float rm = (r0 + r1) * 0.5f;
        const ImVec2 at(c.x + std::cos(mid) * rm, c.y + std::sin(mid) * rm);
        size_t longest = 0;   // the longest line of the label ("Fix\nTransformers")
        for (const char *l = m.opts[i], *e; *l; l = *e ? e + 1 : e) {
            e = std::strchr(l, '\n');
            if (!e) e = l + std::strlen(l);
            longest = std::max(longest, static_cast<size_t>(e - l));
        }
        const float fs = S(longest > 10 ? 14.f : many ? 16.f : 19.f);   // "Repair Generators" fits its slice
        const ImVec2 ts = Font()->CalcTextSizeA(fs, FLT_MAX, 0.f, m.opts[i]);
        float ly = at.y - ts.y * 0.5f;   // each line centred on its own
        for (const char *l = m.opts[i], *e; *l; l = *e ? e + 1 : e) {
            e = std::strchr(l, '\n');
            if (!e) e = l + std::strlen(l);
            char line[20] = {};
            std::memcpy(line, l, std::min<size_t>(sizeof(line) - 1, static_cast<size_t>(e - l)));
            const ImVec2 lt = Font()->CalcTextSizeA(fs, FLT_MAX, 0.f, line);
            const ImU32 ink = off ? IM_COL32(150, 145, 130, 255) : sel ? IM_COL32(15, 15, 15, 255) : IM_COL32(235, 235, 235, 255);
            Text(dl, fs, ImVec2(at.x - lt.x * 0.5f, ly), ink, line, !sel || off);
            ly += fs;
        }
        if (m.cmd[i] == m.mode)   // the mode it is in now
            dl->AddCircleFilled(ImVec2(at.x, at.y + ts.y * 0.5f + S(8.f)), S(3.f), sel ? IM_COL32(15, 15, 15, 255) : kYellow);
    }
    const float fs = S(14.f);
    const ImVec2 ts = Font()->CalcTextSizeA(fs, FLT_MAX, 0.f, m.name);
    Text(dl, fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32(235, 235, 235, 230), m.name);
    // the mouse's pick, a dot pulled from the middle toward the slice
    dl->AddCircleFilled(ImVec2(c.x + m.cx * (r0 - S(10.f)), c.y + m.cy * (r0 - S(10.f))), S(3.5f), IM_COL32(235, 235, 235, 230));
}

}  // namespace

bool Active() {
    const coop::jack_echo_shop::Hud h = coop::jack_echo_shop::GetHud();
    const coop::hyperion_bots::MenuHud m = coop::hyperion_bots::GetMenuHud();
    return h.open || h.statusS > 0.f || m.aim || m.open;
}

void Draw() {
    DrawBotMenu();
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
    // the stock, then The Boss (Kam 12-12: the real Jack's ECHO call, greyed out unless he is calling)
    for (int i = 0; i < h.count && i < 3; ++i) {
        const coop::jack_echo_shop::HudItem& it = h.items[i];
        const bool sel = i == h.sel;
        if (it.boss) {
            const float cy = py + S(190.f) + i * S(96.f);
            const ImVec2 a(px + S(28.f), cy), b(px + pw - S(28.f), cy + S(84.f));
            const bool on = it.enabled;
            const ImU32 fill = sel ? (on ? IM_COL32(255, 200, 40, 235) : IM_COL32(110, 100, 80, 220))
                                   : (on ? IM_COL32(40, 30, 4, 210) : IM_COL32(30, 28, 24, 190));
            dl->AddRectFilled(a, b, fill, S(6.f));
            dl->AddRect(a, b, sel ? IM_COL32(255, 230, 120, on ? 255 : 150) : IM_COL32(200, 160, 40, on ? 200 : 90), S(6.f), 0,
                        std::max(1.f, S(2.f)));
            if (g_tex.portrait) {
                const ImU32 tint = on ? IM_COL32(255, 255, 255, 255) : IM_COL32(120, 120, 120, 160);
                dl->AddImage(ui::overlay_backend::TextureRef(g_tex.portrait), ImVec2(a.x + S(8.f), cy + S(10.f)),
                             ImVec2(a.x + S(72.f), cy + S(74.f)), ImVec2(0, 0), ImVec2(1, 1), tint);
            }
            const ImU32 ink = !on ? IM_COL32(150, 145, 130, 255) : sel ? kInk : kYellow;
            Text(dl, S(20.f), ImVec2(a.x + S(84.f), cy + S(10.f)), ink, l10n::T("The Boss"), !sel || !on);
            char st[128];
            switch (it.bossState) {
            case 1: l10n::Fmt(st, sizeof(st), l10n::T("INCOMING CALL - [Enter] Answer")); break;
            case 2: l10n::Fmt(st, sizeof(st), l10n::T("Jack is calling - get %d m from everyone to answer"), it.rangeM); break;
            case 3: l10n::Fmt(st, sizeof(st), l10n::T("On the line with Jack")); break;
            default: l10n::Fmt(st, sizeof(st), l10n::T("No incoming call")); break;
            }
            const ImU32 stCol = it.bossState == 1 ? (sel ? kInk : IM_COL32(255, 120, 90, 255))
                              : it.bossState == 2 ? IM_COL32(255, 160, 110, 255)
                                                  : (sel && on ? kInk : IM_COL32(170, 165, 150, 255));
            Text(dl, S(15.f), ImVec2(a.x + S(84.f), cy + S(36.f)), stCol, st, !(sel && on));
            Text(dl, S(13.f), ImVec2(a.x + S(84.f), cy + S(58.f)), IM_COL32(170, 165, 150, 255),
                 l10n::T("Hyperion HQ, private line"), true);
            continue;
        }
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
