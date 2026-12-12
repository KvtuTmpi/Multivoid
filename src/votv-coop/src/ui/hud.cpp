// ui/hud.cpp -- see ui/hud.h.

#include "ui/hud.h"

#include "coop/comms/chat_feed.h"
#include "coop/dev/object_overlay.h"
#include "coop/items/radio_walkie.h"
#include "coop/dev/ragdoll_bone_overlay.h"
#include "coop/player/link_ocarina.h"
#include "coop/player/link_sword.h"
#include "coop/player/miku_quirks.h"
#include "coop/player/nameplate.h"
#include "coop/text/utf8_codec.h"
#include "coop/player/nick_color.h"
#include "coop/voice/voice_chat.h"
#include "ui/chat_view.h"
#include "ui/fonts.h"
#include "ui/jack_echo_hud.h"
#include "ui/link_format.h"
#include "ui/overlay_backend.h"
#include "ui/scale.h"
#include "ui/voice_icons.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <string>

namespace ui::hud {
namespace {

using ui::scale::S;  // 1080p-authored px -> live-resolution px (ui/scale.h)

// The nameplate base text size in px, the size up close. The whole plate scales down with
// distance (about 1/distance, computed by the nameplate module), so it stays proportional to
// the peer's on-screen body instead of looming over a far, shrunken character; 16 px reads at
// a few metres without dominating when a peer stands next to you. Distance also fades the
// opacity, and the scale is capped at 1, so the plate is never bigger than this.
constexpr float kNickPx = 16.f;

// Draw `text` at `size` with a cheap outline, a 4-way offset of about 1 px at 1080p and
// proportional above, so it stays legible over any scene.
void TextOutlined(ImDrawList* dl, ImFont* font, float size, ImVec2 pos,
                  ImU32 col, ImU32 outline, const char* text) {
    const float o = std::max(1.f, S(1.f));
    dl->AddText(font, size, ImVec2(pos.x - o, pos.y), outline, text);
    dl->AddText(font, size, ImVec2(pos.x + o, pos.y), outline, text);
    dl->AddText(font, size, ImVec2(pos.x, pos.y - o), outline, text);
    dl->AddText(font, size, ImVec2(pos.x, pos.y + o), outline, text);
    dl->AddText(font, size, pos, col, text);
}

void DrawNameplate(ImDrawList* dl, const coop::nameplate::Plate& p) {
    // A plate has one parenthetical slot, so it cannot say "not applicable" the way the
    // scoreboard's cell can; it shows a number or nothing, and a negative ping renders as a bare
    // name, meaning not sampled yet. A client reads its own roster row for the host's ping, since
    // host and client are one link with one RTT; host-side the host's own row is local, and you
    // never see your own plate. The number is formatted by the shared renderer. The name and the
    // ping are drawn as two pieces (one colour each) but centred as one unit, see the anchor
    // below; the cost is that the nick's centre sits half the suffix's width left of the bar's
    // centre and slides sideways as the latency gains or loses a digit.
    char nickTxt[coop::text::kNickBufBytes];
    std::snprintf(nickTxt, sizeof(nickTxt), "%s", p.nick);
    char pingTxt[20] = {};
    if (p.linkKind != coop::net::LinkKind::Local && p.ping >= 0) {
        char pb[16];
        ui::link_format::FormatPing(p.ping, p.linkKind, pb, sizeof(pb));
        std::snprintf(pingTxt, sizeof(pingTxt), " (%s)", pb);
    }

    // Occlusion, the minecraft nametag shape: a peer behind world geometry keeps a readable plate,
    // but the whole unit (the nick and the health bar; the badge and the outline ride the same
    // alpha) goes grey and half-transparent, so behind-something reads at a glance and nothing
    // vanishes. The hurt flash keeps priority.
    const float a = std::clamp(p.alpha, 0.f, 1.f) * (p.occluded ? 0.5f : 1.f);
    const ImU32 white   = IM_COL32(255, 255, 255, static_cast<int>(a * 245.f));
    const ImU32 gray    = IM_COL32(158, 158, 164, static_cast<int>(a * 245.f));
    const ImU32 red     = IM_COL32(255, 48, 48, static_cast<int>(a * 255.f));
    const ImU32 outline = IM_COL32(0, 0, 0, static_cast<int>(a * 215.f));
    // The peer's custom nick colour replaces the white base; the flash and occluded colours keep
    // priority, since a hurt or hidden peer must read as such regardless of the cosmetic pick.
    const ImU32 base = coop::nick_color::IsCustom(p.colorRGB)
        ? IM_COL32(coop::nick_color::R(p.colorRGB), coop::nick_color::G(p.colorRGB),
                   coop::nick_color::B(p.colorRGB), static_cast<int>(a * 245.f))
        : white;
    const ImU32 textCol = p.flash ? red : (p.occluded ? gray : base);

    // The distance size scale: the whole plate (text, bar, box, gaps) scales as one unit, so a far
    // peer's label stays proportional to their shrunken body. The scale is 1 up close, capped, and
    // shrinks about 1/distance to a legible floor.
    const float s = std::clamp(p.scale, 0.20f, 1.f);
    const float px = S(kNickPx) * s;
    const float barW = S(44.f) * s, barH = S(5.f) * s;
    const float gap = S(10.f) * s;    // nick sits sz.y + gap above the head anchor
    const float barGap = S(4.f) * s;  // bar sits barGap below the anchor

    ImFont* font = ui::fonts::FontFor(ui::fonts::Role::Nameplate);  // per-role font (F1 > Interface)
    if (!font) font = ImGui::GetFont();
    // Measured separately because they carry one colour each and are drawn as two calls, not
    // because the anchor centres the nick alone; it does not.
    const ImVec2 sz     = font->CalcTextSizeA(px, FLT_MAX, 0.f, nickTxt);
    const ImVec2 pingSz = pingTxt[0] ? font->CalcTextSizeA(px, FLT_MAX, 0.f, pingTxt)
                                     : ImVec2(0.f, 0.f);

    // The overhead chat bubble rows, split before the on-screen clamp so the clamp can reserve the
    // bubble's height; an unclamped stack rendered off the top when looking up at a nearby peer.
    const float bpx = px * 0.88f;
    const float rowH = bpx + S(1.f) * s;
    constexpr int kMaxRows = 5;
    struct BubbleRow { const char* b; const char* e; };
    BubbleRow rows[kMaxRows];
    int nRows = 0;
    if (p.bubbleAlpha > 0.f && p.bubble[0]) {
        const float wrapW = S(240.f) * s;
        const char* sPtr = p.bubble;
        const char* bEnd = p.bubble + std::strlen(p.bubble);
        while (sPtr < bEnd && nRows < kMaxRows) {
            const char* rowEnd = font->CalcWordWrapPositionA(bpx / font->LegacySize, sPtr, bEnd, wrapW);
            if (rowEnd == sPtr) rowEnd = sPtr + 1;  // never stall on a single overlong glyph
            rows[nRows++] = {sPtr, rowEnd};
            sPtr = rowEnd;
            while (sPtr < bEnd && *sPtr == ' ') ++sPtr;  // swallow the wrap-point space
        }
    }
    const float bubbleH = nRows > 0 ? rowH * static_cast<float>(nRows) + S(4.f) * s : 0.f;

    // Keep the whole nameplate on-screen: a peer in front of you whose head sits past a screen
    // edge still shows the label at the edge instead of vanishing.
    const ImGuiIO& io = ImGui::GetIO();
    const float m = S(6.f);
    // The whole label is centred on the bar, the nick and the ping as one unit, so the plate is
    // symmetric about the anchor. The known cost is accepted: the nick shifts a few pixels when
    // the ping gains or loses a digit; do not change it back to nick-only centring. MTA's
    // nametags do the same, drawing the whole string centred on the health bar's X.
    const float labelW = sz.x + pingSz.x;
    const float ext = std::max(labelW, barW) * 0.5f;
    const float loX = m + ext, hiX = io.DisplaySize.x - m - ext;
    const float ax = (loX <= hiX) ? std::clamp(p.x, loX, hiX) : p.x;
    const float ay = std::clamp(p.y, m + sz.y + gap + bubbleH, io.DisplaySize.y - m - barH - barGap);
    const ImVec2 textPos(ax - labelW * 0.5f, ay - sz.y - gap);
    const ImVec2 bp(ax - barW * 0.5f, ay - barGap);

    // The plate extents (the nick and bar union), kept for the voice-badge anchor below. No
    // backing box is drawn: readability rides the text outline and the health bar's own outline.
    const float padX = S(6.f) * s, padY = S(3.f) * s;
    const ImVec2 boxMin(std::min(textPos.x, bp.x) - padX, textPos.y - padY);
    const ImVec2 boxMax(std::max(textPos.x + sz.x + pingSz.x, bp.x + barW) + padX,
                        bp.y + barH + padY);

    TextOutlined(dl, font, px, textPos, textCol, outline, nickTxt);
    // The annotation hangs off the nick's right edge, but the pair is centred as one unit (the
    // anchor above), so this is a layout continuation, not an exemption from the centring.
    if (pingTxt[0]) {
        TextOutlined(dl, font, px, ImVec2(textPos.x + sz.x, textPos.y),
                     textCol, outline, pingTxt);
    }

    // The overhead chat bubble, the MTA and SAMP shape: the peer's last chat message, word-wrapped
    // and centred above the nick, its own hold and fade multiplied into the plate's distance and
    // occlusion alpha. Outlined text only, no backing box, like the plate. The rows were split
    // above, before the clamp, which reserved their height; capped, so a max-length line cannot
    // tower over the scene.
    if (nRows > 0) {
        const float ba = a * std::clamp(p.bubbleAlpha, 0.f, 1.f);
        const ImU32 bCol = IM_COL32(255, 255, 255, static_cast<int>(ba * 235.f));
        const ImU32 bOut = IM_COL32(0, 0, 0, static_cast<int>(ba * 205.f));
        float y = textPos.y - S(4.f) * s - rowH * static_cast<float>(nRows);
        for (int r = 0; r < nRows; ++r) {
            char buf[224];
            const size_t len = std::min(static_cast<size_t>(rows[r].e - rows[r].b),
                                        sizeof(buf) - 1);
            std::memcpy(buf, rows[r].b, len);
            buf[len] = '\0';
            const ImVec2 rsz = font->CalcTextSizeA(bpx, FLT_MAX, 0.f, buf);
            TextOutlined(dl, font, bpx, ImVec2(ax - rsz.x * 0.5f, y), bCol, bOut, buf);
            y += rowH;
        }
    }

    // The health bar. While occluded the fill stays red, a darker and more transparent red than
    // the normal fill; `a` already carries the occlusion halving, so the lower constant stacks on
    // it. The nick takes the grey treatment; the hurt flash wins.
    const float frac = std::clamp(p.healthPct / 100.f, 0.f, 1.f);
    dl->AddRectFilled(bp, ImVec2(bp.x + barW, bp.y + barH), IM_COL32(0, 0, 0, static_cast<int>(a * 160.f)));
    const ImU32 fillCol = p.flash    ? red
                        : p.occluded ? IM_COL32(120, 18, 18, static_cast<int>(a * 220.f))
                                     : IM_COL32(190, 30, 30, static_cast<int>(a * 235.f));
    dl->AddRectFilled(bp, ImVec2(bp.x + barW * frac, bp.y + barH), fillCol);
    dl->AddRect(bp, ImVec2(bp.x + barW, bp.y + barH), IM_COL32(0, 0, 0, static_cast<int>(a * 200.f)));

    // The voice badge: right of the plate extents, scaled and faded with it.
    if (p.voiceIcon != 0) {
        const float ih = S(13.f) * s;
        ui::voice_icons::Draw(dl, ImVec2(boxMax.x + S(4.f) * s + ih * 0.5f,
                                         (boxMin.y + boxMax.y) * 0.5f),
                              ih, static_cast<coop::voice_chat::VoiceIcon>(p.voiceIcon), a);
    }
}

void DrawNameplates() {
    coop::nameplate::Snapshot ns;
    coop::nameplate::GetSnapshot(ns);
    if (ns.count <= 0) return;
    // The background draw list: over the game scene but under every ImGui window, since nameplates
    // are the lowest-priority layer and the scoreboard, the voice panel and the browser must never
    // be overdrawn by a plate. It renders in the same draw data as everything else, so the
    // screenshot grab captures it; it never hit-tests input.
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < ns.count; ++i) {
        const auto& p = ns.plates[i];
        if (!p.onScreen || p.alpha <= 0.02f) continue;
        DrawNameplate(dl, p);
    }
}

// The dev object-overlay labels: a small anchor dot at each projected object and up to three
// stacked text lines (names, net identity, physics layers; empty lines skipped). Line 1 is
// tinted by tracking kind, so the problem class jumps out: cyan is a wire mirror, green a
// tracked local, orange an untracked local-only object, the kind that cannot mirror-sync.
void DrawObjectOverlay() {
    namespace OO = coop::dev::object_overlay;
    if (!OO::IsEnabled()) return;
    OO::Snapshot os;
    OO::GetSnapshot(os);

    ImDrawList* dl = ImGui::GetBackgroundDrawList();  // under windows, like the nameplates
    ImFont* font = ImGui::GetFont();
    const ImGuiIO& io = ImGui::GetIO();

    // The always-on status line, top right: proves the overlay is live and shows the in-range
    // tracked and untracked counts even when no label is on screen.
    if (os.status[0]) {
        const float statusPx = S(13.f);
        const ImVec2 sz = font->CalcTextSizeA(statusPx, FLT_MAX, 0.f, os.status);
        TextOutlined(dl, font, statusPx,
                     ImVec2(io.DisplaySize.x - sz.x - S(10.f), S(8.f)),
                     IM_COL32(255, 235, 130, 235), IM_COL32(0, 0, 0, 200), os.status);
    }

    for (int i = 0; i < os.count; ++i) {
        const auto& L = os.labels[i];
        if (L.alpha <= 0.02f) continue;
        // Cull labels projected outside the viewport; a small margin keeps a label attached to an
        // object sliding off the edge from popping.
        const float cm = S(60.f);
        if (L.x < -cm || L.y < -cm ||
            L.x > io.DisplaySize.x + cm || L.y > io.DisplaySize.y + cm) continue;

        // The same billboard shape as the nameplates: base size up close, about 1/distance shrink
        // to a legible floor.
        const float s = (L.dist <= 600.f) ? 1.f : std::max(600.f / L.dist, 0.45f);
        const float a = std::clamp(L.alpha, 0.f, 1.f);

        ImU32 kindCol;
        switch (L.kind) {
            case 0:  kindCol = IM_COL32(110, 205, 255, static_cast<int>(a * 245.f)); break;
            case 1:  kindCol = IM_COL32(150, 255, 150, static_cast<int>(a * 245.f)); break;
            default: kindCol = IM_COL32(255, 170, 64,  static_cast<int>(a * 255.f)); break;
        }
        const ImU32 grey    = IM_COL32(225, 225, 225, static_cast<int>(a * 225.f));
        const ImU32 outline = IM_COL32(0, 0, 0, static_cast<int>(a * 210.f));

        dl->AddCircleFilled(ImVec2(L.x, L.y), S(2.5f) * s, kindCol);

        const float px1 = S(13.f) * s, px2 = S(11.f) * s;
        float tx = L.x + S(7.f) * s;
        float ty = L.y - S(6.f) * s;
        if (L.line1[0]) { TextOutlined(dl, font, px1, ImVec2(tx, ty), kindCol, outline, L.line1); ty += px1 + S(1.f); }
        if (L.line2[0]) { TextOutlined(dl, font, px2, ImVec2(tx, ty), grey, outline, L.line2);   ty += px2 + S(1.f); }
        if (L.line3[0]) { TextOutlined(dl, font, px2, ImVec2(tx, ty), grey, outline, L.line3);   ty += px2 + S(1.f); }
        if (L.line4[0]) {
            // The health or process ramp: green when full, through yellow, red when empty; grey
            // when no maximum is known, since a bare pool has no meaningful fraction.
            ImU32 hcol = grey;
            if (L.healthFrac >= 0.f) {
                const float f = L.healthFrac;
                const int rr = static_cast<int>(255.f * std::min(1.f, 2.f - 2.f * f));
                const int gg = static_cast<int>(255.f * std::min(1.f, 2.f * f));
                hcol = IM_COL32(rr, gg, 40, static_cast<int>(a * 245.f));
            }
            TextOutlined(dl, font, px2, ImVec2(tx, ty), hcol, outline, L.line4);
        }
    }
}

}  // namespace

