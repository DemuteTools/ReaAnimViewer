// SPDX-License-Identifier: MIT
//
// See library_intensity_ui.h.

#include "library_intensity_ui.h"

#ifdef _WIN32

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>

#include "level_curve.h"
#include "library_tree_edit.h"
#include "library_tree_ui.h"
#include "library_view_ui.h"  // ShowLibraryToast
#include "picked_gestures.h"
#include "sound_project.h"
#include "sound_record.h"
#include "sound_switch.h"
#include "ui_flow.h"
#include "ui_theme.h"

namespace rav {

namespace {

constexpr const char* kParameter = "Built-in Parameter";

PickedGestures g_picks;

void Gesture(const std::string& name, std::function<bool(SoundStore&)> edit, const std::string& toast)
{
    g_picks.Pick([name, edit, toast]() {
        const std::string desc = "RAV: " + name;
        if (ModifySoundStore(nullptr, desc.c_str(), edit)) ShowLibraryToast(toast, true, desc);
    });
}

void SetCurve(const std::string& lib_uid, const std::string& uid, const std::vector<LevelPoint>& curve, const std::string& toast)
{
    Gesture("Volume curve", [lib_uid, uid, curve](SoundStore& s) {
        SoundLibrary* l = FindLibrary(s, lib_uid);
        SoundNode*    n = l ? FindNode(*l, uid) : nullptr;
        if (!n || n->level_curve == curve) return false;
        n->level_curve = curve;
        return true;
    }, toast);
}

// The curve being drawn: a copy of the node's while a point is dragged.
struct CurveEdit {
    std::string             uid;
    std::vector<LevelPoint> pts;
    int                     drag = -1;
    int                     seg = 0;  // the segment whose shape the buttons set
};
CurveEdit g_curve;

// The limit of a Switch Group being dragged.
struct CutEdit {
    std::string         gid;
    std::vector<double> cuts;
    int                 drag = -1;
    std::string         menu;  // the value right-clicked
};
CutEdit g_cut;

void AxisLabels(ImDrawList* dl, float x0, float x1, float y)
{
    ImFont* f = ui::FontTiny();
    for (int v = 0; v <= 100; v += 25) {
        char t[8];
        std::snprintf(t, sizeof t, "%d", v);
        const float w = ui::TextSizeIn(f, t).x;
        ui::AddTextIn(dl, f, ImVec2(std::clamp(x0 + (x1 - x0) * v / 100.0f - w * 0.5f, x0, x1 - w), y), ui::kMuted, t);
    }
}

void CurveCanvas(const SoundLibrary& lib, const SoundNode& n)
{
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const float  h = ui::Dp(170.0f), w = std::max(ui::Dp(120.0f), ImGui::GetContentRegionAvail().x);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  x0 = p.x + ui::Dp(28.0f), x1 = p.x + w - ui::Dp(8.0f), y0 = p.y + ui::Dp(6.0f), y1 = p.y + h - ui::Dp(16.0f);
    auto X = [&](double x) { return x0 + static_cast<float>(x / 100.0) * (x1 - x0); };
    auto Y = [&](double db) { return y0 + static_cast<float>((kCurveMaxDb - db) / (kCurveMaxDb - kCurveMinDb)) * (y1 - y0); };

    ImGui::InvisibleButton("##curve", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool    hot = ImGui::IsItemHovered();
    const ImVec2  m = ImGui::GetIO().MousePos;
    const double  mx = std::clamp((m.x - x0) / std::max(1.0f, x1 - x0), 0.0f, 1.0f) * 100.0;
    const double  my = std::clamp(kCurveMaxDb - (m.y - y0) / std::max(1.0f, y1 - y0) * (kCurveMaxDb - kCurveMinDb), kCurveMinDb, kCurveMaxDb);
    CurveEdit&    c = g_curve;
    if (c.drag < 0) c.pts = n.level_curve;  // as stored, unless a point is held
    c.seg = std::clamp(c.seg, 0, static_cast<int>(c.pts.size()) - 2);
    int at = -1;
    if (hot || c.drag >= 0)
        for (size_t i = 0; i < c.pts.size(); ++i)
            if (std::hypot(m.x - X(c.pts[i].x), m.y - Y(c.pts[i].db)) <= ui::Dp(9.0f)) at = static_cast<int>(i);
    int over = 0;
    while (over + 2 < static_cast<int>(c.pts.size()) && mx >= c.pts[static_cast<size_t>(over) + 1].x) ++over;
    const int last = static_cast<int>(c.pts.size()) - 1;
    if (hot && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && at < 0) {
        std::vector<LevelPoint> pts = c.pts;
        if (mx > pts[static_cast<size_t>(over)].x + 0.5 && mx < pts[static_cast<size_t>(over) + 1].x - 0.5) {
            pts.insert(pts.begin() + over + 1, LevelPoint{std::round(mx * 10.0) / 10.0, std::round(my * 10.0) / 10.0, pts[static_cast<size_t>(over)].shape});
            SetCurve(lib.uid, n.uid, pts, "Point added to the volume curve");
        }
    } else if (hot && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (at >= 0) c.drag = at;
        else c.seg = over;
    } else if (hot && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && at > 0 && at < last) {
        std::vector<LevelPoint> pts = c.pts;
        pts.erase(pts.begin() + at);
        SetCurve(lib.uid, n.uid, pts, "Point removed from the volume curve");
    }
    if (c.drag >= 0 && c.drag <= last) {
        LevelPoint& q = c.pts[static_cast<size_t>(c.drag)];
        if (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f) {
            q.db = std::round(my * 10.0) / 10.0;
            if (c.drag > 0 && c.drag < last)
                q.x = std::clamp(std::round(mx * 10.0) / 10.0, c.pts[static_cast<size_t>(c.drag) - 1].x + 0.5, c.pts[static_cast<size_t>(c.drag) + 1].x - 0.5);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            c.drag = -1;
            c.pts = n.level_curve;
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            c.drag = -1;
            if (c.pts != n.level_curve) SetCurve(lib.uid, n.uid, c.pts, "Volume curve changed");
        }
    } else {
        c.drag = -1;
    }

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), ui::kBg);
    for (int db = 12; db >= -48; db -= 12) {
        char t[8];
        std::snprintf(t, sizeof t, "%d", db);
        const float y = std::floor(Y(db)) + 0.5f;
        dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), db == 0 ? ui::kStrokeStrong : ui::kStroke);
        ImFont* f = ui::FontTiny();
        ui::AddTextIn(dl, f, ImVec2(x0 - ui::TextSizeIn(f, t).x - ui::Dp(5.0f), y - f->FontSize * 0.5f), ui::kMuted, t);
    }
    AxisLabels(dl, x0, x1, y1 + ui::Dp(3.0f));
    for (int i = 0; i < last; ++i) {
        const LevelPoint &a = c.pts[static_cast<size_t>(i)], &b = c.pts[static_cast<size_t>(i) + 1];
        const bool        sel = i == c.seg;
        ImVec2            q(X(a.x), Y(a.db));
        for (int k = 1; k <= 40; ++k) {
            const double u = k / 40.0;
            const ImVec2 e(X(a.x + (b.x - a.x) * u), Y(a.db + (b.db - a.db) * CurveShapeAt(a.shape, u)));
            dl->AddLine(q, e, sel ? ui::kAccentInk : ui::kAccent, sel ? 2.4f : 1.6f);
            q = e;
        }
    }
    for (int i = 0; i <= last; ++i) {
        const LevelPoint& q = c.pts[static_cast<size_t>(i)];
        const ImVec2      o(X(q.x), Y(q.db));
        dl->AddCircleFilled(o, ui::Dp(i == at || i == c.drag ? 6.0f : 5.0f), ui::kWhite);
        dl->AddCircle(o, ui::Dp(5.0f), ui::kAccent, 0, 2.0f);
    }
    if (at >= 0 && at <= last) {
        const LevelPoint& q = c.pts[static_cast<size_t>(at)];
        ImGui::SetMouseCursor(at > 0 && at < last ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_ResizeNS);
        char t[48];
        std::snprintf(t, sizeof t, "Intensity %.0f \xC2\xB7 %.1f dB", q.x, q.db);
        ui::ShowTip(t);
    }
}