bool IsActive() {
    // The live-lines check covers only live lines; the reveal check is the other half: while the
    // chat history is on screen, including the fade-out after a close, the frame must keep being
    // built even if every live line expired, or the fade draws zero frames and the block vanishes
    // instead of dimming.
    return coop::nameplate::HasAny() || coop::chat_feed::HasAny() ||
           coop::chat_feed::RevealActive() ||
           coop::dev::object_overlay::IsEnabled() ||
           coop::dev::ragdoll_bone_overlay::IsEnabled() ||
           coop::voice_chat::Enabled() ||  // the local mic indicator works before a join too
           coop::radio_walkie::GetHud().show ||
           coop::miku_quirks::GetHud().show ||
           coop::link_ocarina::GetHud().slotShown ||
           ui::jack_echo_hud::Active();
}

// The local voice indicator: a compact bottom-left icon (talking, whispering, muted,
// disconnected; push-to-talk idle shows nothing). Reads the published snapshot, since this
// runs on the render thread and the live chain walks game-thread state.
void DrawLocalVoiceIcon() {
    coop::voice_chat::UiSnapshot vs;
    coop::voice_chat::GetUiSnapshot(vs);
    if (!vs.enabled || !vs.started) return;
    const auto icon = static_cast<coop::voice_chat::VoiceIcon>(vs.localIcon);
    if (icon == coop::voice_chat::VoiceIcon::None) return;
    // Hide the disconnected badge when solo: a lone host or client has not failed at anything,
    // there is nobody to talk to yet, and the no-signal glyph was noise that vanished the instant
    // a peer joined. With a peer present the icon means a real transport-down state.
    if (icon == coop::voice_chat::VoiceIcon::Disconnected && !coop::nameplate::HasAny()) return;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();  // under windows, like the nameplates
    // Offset right of the left edge so it clears the game's native bottom-left vitals column (the
    // food and stamina icons and their numbers); a compact badge near the bottom edge.
    ui::voice_icons::Draw(dl, ImVec2(S(170.f), io.DisplaySize.y - S(36.f)), S(28.f), icon, 0.9f);
}