// The colour of the k-th of n values, from the softest to the hardest.
ImU32 ValueInk(size_t k, size_t n) { return ui::WithAlpha(ui::kAccent, 0x48 + static_cast<int>(n > 1 ? 0x90 * k / (n - 1) : 0)); }

void CutCanvas(const SwitchGroup& g)
{
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const size_t n = g.values.size();
    const float  row = ui::Dp(22.0f), gap = ui::Dp(3.0f);
    const float  h = static_cast<float>(n) * (row + gap) + ui::Dp(24.0f), w = std::max(ui::Dp(120.0f), ImGui::GetContentRegionAvail().x);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  x0 = p.x + ui::Dp(6.0f), x1 = p.x + w - ui::Dp(6.0f), y0 = p.y + ui::Dp(4.0f), y1 = p.y + h - ui::Dp(17.0f);
    auto X = [&](double v) { return x0 + static_cast<float>(v / 100.0) * (x1 - x0); };

    ImGui::InvisibleButton("##cuts", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool   hot = ImGui::IsItemHovered();
    const ImVec2 m = ImGui::GetIO().MousePos;
    CutEdit&     c = g_cut;
    if (c.gid != g.uid || c.drag < 0) {
        c.gid = g.uid;
        c.drag = -1;
        c.cuts = IntensityCuts(g);
    }
    int at = -1;
    if (hot)
        for (size_t i = 0; i < c.cuts.size(); ++i)
            if (std::fabs(m.x - X(c.cuts[i])) <= ui::Dp(6.0f)) at = static_cast<int>(i);
    if (at >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) c.drag = at;
    if (c.drag >= static_cast<int>(c.cuts.size())) c.drag = -1;
    if (c.drag >= 0) {
        const size_t i = static_cast<size_t>(c.drag);
        if (ImGui::GetIO().MouseDelta.x != 0.0f) {
            const double lo = (i ? c.cuts[i - 1] : 0.0) + 0.5, hi = (i + 1 < c.cuts.size() ? c.cuts[i + 1] : 100.0) - 0.5;
            const double v = std::round((m.x - x0) / std::max(1.0f, x1 - x0) * 1000.0) / 10.0;
            c.cuts[i] = lo < hi ? std::clamp(v, lo, hi) : c.cuts[i];
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            c.drag = -1;
            c.cuts = IntensityCuts(g);
        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            c.drag = -1;
            if (c.cuts != IntensityCuts(g)) {
                const std::string         gid = g.uid;
                const std::vector<double> cuts = c.cuts;
                Gesture("Intensity limits", [gid, cuts](SoundStore& s) { return SetGroupIntensity(s, gid, true, cuts); }, "Intensity limit moved");
            }
        }
    }
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), ui::kBg);
    int row_at = -1;
    for (size_t k = 0; k < n; ++k) {  // the softest at the bottom
        const float  a = X(k ? c.cuts[k - 1] : 0.0), b = X(k < c.cuts.size() ? c.cuts[k] : 100.0);
        const float  y = y1 - static_cast<float>(k + 1) * (row + gap);
        dl->AddRectFilled(ImVec2(a, y), ImVec2(b, y + row), ValueInk(k, n), ui::kRadiusSm);
        const float tw = ImGui::CalcTextSize(g.values[k].name.c_str()).x, tx = a + ui::Dp(6.0f);
        const float ty = y + std::floor((row - ImGui::GetTextLineHeight()) * 0.5f);
        // A name too long for its bar runs out of it, on its left when it would leave the box.
        dl->AddText(ImVec2(tx + tw > x1 ? std::max(x0, a - tw - ui::Dp(6.0f)) : tx, ty), ui::kText, g.values[k].name.c_str());
        if (hot && m.y >= y && m.y < y + row + gap) row_at = static_cast<int>(k);
    }
    for (size_t i = 0; i < c.cuts.size(); ++i) {
        const float x = std::floor(X(c.cuts[i])) + 0.5f;
        dl->AddLine(ImVec2(x, y0), ImVec2(x, y1), static_cast<int>(i) == at || static_cast<int>(i) == c.drag ? ui::kWhite : ui::kFrameHover,
                    static_cast<int>(i) == c.drag ? 2.5f : 1.5f);
    }
    AxisLabels(dl, x0, x1, y1 + ui::Dp(3.0f));
    if (at >= 0 || c.drag >= 0) {
        const size_t i = static_cast<size_t>(c.drag >= 0 ? c.drag : at);
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        char t[160];
        std::snprintf(t, sizeof t, "%s from Intensity %.0f", g.values[i + 1].name.c_str(), c.cuts[i]);
        ui::ShowTip(t);
    } else if (row_at >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        c.menu = g.values[static_cast<size_t>(row_at)].uid;
        ImGui::OpenPopup("##cutmenu");
    }
    if (ui::BeginMenuPopup("##cutmenu")) {
        size_t k = n;
        for (size_t i = 0; i < n; ++i)
            if (g.values[i].uid == c.menu) k = i;
        if (k == n) ImGui::CloseCurrentPopup();  // its value went (undo)
        const std::string gid = g.uid, vid = c.menu, name = k < n ? g.values[k].name : std::string();
        if (ImGui::MenuItem("Move harder", nullptr, false, k + 1 < n))
            Gesture("Move value", [gid, vid](SoundStore& s) { return MoveValue(s, gid, vid, 1); }, name + " is one step harder");
        if (ImGui::MenuItem("Move softer", nullptr, false, k > 0 && k < n))
            Gesture("Move value", [gid, vid](SoundStore& s) { return MoveValue(s, gid, vid, -1); }, name + " is one step softer");
        ui::EndMenuPopup();
    }
}

}  // namespace