// The dev ragdoll skeleton overlay: bone-to-parent lines and joint dots for every active
// ragdoll body. Orange is the local player's own native ragdoll; cyan a remote peer's mirror
// body.
void DrawRagdollBones() {
    namespace RB = coop::dev::ragdoll_bone_overlay;
    if (!RB::IsEnabled()) return;
    RB::Snapshot rs;
    RB::GetSnapshot(rs);

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImGuiIO& io = ImGui::GetIO();

    if (rs.status[0]) {
        const float statusPx = S(13.f);
        const ImVec2 sz = font->CalcTextSizeA(statusPx, FLT_MAX, 0.f, rs.status);
        TextOutlined(dl, font, statusPx,
                     ImVec2(io.DisplaySize.x - sz.x - S(10.f), S(26.f)),
                     IM_COL32(255, 190, 120, 235), IM_COL32(0, 0, 0, 200), rs.status);
    }

    for (int i = 0; i < rs.count; ++i) {
        const auto& L = rs.lines[i];
        // Cull segments fully outside the viewport; the margin keeps partially visible limbs.
        const float m = S(80.f);
        if ((L.x1 < -m && L.x2 < -m) || (L.y1 < -m && L.y2 < -m) ||
            (L.x1 > io.DisplaySize.x + m && L.x2 > io.DisplaySize.x + m) ||
            (L.y1 > io.DisplaySize.y + m && L.y2 > io.DisplaySize.y + m)) continue;
        const ImU32 col = (L.kind == 0) ? IM_COL32(255, 170, 64, 235)    // local native ragdoll
                                        : IM_COL32(110, 205, 255, 235);  // remote mirror body
        dl->AddLine(ImVec2(L.x1, L.y1), ImVec2(L.x2, L.y2), col, S(1.6f));
        dl->AddCircleFilled(ImVec2(L.x1, L.y1), S(2.2f), col);
        dl->AddCircleFilled(ImVec2(L.x2, L.y2), S(2.2f), col);
    }
}

// The walkie readout, bottom left above the voice icon: channel, power, battery, and TX or mic lock.
void DrawWalkie() {
    const coop::radio_walkie::Hud h = coop::radio_walkie::GetHud();
    if (!h.show) return;
    char txt[64];
    if (!h.on) std::snprintf(txt, sizeof txt, "RADIO  CH %d  OFF", h.channel);
    else if (h.percent == 0) std::snprintf(txt, sizeof txt, "RADIO  CH %d  DEAD", h.channel);
    else std::snprintf(txt, sizeof txt, "RADIO  CH %d  %d%%%s%s%s", h.channel, h.percent, h.ground ? "  (near)" : "",
                       h.lock ? "  LOCK" : "", h.tx ? "  TX" : "");
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImU32 col = !h.on || h.percent == 0 ? IM_COL32(160, 160, 160, 220)
                      : h.tx                  ? IM_COL32(255, 90, 80, 240)
                      : h.low                 ? IM_COL32(255, 190, 80, 240)
                                              : IM_COL32(140, 230, 140, 235);
    TextOutlined(dl, font, S(15.f), ImVec2(S(170.f), io.DisplaySize.y - S(62.f)), col, IM_COL32(0, 0, 0, 200), txt);
}

// Miku's run bar, bottom centre where nothing else draws: it fills blue over her 20 s charge, and once full (the
// boost is on) it gets a white edge so the moment reads at a glance.
void DrawMikuBar() {
    const coop::miku_quirks::Hud h = coop::miku_quirks::GetHud();
    if (!h.show) return;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float w = S(320.f), hgt = S(10.f);
    const ImVec2 p0(io.DisplaySize.x * 0.5f - w * 0.5f, io.DisplaySize.y - S(110.f));
    const ImVec2 p1(p0.x + w, p0.y + hgt);
    const float frac = std::clamp(h.frac, 0.f, 1.f);
    dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 150));
    if (frac > 0.f) dl->AddRectFilled(p0, ImVec2(p0.x + w * frac, p1.y), IM_COL32(60, 150, 255, 235));
    dl->AddRect(p0, p1, h.boosted ? IM_COL32(255, 255, 255, 235) : IM_COL32(0, 0, 0, 200), 0.f,
                std::max(1.f, S(h.boosted ? 2.f : 1.f)));
}