float IntensityButtonWidth() { return ui::TextWidth(kParameter) + ui::Dp(16.0f); }

void DrawIntensityButton(const SoundLibrary& lib, const SoundNode& n)
{
    const bool on = !n.level_curve.empty();
    if (ui::ChipButton(kParameter, ImVec2(0.0f, 0.0f), on))
        SetCurve(lib.uid, n.uid, on ? std::vector<LevelPoint>() : NewLevelCurve(),
                 on ? "The volume no longer follows Intensity" : "The volume follows each event's Intensity");
    ui::ItemTipText(on ? "This volume follows Intensity: how strong each event's own movement is. Click to stop"
                       : "Make this volume follow Intensity: how strong each event's own movement is (the foot of a step, the hand "
                         "of a swing)");
}

void DrawIntensityCurve(const SoundLibrary& lib, const SoundNode& n)
{
    if (n.level_curve.size() < 2) return;
    if (g_curve.uid != n.uid) {
        g_curve = CurveEdit();
        g_curve.uid = n.uid;
    }
    ui::SectionOpts opts;
    opts.foldable = false;
    ui::Section sec;
    if (ui::BeginSection(sec, "Volume follows Intensity", opts)) {
        const char* labels[kCurveShapeCount];
        for (int i = 0; i < kCurveShapeCount; ++i) labels[i] = CurveShapeName(static_cast<CurveShape>(i));
        g_curve.seg = std::clamp(g_curve.seg, 0, static_cast<int>(n.level_curve.size()) - 2);
        int shape = static_cast<int>(n.level_curve[static_cast<size_t>(g_curve.seg)].shape);
        if (ui::Segmented("##shape", labels, kCurveShapeCount, &shape)) {
            std::vector<LevelPoint> pts = n.level_curve;
            pts[static_cast<size_t>(g_curve.seg)].shape = static_cast<CurveShape>(shape);
            SetCurve(lib.uid, n.uid, pts, std::string("Curve segment: ") + labels[shape]);
        }
        ui::ItemTipText("The shape of the segment lit on the curve: click another one to pick it");
        CurveCanvas(lib, n);
        ui::SubText("Drag a point. Double-click adds one, right-click removes it. The curve adds to the volume above.");
    }
    ui::EndSection(sec);
}