// Link's ocarina (link_ocarina): the locked slot beside the toolbelt while the skin is Link, and OoT's note staff at
// the bottom while the ocarina is out. The pictures are OoT's own (link_ocarina\*.png beside the paks), loaded once
// here on the render thread and kept for the run; with none found the slot and the staff draw plain. Layout in OoT
// pixels (one = screen height / 240), from z_message.c: the box 256x64 with its top at y 154, the clef at its left,
// the note rows at y 189/184/179/174/169 for A/C-down/C-right/C-left/C-up, a note every 24 px from x 40.
struct LinkTex {
    std::wstring dir;
    bool tried = false;
    void* staff = nullptr;
    void* clef = nullptr;
    void* item = nullptr;
    void* note[5] = {};
    void* flash[5] = {};
};
LinkTex g_linkTex;

void LoadLinkTex() {
    const std::wstring dir = coop::link_ocarina::UiDir();
    if (g_linkTex.tried && dir == g_linkTex.dir) return;
    for (void** t : {&g_linkTex.staff, &g_linkTex.clef, &g_linkTex.item}) {
        if (*t) ui::overlay_backend::DestroyTexture(*t);
        *t = nullptr;
    }
    for (int i = 0; i < 5; ++i) {
        if (g_linkTex.note[i]) ui::overlay_backend::DestroyTexture(g_linkTex.note[i]);
        if (g_linkTex.flash[i]) ui::overlay_backend::DestroyTexture(g_linkTex.flash[i]);
        g_linkTex.note[i] = g_linkTex.flash[i] = nullptr;
    }
    g_linkTex.tried = true;
    g_linkTex.dir = dir;
    if (dir.empty()) return;
    int w = 0, h = 0;
    auto load = [&](const std::wstring& f) { return ui::overlay_backend::CreateTextureFromImageFile((dir + f).c_str(), &w, &h); };
    g_linkTex.staff = load(L"staff_bg@4x.png");
    g_linkTex.clef = load(L"clef@4x.png");
    g_linkTex.item = load(L"item_ocarina_of_time@4x.png");
    const wchar_t* names[5] = {L"A", L"Cdown", L"Cright", L"Cleft", L"Cup"};
    for (int i = 0; i < 5; ++i) {
        g_linkTex.note[i] = load(std::wstring(L"note_") + names[i] + L"@4x.png");
        g_linkTex.flash[i] = load(std::wstring(L"note_") + names[i] + L"_flash@4x.png");
    }
}