bool DrawSwitchGroupPanel()
{
    const SoundStore&  store = GetSoundStore(nullptr);
    const std::string  gid = SelectedGroupUid();
    const SwitchGroup* g = gid.empty() ? nullptr : FindGroup(store, gid);
    if (!g || g->rav_owned) return false;
    ImGui::PushID(gid.c_str());
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
    {
        ImGui::PushFont(ui::FontPaneTitle());
        ImGui::AlignTextToFramePadding();
        ui::FitText(g->name, ui::kText, std::max(ui::Dp(40.0f), ImGui::GetContentRegionAvail().x - IntensityButtonWidth() - ui::Dp(110.0f)));
        ImGui::PopFont();
        ImGui::SameLine();
        ui::ToneText("Switch Group", ui::kFaint);
        ui::SameLineIfFits(IntensityButtonWidth());
        const bool on = g->by_intensity;
        if (ui::ChipButton(kParameter, ImVec2(0.0f, 0.0f), on)) {
            const std::vector<double> cuts = g->cuts;
            Gesture("Follow Intensity", [gid, on, cuts](SoundStore& s) { return SetGroupIntensity(s, gid, !on, cuts); },
                    on ? g->name + " no longer follows Intensity" : g->name + " follows each event's Intensity");
        }
        ui::ItemTipText(on ? "Each event's Intensity picks the value. Click to stop" : "Let each event's Intensity pick the value");
    }
    if (!g->by_intensity) {
        ui::SubText("Each event plays the value you set for it, or the default one.");
    } else if (g->values.size() < 2) {
        ui::SubText("Add a second value (in Switch Groups): the values share Intensity 0 to 100.");
    } else {
        ui::SectionOpts opts;
        opts.foldable = false;
        opts.right_w = ui::ButtonWidth("Even");
        ui::Section sec;
        const bool  open = ui::BeginSection(sec, "Value follows Intensity", opts);
        ui::BeginSectionHeaderRight(sec);
        ImGui::BeginDisabled(g->cuts.empty());
        if (ui::SolidButton("Even"))
            Gesture("Intensity limits", [gid](SoundStore& s) { return SetGroupIntensity(s, gid, true, {}); }, "Every value has the same share");
        ImGui::EndDisabled();
        ui::ItemTipText("Gives every value the same share of 0 to 100");
        ui::EndSectionHeaderRight(sec);
        if (open) {
            CutCanvas(*g);
            ui::SubText("Drag a line to change where a value starts. Right-click a value to move it softer or harder. A value you "
                        "set by hand on an item, a rule or an event still wins.");
        }
        ui::EndSection(sec);
    }
    ImGui::PopID();
    return true;
}

void RunIntensityGestures() { g_picks.Run(); }

}  // namespace rav

#endif  // _WIN32