ImFont* LinkFont() {
    ImFont* f = ui::fonts::FontFor(ui::fonts::Role::Toast);
    return f ? f : ImGui::GetFont();
}

void DrawLinkOcarina() {
    const coop::link_ocarina::Hud h = coop::link_ocarina::GetHud();
    if (!h.slotShown) return;
    LoadLinkTex();
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    // The locked slot: an item frame left of the game's toolbelt, the ocarina's OoT icon, a gold lock pip, and the
    // key under it. It is drawn by the mod alone: no game item, so it can't be moved, dropped or sold.
    const float sz = S(58.f);
    const ImVec2 s0(io.DisplaySize.x * 0.5f - S(330.f), io.DisplaySize.y - S(92.f));
    const ImVec2 s1(s0.x + sz, s0.y + sz);
    dl->AddRectFilled(s0, s1, IM_COL32(0, 0, 0, 150), S(4.f));
    dl->AddRect(s0, s1, h.playing ? IM_COL32(255, 255, 255, 235) : IM_COL32(150, 150, 150, 200), S(4.f), 0,
                std::max(1.f, S(2.f)));
    if (g_linkTex.item)
        dl->AddImage(ui::overlay_backend::TextureRef(g_linkTex.item), ImVec2(s0.x + S(5.f), s0.y + S(5.f)),
                     ImVec2(s1.x - S(5.f), s1.y - S(5.f)));
    else
        TextOutlined(dl, LinkFont(), S(14.f), ImVec2(s0.x + S(6.f), s0.y + S(20.f)), IM_COL32(120, 200, 255, 240),
                     IM_COL32(0, 0, 0, 200), "Ocarina");
    dl->AddCircleFilled(ImVec2(s1.x - S(7.f), s0.y + S(7.f)), S(4.f), IM_COL32(255, 200, 60, 235));
    TextOutlined(dl, LinkFont(), S(13.f), ImVec2(s0.x + sz * 0.5f - S(4.f), s1.y + S(2.f)),
                 IM_COL32(230, 230, 230, 230), IM_COL32(0, 0, 0, 200), "Q");
    if (!h.playing) return;
    const float u = io.DisplaySize.y / 240.f;   // one OoT pixel
    const float bx = io.DisplaySize.x * 0.5f - 128.f * u;
    const float top = io.DisplaySize.y - (240.f - 154.f) * u;
    if (g_linkTex.staff)
        dl->AddImage(ui::overlay_backend::TextureRef(g_linkTex.staff), ImVec2(bx, top), ImVec2(bx + 256.f * u, top + 64.f * u));
    else
        dl->AddRectFilled(ImVec2(bx, top), ImVec2(bx + 256.f * u, top + 64.f * u), IM_COL32(0, 0, 0, 170), 8.f * u);
    const float rowY[5] = {189.f, 184.f, 179.f, 174.f, 169.f};
    for (float ry : rowY) {   // the five staff lines, through each row's centre
        const float y = top + (ry - 154.f + 8.f) * u;
        dl->AddLine(ImVec2(bx + 20.f * u, y), ImVec2(bx + 244.f * u, y), IM_COL32(255, 255, 255, 90), std::max(1.f, u * 0.75f));
    }
    if (g_linkTex.clef)
        dl->AddImage(ui::overlay_backend::TextureRef(g_linkTex.clef), ImVec2(bx + 6.f * u, top + 6.f * u),
                     ImVec2(bx + 22.f * u, top + 38.f * u));
    // OoT's colours where a picture is missing: A blue, the C buttons yellow.
    const bool flashOn = h.flash > 0.f && (static_cast<int>(h.flash * 8.f) % 2) == 1;
    for (int i = 0; i < h.count && i < 8; ++i) {
        const int n = static_cast<int>(h.notes[i]);
        if (n < 0 || n > 4) continue;
        const float x = bx + (40.f + 24.f * i) * u, y = top + (rowY[n] - 154.f) * u;
        void* t = flashOn ? g_linkTex.flash[n] : g_linkTex.note[n];
        if (t) {
            dl->AddImage(ui::overlay_backend::TextureRef(t), ImVec2(x, y), ImVec2(x + 16.f * u, y + 16.f * u));
        } else {
            const ImU32 col = flashOn ? IM_COL32(255, 255, 180, 255) : n == 0 ? IM_COL32(80, 150, 255, 255) : IM_COL32(255, 255, 50, 255);
            dl->AddCircleFilled(ImVec2(x + 8.f * u, y + 8.f * u), 6.f * u, col);
        }
    }
    if (h.song >= 0) {   // the song's name over the staff while its notes flash
        const char* name = coop::link_ocarina::SongName(h.song);
        ImFont* font = LinkFont();
        const float fs = 10.f * u;
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.f, name);
        TextOutlined(dl, font, fs, ImVec2(io.DisplaySize.x * 0.5f - ts.x * 0.5f, top - fs - 4.f * u),
                     IM_COL32(255, 255, 255, 245), IM_COL32(0, 0, 0, 220), name);
    }
}

// Link's Master Sword (coop/player/link_sword): its locked slot left of the ocarina's, OoT's Master Sword icon (the
// same ui folder as the ocarina's pictures), a gold lock pip and the key; the frame lit while the sword is drawn.
void DrawLinkSword() {
    const coop::link_sword::Hud h = coop::link_sword::GetHud();
    if (!h.slotShown) return;
    static std::wstring s_dir;
    static bool s_tried = false;
    static void* s_icon = nullptr;
    const std::wstring dir = coop::link_ocarina::UiDir();
    if (!s_tried || dir != s_dir) {
        if (s_icon) ui::overlay_backend::DestroyTexture(s_icon);
        s_icon = nullptr;
        s_tried = true;
        s_dir = dir;
        int w = 0, ht = 0;
        if (!dir.empty()) s_icon = ui::overlay_backend::CreateTextureFromImageFile((dir + L"item_master_sword@4x.png").c_str(), &w, &ht);
    }
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float sz = S(58.f);
    const ImVec2 s0(io.DisplaySize.x * 0.5f - S(396.f), io.DisplaySize.y - S(92.f));
    const ImVec2 s1(s0.x + sz, s0.y + sz);
    dl->AddRectFilled(s0, s1, IM_COL32(0, 0, 0, 150), S(4.f));
    dl->AddRect(s0, s1, h.drawn ? IM_COL32(255, 255, 255, 235) : IM_COL32(150, 150, 150, 200), S(4.f), 0,
                std::max(1.f, S(2.f)));
    if (s_icon)
        dl->AddImage(ui::overlay_backend::TextureRef(s_icon), ImVec2(s0.x + S(5.f), s0.y + S(5.f)),
                     ImVec2(s1.x - S(5.f), s1.y - S(5.f)));
    else
        TextOutlined(dl, LinkFont(), S(14.f), ImVec2(s0.x + S(6.f), s0.y + S(20.f)), IM_COL32(120, 200, 255, 240),
                     IM_COL32(0, 0, 0, 200), "Sword");
    dl->AddCircleFilled(ImVec2(s1.x - S(7.f), s0.y + S(7.f)), S(4.f), IM_COL32(255, 200, 60, 235));
    TextOutlined(dl, LinkFont(), S(13.f), ImVec2(s0.x + sz * 0.5f - S(4.f), s1.y + S(2.f)),
                 IM_COL32(230, 230, 230, 230), IM_COL32(0, 0, 0, 200), "B");
}

void Render() {
    DrawObjectOverlay();   // first: debug labels sit UNDER the player nameplates
    DrawRagdollBones();    // skeleton lines under the nameplates too
    DrawNameplates();
    ui::chat_view::Draw();  // the feed + the T-activated history reveal (ui/chat_view.h)
    DrawLocalVoiceIcon();
    DrawWalkie();
    DrawMikuBar();
    DrawLinkOcarina();
    DrawLinkSword();
    ui::jack_echo_hud::Draw();  // Jack's ECHO shop (ui/jack_echo_hud)
}

}  // namespace ui::hud
