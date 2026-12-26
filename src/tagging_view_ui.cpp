// SPDX-License-Identifier: MIT
//
// See tagging_view_ui.h.

#include "tagging_view_ui.h"
#include "watchdog.h"  // freeze audit: breadcrumbs and scopes

#ifdef _WIN32

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <imgui.h>

#include "asset_cache.h"  // EvictCpuAssetsOfSkeleton: an Up axis change reloads the rig
#include "auto_detect.h"
#include "auto_types.h"  // story 10-9-0: the types' and kinds' rows
#include "auto_type_picker.h"  // story 10-10e: common types, search, presets
#include "bone_roles.h"
#include "dash_plan.h"  // freeze audit #1
#include "event_list.h"
#include "file_dialogs.h"
#include "item_clear.h"  // 13-26: Clear item data
#include "intensity.h"
#include "item_rules.h"
#include "library_icons.h"  // 13-14: the tool glyphs (ToolIcon)
#include "preset_menu_model.h"
#include "rav_features.h"  // release: kWithSounds (no sound section in Tagging without it)
#include "preset_store.h"
#include "reaper_api.h"
#include "rule_record.h"
#include "shortcuts.h"  // LoadPrefFloat / SavePrefFloat
#include "skeleton_view.h"  // spec 10-3c: the bone selected in the 3D view ("+")
#include "sound_auto_assign.h"  // 13-8: each auto marker type's sound
#include "strip_view.h"
#include "view_nav.h"  // 13-45: the strip's zoom / scroll tip
#include "tag_markers.h"
#include "tagging_session.h"
#include "tagging_signal.h"
#include "ui_flow.h"
#include "ui_flow_math.h"  // 10-10f: the status line (FitSegments)
#include "ui_theme.h"
#include "video_view.h"  // TaggingViewActive, QueueVideoSeek (the playhead move runs outside the frame)
// Epic 13 (D20, 13-2): the sound hook sites (13-8 Populate, 13-10 Attach).
#include "tagging_attach_ui.h"
#include "tagging_assign_ui.h"
#include "sound_sync_ui.h"
#include "tagging_populate_ui.h"
#include "tagging_sound_context.h"
#include "sound_project.h"  // 10-10f: GetSoundStore (the strip's Sound row)

namespace rav {
namespace {

// Epic 13 (D20): what the sound sections see of the Tagging panel (the shown item, its rules,
// the selected rule).
TaggingSoundContext SoundContextOf(const TaggingModel& m, const ItemRules& rules, int rule)
{
    TaggingSoundContext c;
    c.item = m.item;
    c.model = &m;
    c.rules = &rules;
    // An index into rules.blocks, else -1 (a rule added this frame is written at its end).
    c.rule = rule >= 0 && rule < static_cast<int>(rules.blocks.size()) ? rule : -1;
    return c;
}

// Strings outside ASCII are spelled as UTF-8 escapes (the build has no /utf-8).
#define RAV_DOT "\xC2\xB7"  // middle dot

constexpr char kPrefStripHeight[] = "tagging.strip_height";
constexpr char kPrefPanelWidth[] = "tagging.panel_width";
// Story 10-8s: the strip's "Signals" toggle (a viewer pref, not project data).
constexpr char kPrefAutoSignals[] = "tagging.auto_signals";
int g_auto_signals = -1;  // -1 = not read yet, else 0 / 1
// Mockup px (13-14: at the screen's DPI through ui::Dp where they are used).
constexpr float kStripDefaultHeight = 230.0f;
constexpr float kPanelMinW = 280.0f;
constexpr float kPanelMaxW = 600.0f;
constexpr float kPanelDefaultW = 330.0f;

// 13-14: the mock-up's "bad" red (missing roles) and the playhead are the theme's tokens.
using ui::kBad;
using ui::kPlayhead;
using ui::WithAlpha;

float g_strip_h = -1.0f;  // -1 = not read yet
float g_panel_w = -1.0f;
StripGripState g_strip_grip;
StripViewState g_view;
// 2026-10-21: the lanes scroll vertically when they are taller than the strip (the ruler stays):
// the scroll (px) and the content's height under the ruler, last frame's (the wheel and the bar
// are read before this frame's lanes are laid out).
float g_vscroll = 0.0f;
float g_vcontent_h = 0.0f;
bool  g_vsb_drag = false;     // the scroll bar's thumb is dragged
float g_vsb_grab = 0.0f;      // where in the thumb it was taken (px from its top)

// The panel's left-edge grip.
bool  g_panel_drag = false;
float g_panel_press_x = 0.0f;
float g_panel_start_w = 0.0f;

int        g_sel = 0;             // the selected rule
MediaItem* g_sel_item = nullptr;  // the item g_sel belongs to

// Story 10-10f: the panel's two tabs, the Smart Detection type whose settings the strip shows (-1: none),
// and the footer's height last frame (it is pinned at the bottom).
enum class TagTab { Smart, Rules };
TagTab g_tab = TagTab::Smart;
int    g_auto_sel = -1;
float  g_footer_h = 0.0f;  // measured last frame, for g_footer_lines lines
int    g_footer_lines = 0;

// A drag in the strip's lanes: a threshold or re-arm line, a scrub, or (story 10-4) an event.
enum class StripDrag { None, Scrub, Threshold, Margin, Event };
StripDrag g_drag = StripDrag::None;
int       g_drag_block = -1;
int       g_drag_cond = -1;
bool      g_drag_moved = false;

// Story 10-4 -- the selected event: its rule, its time and which kind of event it is (a
// detection, shown or suppressed; a user event; an orphan suppression). Found again each
// frame in the model's event list (a detection a threshold change moved a little is followed).
enum class EvGroup { Detection, User, Orphan };
struct SelEvent {
    bool    on = false;
    int     block = -1;
    double  t = 0.0;
    EvGroup group = EvGroup::Detection;
};
SelEvent g_sel_ev;
// The event being dragged: as it was at the press, and where it is now (clip time).
ShownEvent g_drag_ev;
double     g_drag_ev_entry_t = 0.0;  // its record entry's time (a user event)
double     g_drag_ev_to = 0.0;
float      g_drag_press_x = 0.0f;
bool       g_menu_request = false;  // the footer's "Change"

// The marker name being typed (kept while its field is active).
char       g_name_buf[256] = {};
int        g_name_block = -1;        // the rule the buffer belongs to
MediaItem* g_name_item = nullptr;    // ...on this item
bool       g_name_active = false;    // the field is being typed into

// The preset list, re-read at most once a second (and when the menu opens).
std::vector<PresetInfo> g_presets;
double                  g_presets_at = -1.0;

const std::vector<PresetInfo>& CachedPresets(bool refresh = false)
{
    const double now = ImGui::GetTime();
    if (refresh || g_presets_at < 0.0 || now - g_presets_at >= 1.0) {
        g_presets = ListPresets(RulesResourceRoot());
        g_presets_at = now;
    }
    return g_presets;
}

float PanelWidth()
{
    // 13-14: stored in mockup px (dp), so it survives a DPI change (a value saved before was at 1x).
    if (g_panel_w < 0.0f) g_panel_w = ui::Dp(LoadPrefFloat(kPrefPanelWidth, kPanelDefaultW));
    return std::min(std::max(g_panel_w, ui::Dp(kPanelMinW)), ui::Dp(kPanelMaxW));
}

float StripMaxHeight(float client_h)
{
    return std::max(ui::Dp(kTaggingStripMinHeight), std::floor(client_h * 0.6f));
}

void FormatTime(double t, char* out, size_t cap)
{
    if (!std::isfinite(t) || t < 0.0) t = 0.0;
    const long long ms = std::llround(t * 1000.0);
    const int minutes = static_cast<int>(ms / 60000);
    const double seconds = static_cast<double>(ms % 60000) / 1000.0;
    std::snprintf(out, cap, "%d:%06.3f", minutes, seconds);
}

double Playhead(bool* playing)
{
    return RavPlayhead(nullptr, playing);  // 11-6: the heard position
}

double ProjectFps()
{
    bool drop = false;
    const double fps = TimeMap_curFrameRate(nullptr, &drop);
    return (std::isfinite(fps) && fps > 0.0) ? fps : 0.0;
}

// ---- Colours ---------------------------------------------------------------------------------

ImU32 FromRecordColor(uint32_t c)
{
    if (!(c & 0x1000000u)) return ui::kMuted;  // none: neutral
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 0xFF);
}

uint32_t ToRecordColor(ImU32 c)
{
    const uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
    return 0x1000000u | (r << 16) | (g << 8) | b;
}

ImU32 RuleColor(const Block& b)
{
    return b.enabled ? FromRecordColor(b.color) : ui::kFaint;
}

// ---- Small drawn icons: library_icons.h's tool glyphs (ToolIcon, DrawToolGlyphAt) -------------

// ---- Edits -----------------------------------------------------------------------------------

Block* BlockAt(ItemRules& r, int b)
{
    return (b >= 0 && b < static_cast<int>(r.blocks.size())) ? &r.blocks[static_cast<size_t>(b)] : nullptr;
}

Condition* CondAt(ItemRules& r, int b, int c)
{
    Block* blk = BlockAt(r, b);
    return (blk && c >= 0 && c < static_cast<int>(blk->conditions.size())) ? &blk->conditions[static_cast<size_t>(c)]
                                                                          : nullptr;
}

std::string RuleTitle(const Block& b)
{
    return b.marker.empty() ? std::string("(unnamed rule)") : b.marker;
}

// Writes run after the widgets are drawn (end of the strip / the panel): an edit replaces the
// rules the widgets still read this frame. Each one is still one undo point, at once.
std::vector<std::function<void()>> g_after;

void Later(std::function<void()> f)
{
    g_after.push_back(std::move(f));
}

void RunLater()
{
    std::vector<std::function<void()>> run;
    run.swap(g_after);
    if (run.empty()) return;
    RAV_SCOPE("Tagging gestures", run.size());  // freeze audit
    for (const std::function<void()>& f : run) f();
}

// One edit of the rules, one undo point named `desc`. `fn` returns false to change nothing.
// It is written on the item it was made on (`item`, default: the current one), never on the
// next item the playhead reached meanwhile.
void Edit(const std::string& desc, std::function<bool(ItemRules&)> fn, MediaItem* item = nullptr)
{
    if (!item) item = GetTaggingModel().item;
    // The footer's last Commit / Cancel line goes stale with the write (ModifyItemRules' hook,
    // which also tells a preview-marker failure there).
    Later([desc, fn, item]() { TaggingEdit(desc.c_str(), fn, item); });
}

// Story 10-4 follow-up: a manual event correction (move, add, suppress / restore / delete,
// typed time). 10-4 fb-4: written as every other gesture (the record + the item's preview
// markers, one undo point); the committed markers wait for Commit.
void EventEdit(const std::string& desc, std::function<bool(ItemRules&)> fn, MediaItem* item = nullptr)
{
    if (!item) item = GetTaggingModel().item;
    Later([desc, fn, item]() { TaggingEditEvent(desc.c_str(), fn, item); });
}

// ---- Story 10-4: the event list ------------------------------------------------------------------

EvGroup GroupOf(ShownKind k)
{
    return k == ShownKind::User ? EvGroup::User : k == ShownKind::Orphan ? EvGroup::Orphan : EvGroup::Detection;
}

// Story 10-10f: a rule, a row or an event opens the tab that owns it: a Smart Detection type's (its settings,
// or its event, in the strip) or a rule's (Rules).
void ShowBlockTab(int b)
{
    const ItemRules& r = TaggingShownRules();
    if (b < 0 || b >= static_cast<int>(r.blocks.size())) return;
    AutoKind k = AutoKind::Step;
    if (AutoBlockKind(r.blocks[static_cast<size_t>(b)], &k, nullptr)) {
        g_tab = TagTab::Smart;
        g_auto_sel = static_cast<int>(AutoTypeOfKind(k));
    } else {
        g_tab = TagTab::Rules;
    }
}

void SelectEvent(const ShownEvent& e)
{
    g_sel_ev.on = true;
    g_sel_ev.block = e.block;
    g_sel_ev.t = e.t;
    g_sel_ev.group = GroupOf(e.kind);
    g_sel = e.block;
    ShowBlockTab(e.block);  // 10-10f: its tab
}

void SelectEventAt(int block, double t, EvGroup group)
{
    g_sel_ev.on = true;
    g_sel_ev.block = block;
    g_sel_ev.t = t;
    g_sel_ev.group = group;
    g_sel = block;
}

void ClearEventSelection()
{
    g_sel_ev.on = false;
}

// The selected event in the model's list (null when it is gone; the selection then clears).
const ShownEvent* SelectedEvent(const TaggingModel& m)
{
    if (!g_sel_ev.on) return nullptr;
    const ShownEvent* best = nullptr;
    double best_d = 1e300;
    for (const ShownEvent& e : m.events) {
        if (e.block != g_sel_ev.block || GroupOf(e.kind) != g_sel_ev.group) continue;
        const double d = std::fabs(e.t - g_sel_ev.t);
        // A user event or an orphan stays where it is; a detection may move a little.
        const double tol = g_sel_ev.group == EvGroup::Detection ? 0.06 : 1e-6;
        if (d <= tol && d < best_d) {
            best = &e;
            best_d = d;
        }
    }
    if (best) g_sel_ev.t = best->t;
    else if (m.detected && g_after.empty()) g_sel_ev.on = false;  // gone (not an edit still queued)
    return best;
}

// The time of the record entry behind a shown event (a suppression's own time for a
// suppressed detection), in the rules shown; NAN when there is none.
double EntryTime(const ShownEvent& e)
{
    const ItemRules& r = TaggingShownRules();
    if (e.entry < 0 || e.entry >= static_cast<int>(r.events.size())) return std::nan("");
    return r.events[static_cast<size_t>(e.entry)].t;
}

// The entry of `kind` on rule `block` at exactly time t, or -1.
int FindEntry(const ItemRules& r, EventKind kind, int block, double t)
{
    for (size_t i = 0; i < r.events.size(); ++i) {
        const EventEntry& x = r.events[i];
        if (x.kind == kind && x.block == block && x.t == t) return static_cast<int>(i);
    }
    return -1;
}

std::string RuleNameAt(const ItemRules& r, int b)
{
    return (b >= 0 && b < static_cast<int>(r.blocks.size())) ? RuleTitle(r.blocks[static_cast<size_t>(b)])
                                                              : std::string("rule");
}

// A user event on rule `block` at clip time t: its values measured there.
void AddUserEvent(int block, double t)
{
    const ItemRules& shown = TaggingShownRules();
    if (block < 0 || block >= static_cast<int>(shown.blocks.size()) || !std::isfinite(t)) return;
    EventEdit("RAV: Add event (" + RuleNameAt(shown, block) + ")", [block, t](ItemRules& r) {
        if (!BlockAt(r, block)) return false;
        double s = 0.0, v = 0.0;
        TaggingMeasureEvent(r, block, t, &s, &v);
        r.events.push_back(MakeUserEvent(block, t, s, v));
        return true;
    });
    SelectEventAt(block, t, EvGroup::User);
}

// Right-click / Del: a detection is suppressed, a suppression restored, a user event deleted.
void ToggleEvent(const ShownEvent& e)
{
    const ItemRules& shown = TaggingShownRules();
    const std::string rule = RuleNameAt(shown, e.block);
    const int block = e.block;
    if (e.kind == ShownKind::Detected) {
        const double t = e.t;
        EventEdit("RAV: Suppress event (" + rule + ")", [block, t](ItemRules& r) {
            if (!BlockAt(r, block)) return false;
            r.events.push_back(MakeSuppression(block, t));
            return true;
        });
    } else if (e.kind == ShownKind::Suppressed || e.kind == ShownKind::Orphan) {
        const double t0 = EntryTime(e);
        if (!std::isfinite(t0)) return;
        EventEdit("RAV: Restore event (" + rule + ")", [block, t0](ItemRules& r) {
            const int i = FindEntry(r, EventKind::Suppress, block, t0);
            if (i < 0) return false;
            r.events.erase(r.events.begin() + i);
            return true;
        });
    } else if (e.kind == ShownKind::User) {
        const double t0 = EntryTime(e);
        if (!std::isfinite(t0)) return;
        EventEdit("RAV: Delete event (" + rule + ")", [block, t0](ItemRules& r) {
            const int i = FindEntry(r, EventKind::User, block, t0);
            if (i < 0) return false;
            r.events.erase(r.events.begin() + i);
            return true;
        });
        ClearEventSelection();
    }
}

// A drag of a detection makes it the user's own at `to` (the detection is suppressed); a user
// event moves there. Its values are measured at its new time. One undo point.
void MoveEvent(const ShownEvent& e, double entry_t, double to)
{
    const ItemRules& shown = TaggingShownRules();
    const std::string rule = RuleNameAt(shown, e.block);
    const int block = e.block;
    if (e.kind == ShownKind::Detected) {
        const double det_t = e.t;
        EventEdit("RAV: Move event (" + rule + ")", [block, det_t, to](ItemRules& r) {
            if (!BlockAt(r, block)) return false;
            double s = 0.0, v = 0.0;
            TaggingMeasureEvent(r, block, to, &s, &v);
            r.events.push_back(MakeSuppression(block, det_t));
            r.events.push_back(MakeUserEvent(block, to, s, v));
            return true;
        });
    } else if (e.kind == ShownKind::User) {
        if (!std::isfinite(entry_t)) return;
        EventEdit("RAV: Move event (" + rule + ")", [block, entry_t, to](ItemRules& r) {
            const int i = FindEntry(r, EventKind::User, block, entry_t);
            if (i < 0) return false;
            EventEntry& x = r.events[static_cast<size_t>(i)];
            x.t = to;
            TaggingMeasureEvent(r, block, to, &x.strength, &x.speed);
            x.has_strength = x.has_speed = true;
            return true;
        });
    } else {
        return;
    }
    SelectEventAt(block, to, EvGroup::User);
}

// Clip time for project time p on the item's first pass, held inside it (a drop past its end
// lands on its last instant).
bool ClipTimeForDrop(const ItemClipMap& map, double p, double* clip_t)
{
    ClipPass pass;
    if (!FirstClipPass(map, &pass)) return false;
    p = std::min(std::max(p, pass.p0), pass.p1);
    return FirstPassClipTime(map, p, clip_t);
}

// Whether events can be edited now (rules shown and detection ran). 10-8b fb-1: a rule with an
// unmapped role no longer blocks the others' events (only its own row: RowSkipped).
bool EventsEditable(const TaggingModel& m)
{
    return m.item && m.has_record && m.detected && !m.nothing_runs;
}

// 10-8b fb-1: rule b is skipped (a role it reads has no bone): its row keeps its last Commit's
// markers and its events cannot be edited.
bool RowSkipped(const TaggingModel& m, int b)
{
    return b >= 0 && b < static_cast<int>(m.skipped.size()) && m.skipped[static_cast<size_t>(b)] != 0;
}

// Whether rule b's events can be edited now.
bool EventsEditableOn(const TaggingModel& m, int b)
{
    return EventsEditable(m) && !RowSkipped(m, b);
}

// Story 10-10a: a detection whose confidence is under the doubt limit (amber, "check it by ear").
bool DoubtfulEvent(const ShownEvent& e)
{
    return (e.kind == ShownKind::Detected || e.kind == ShownKind::Suppressed) && IsDoubtful(e.confidence);
}

// Story 10-10a: why an event is doubtful, for its tooltips.
std::string DoubtWhy(const ShownEvent& e)
{
    char buf[200];
    std::snprintf(buf, sizeof(buf),
                  "Doubtful (confidence %.0f %%): close to its detection threshold, it disappears when\n"
                  "the thresholds get a little stricter. Check it by ear.",
                  e.confidence * 100.0);
    return buf;
}

// The marker kinds a shown event draws, in a notify row from ry to ry + rh at x. Story 10-10a: a
// doubtful one (DoubtfulEvent) in amber (the caller's `col` replaced, its alpha kept) with a "?".
void DrawEventMark(ImDrawList* dl, const ShownEvent& e, float x, float ry, float rh, ImU32 col, bool selected)
{
    const bool doubt = DoubtfulEvent(e);
    if (doubt) col = (ui::kWarn & ~IM_COL32_A_MASK) | (col & IM_COL32_A_MASK);
    // 13-14: mockup px at the screen's DPI.
    const float y0 = ry + ui::Dp(2.0f), y1 = ry + rh - ui::Dp(2.0f);
    if (e.kind == ShownKind::Orphan) {
        for (float y = y0; y < y1; y += ui::Dp(4.0f))
            dl->AddLine(ImVec2(x, y), ImVec2(x, std::min(y + ui::Dp(2.0f), y1)), WithAlpha(col, 0x73), 1.0f);
    } else {
        const ImU32 c = e.kind == ShownKind::Suppressed ? WithAlpha(col, 0x59) : col;
        dl->AddLine(ImVec2(x, y0), ImVec2(x, y1), c, selected ? 1.5f : 1.0f);
        const ImVec2 a(x - ui::Dp(4.5f), y0), b(x + ui::Dp(4.5f), y0), d(x, y0 + ui::Dp(6.0f));
        if (e.kind == ShownKind::User) dl->AddTriangle(a, b, d, c, 1.5f);
        else dl->AddTriangleFilled(a, b, d, c);
    }
    if (e.kind == ShownKind::Suppressed || e.kind == ShownKind::Orphan)
        dl->AddLine(ImVec2(x - ui::Dp(4.0f), y1 - ui::Dp(2.0f)), ImVec2(x + ui::Dp(5.0f), y0 + ui::Dp(4.0f)), ui::kText, 1.3f);
    if (e.kind == ShownKind::User) {
        const float fs = ImGui::GetFontSize() * 0.85f;
        dl->AddText(ImGui::GetFont(), fs, ImVec2(x + ui::Dp(4.0f), y1 - fs), col, "you");
    }
    if (doubt) {
        const float fs = ImGui::GetFontSize() * 0.85f;
        dl->AddText(ImGui::GetFont(), fs, ImVec2(x + ui::Dp(4.0f), y1 - fs), col, "?");
    }
    if (selected)
        dl->AddRect(ImVec2(x - ui::Dp(7.0f), ry + 1.0f), ImVec2(x + ui::Dp(8.0f), ry + rh - 1.0f), kPlayhead, ui::Dp(3.0f));
}

// A number field bound to one value of the rules (display units): drag previews, release /
// Enter writes one undo point, Esc cancels.
// 13-14: `text_col` (non-zero) tones the number (kWarn: a sensitivity Detect raised, story 10-8h).
void NumberField(const char* id, double display_value, double step, int decimals, const char* unit, float width,
                 const std::string& undo, const std::function<bool(ItemRules&, double)>& set, ImU32 text_col = 0)
{
    double v = display_value;
    switch (ui::DragNumber(id, &v, step, decimals, unit, width, /*trim=*/false, text_col)) {
    case ui::DragNumberEvent::Live:
        Later([set, v, item = GetTaggingModel().item]() {
            if (GetTaggingModel().item != item) return;
            ItemRules p = TaggingShownRules();
            if (set(p, v)) TaggingPreview(p);
        });
        break;
    case ui::DragNumberEvent::Commit:
        Edit(undo, [set, v](ItemRules& r) { return set(r, v); });
        break;
    case ui::DragNumberEvent::Cancel:
        Later([]() { TaggingCancelPreview(); });
        break;
    default:
        break;
    }
}

// The next unused palette colour for a new rule.
ImU32 NextRuleColor(const std::vector<Block>& blocks)
{
    for (int i = 0; i < 8; ++i) {
        const uint32_t c = ToRecordColor(ui::kCurvePalette[(7 + i) % 8]);
        bool used = false;
        for (const Block& b : blocks)
            if (b.color == c) used = true;
        if (!used) return ui::kCurvePalette[(7 + i) % 8];
    }
    return ui::kCurvePalette[blocks.size() % 8];
}

// ---- Bone menus ------------------------------------------------------------------------------

std::string RefLabel(const std::vector<int>& ids)
{
    std::string s;
    for (size_t i = 0; i < ids.size(); ++i) s += (i ? "+" : "") + BoneRefLabel(ids[i]);
    return s.empty() ? std::string("?") : s;
}

// 10-4 follow-up: a bone of this skeleton with a parent and a child (a joint angle can be
// read there).
bool IsJointBone(const TaggingModel& m, int bone)
{
    if (bone < 0 || bone >= static_cast<int>(m.bone_parents.size())) return false;
    if (m.bone_parents[static_cast<size_t>(bone)] < 0) return false;
    for (int p : m.bone_parents)
        if (p == bone) return true;
    return false;
}

// A bone reference's bone on the loaded skeleton: a role through its mapping, a raw bone by
// its name. -1 when it does not resolve (unmapped, unknown).
int ResolveOnSkeleton(const TaggingModel& m, int id)
{
    if (id >= 0 && id < static_cast<int>(Role::Count)) {
        const int b = id < static_cast<int>(m.role_to_bone.size()) ? m.role_to_bone[static_cast<size_t>(id)] : -1;
        return (b >= 0 && b < static_cast<int>(m.bone_names.size())) ? b : -1;
    }
    // Story 10-3e: a custom role (or a colleague's) through its mapping by key.
    const std::string role_key = RoleKeyOfRef(id);
    if (!role_key.empty()) {
        const auto it = m.custom_role_to_bone.find(role_key);
        const int  b = it != m.custom_role_to_bone.end() ? it->second : -1;
        return (b >= 0 && b < static_cast<int>(m.bone_names.size())) ? b : -1;
    }
    for (size_t i = 0; i < m.bone_names.size(); ++i)
        if (BoneRefForBone(m.bone_names[i]) == id) return static_cast<int>(i);
    return -1;
}

// A role read by the rules but in no list ("tail end · not in your roles").
constexpr char kNotInRoles[] = " \xC2\xB7 not in your roles";

// Story 10-3e: the non-built-in role keys the Bone menu and the roles window list: the
// user's roles (in their order), then the keys the item's rules read that are in no list.
std::vector<std::string> CustomRoleRowKeys(const TaggingModel& m, std::vector<char>* foreign = nullptr)
{
    std::vector<std::string> keys;
    for (const CustomRole& c : m.custom_roles) keys.push_back(c.key);
    if (foreign) foreign->assign(keys.size(), 0);
    for (const std::string& k : m.rule_role_keys)
        if (std::find(keys.begin(), keys.end(), k) == keys.end()) {
            keys.push_back(k);
            if (foreign) foreign->push_back(1);
        }
    return keys;
}

// The Bone menu's list: the roles (under Legs, Arms, Body), then the raw bones. Returns the
// picked id, or -1. joints_only (a joint angle): a role or bone without a parent or a child is
// greyed out (a role is checked through its bone on this skeleton; an unmapped role stays offered).
int BoneMenuItems(int current_single, bool joints_only = false)
{
    int picked = -1;
    const TaggingModel& m = GetTaggingModel();
    const bool know_skeleton = joints_only && !m.bone_parents.empty();
    bool       first = true;
    RoleGroup  group = RoleGroup::Legs;
    for (Role role : RolesInListOrder()) {
        if (first || RoleGroupOf(role) != group) {
            if (!first) ui::MenuSeparator();
            group = RoleGroupOf(role);
            ui::MenuCaption(RoleGroupName(group));
            first = false;
        }
        const int  r = static_cast<int>(role);
        const bool sel = current_single == r;
        const int bone = r < static_cast<int>(m.role_to_bone.size()) ? m.role_to_bone[static_cast<size_t>(r)] : -1;
        const bool off = know_skeleton && bone >= 0 && !IsJointBone(m, bone);
        if (ImGui::Selectable(RoleShortLabel(role).c_str(), sel,
                              off ? ImGuiSelectableFlags_Disabled : ImGuiSelectableFlags_None))
            picked = r;
    }
    // Story 10-3e: the user's roles, then a colleague's the item reads, with the same greying.
    {
        std::vector<char>              foreign;
        const std::vector<std::string> keys = CustomRoleRowKeys(m, &foreign);
        if (!keys.empty()) {
            ui::MenuSeparator();
            ui::MenuCaption("Your roles");
        }
        for (size_t k = 0; k < keys.size(); ++k) {
            const int  id = BoneRefId(std::string("role:") + keys[k]);
            const auto it = m.custom_role_to_bone.find(keys[k]);
            const int  bone = it != m.custom_role_to_bone.end() ? it->second : -1;
            const bool off = know_skeleton && bone >= 0 && !IsJointBone(m, bone);
            ImGui::PushID(keys[k].c_str());
            const std::string label = BoneRefLabel(id) + (foreign[k] ? kNotInRoles : "");
            if (ImGui::Selectable(label.c_str(), current_single == id,
                                  off ? ImGuiSelectableFlags_Disabled : ImGuiSelectableFlags_None))
                picked = id;
            if (foreign[k]) ui::ItemTip("Not in your roles (from these rules)");
            ImGui::PopID();
        }
    }
    if (!m.bone_names.empty()) {
        ui::MenuSeparator();
        ui::MenuCaption("Bones");
        for (size_t i = 0; i < m.bone_names.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const int id = BoneRefForBone(m.bone_names[i]);
            const bool off = know_skeleton && !IsJointBone(m, static_cast<int>(i));
            if (ImGui::Selectable(m.bone_names[i].c_str(), current_single == id,
                                  off ? ImGuiSelectableFlags_Disabled : ImGuiSelectableFlags_None))
                picked = id;
            ImGui::PopID();
        }
    }
    return picked;
}

// ---- 10-3 fb-2: compartments and aligned sentences ------------------------------------------
// The components live in ui_theme (ui::Card, ui::Sentence, ui::TrackFill, ...). 13-14: the chips too
// (ui::BeginChipCombo, kept within the sentence's right edge).

using ui::Card;
using ui::EllipsisText;
using ui::kCardPad;
using ui::MakeSentence;
using ui::NumberFieldWidth;
using ui::RuleStripe;
using ui::Sentence;
using ui::SentenceRow;
using ui::TrackEdge;
using ui::TrackFill;

// The label column of the inspector's sentences: as wide as its widest label (the IF / AND
// badge included).
float InspectorColumnWidth()
{
    static const char* const kLabels[] = {"reads", "from", "goes", "margin", "at", "of",
                                          "Offset", "Min length", "Cooldown"};
    return ui::SentenceColumnWidth(kLabels, static_cast<int>(sizeof(kLabels) / sizeof(kLabels[0])), "AND");
}

Sentence InspectorSentence(float x0, float right)
{
    return MakeSentence(x0, right, InspectorColumnWidth());
}

// A sentence's chip: ui::BeginChipCombo sized to its preview (never under min_w, mockup px) within
// the sentence's right edge, its list a menu. Call ui::EndChipCombo only when it returned true.
bool BeginSentenceChip(const Sentence& s, const char* id, const char* preview, float min_w, bool disabled = false)
{
    return ui::BeginChipCombo(id, preview, ui::Dp(min_w), disabled, ImGuiComboFlags_HeightLarge, s.right);
}

float ChipWidth(const char* preview, float min_w)
{
    return ui::ChipComboWidth(preview, ui::Dp(min_w));
}

// ---- Strip -----------------------------------------------------------------------------------

// A lane's value range: the curve over the whole clip, plus the saved threshold and re-arm
// level (stable while a line is dragged), padded.
void LaneRange(const std::vector<double>& curve, const Condition* saved, double* lo, double* hi)
{
    double a = 0.0, b = 0.0;
    bool any = false;
    for (double v : curve) {
        if (!std::isfinite(v)) continue;
        if (!any) a = b = v;
        a = std::min(a, v);
        b = std::max(b, v);
        any = true;
    }
    if (saved) {
        const double m = std::max(0.0, saved->margin);
        const double re = saved->dir == Direction::Below ? saved->threshold + m : saved->threshold - m;
        for (double v : {saved->threshold, re}) {
            if (!std::isfinite(v)) continue;
            if (!any) a = b = v;
            a = std::min(a, v);
            b = std::max(b, v);
            any = true;
        }
    }
    if (!(b - a > 1e-9)) {
        a -= 0.5;
        b += 0.5;
    }
    const double pad = (b - a) * 0.08;
    *lo = a - pad;
    *hi = b + pad;
}

// The first rule (not an auto block), or -1 when the item has none.
int FirstRuleIndex(const std::vector<Block>& blocks)
{
    for (size_t i = 0; i < blocks.size(); ++i)
        if (!IsAutoBlock(blocks[i])) return static_cast<int>(i);
    return -1;
}

void CloseClearItem();  // 13-26 (the footer's Clear item data)

// The item under the playhead changed: a running number drag or typed value, a preview
// and a line drag belonged to the previous one (nothing of them is written).
void OnItemChanged(MediaItem* item)
{
    g_sel_item = item;
    // Story 10-8b: the first rule (auto blocks are set in their own section), else nothing: an
    // auto row is selected only by clicking it on the strip.
    g_sel = FirstRuleIndex(TaggingShownRules().blocks);
    g_drag = StripDrag::None;
    ClearEventSelection();
    ClearLastApplyResult();
    ui::DragNumberReset();
    TaggingCancelPreview();
    CloseClearItem();  // 13-26: the band and its note belong to the item
}

void DashedHLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col)
{
    // Freeze audit #1: only the dashes inside the clip rect, never more than a cap.
    const float     d = ui::Dp(4.0f);
    const dash::Run r = dash::Visible(x0, x1, ui::Dp(7.0f), d, dl->GetClipRectMin().x, dl->GetClipRectMax().x);
    for (int i = 0; i < r.count; ++i) {
        const double x = r.first + i * r.step;
        dl->AddLine(ImVec2(static_cast<float>(x), y), ImVec2(static_cast<float>(std::min(x + d, static_cast<double>(x1))), y), col, 1.0f);
    }
}

// Centred message lines over a rect.
void CenterLines(ImDrawList* dl, ImVec2 a, ImVec2 b, const char* l1, ImU32 c1, const char* l2 = nullptr,
                 ImU32 c2 = ui::kMuted)
{
    const float th = ImGui::GetTextLineHeight();
    const float total = l2 ? th * 2.0f + ui::Dp(4.0f) : th;
    float y = (a.y + b.y - total) * 0.5f;
    for (int k = 0; k < 2; ++k) {
        const char* l = k == 0 ? l1 : l2;
        if (!l) continue;
        const ImVec2 ts = ImGui::CalcTextSize(l);
        dl->AddText(ImVec2(std::max(a.x + ui::Dp(6.0f), (a.x + b.x - ts.x) * 0.5f), y), k == 0 ? c1 : c2, l);
        y += th + ui::Dp(4.0f);
    }
}

struct LaneGeom {
    int    cond = 0;
    float  y0 = 0.0f, y1 = 0.0f;
    double lo = 0.0, hi = 1.0;
    float  Y(double v) const
    {
        const double f = (std::min(std::max(v, lo), hi) - lo) / (hi - lo);
        return y1 - ui::Dp(3.0f) - static_cast<float>(f) * (y1 - y0 - ui::Dp(6.0f));
    }
    double V(float y) const { return lo + static_cast<double>((y1 - ui::Dp(3.0f) - y) / (y1 - y0 - ui::Dp(6.0f))) * (hi - lo); }
};

}  // namespace

float TaggingStripHeight(float client_h)
{
    if (g_strip_h < 0.0f) g_strip_h = LoadPrefFloat(kPrefStripHeight, ui::Dp(kStripDefaultHeight));
    return std::min(std::max(g_strip_h, ui::Dp(kTaggingStripMinHeight)), StripMaxHeight(client_h));
}

float TaggingPanelFootprint(int client_w)
{
    if (!TaggingViewActive()) return 0.0f;
    // A narrow window keeps some room for the 3D view.
    const float w = std::min(PanelWidth(), std::max(ui::Dp(160.0f), static_cast<float>(client_w) * 0.7f));
    return w + 2.0f * kTaggingGap;
}

bool TaggingGestureActive()
{
    return g_drag == StripDrag::Threshold || g_drag == StripDrag::Margin || g_drag == StripDrag::Event ||
           ui::DragNumberActive();
}

void TaggingAddEventAtPlayhead()
{
    const TaggingModel& m = GetTaggingModel();
    if (!EventsEditableOn(m, g_sel)) return;
    const ItemRules& rules = TaggingShownRules();
    if (g_sel < 0 || g_sel >= static_cast<int>(rules.blocks.size())) return;
    double clip_t = 0.0;
    if (!FirstPassClipTime(m.map, Playhead(nullptr), &clip_t)) return;  // the playhead is off the clip's first pass
    AddUserEvent(g_sel, clip_t);
}

void TaggingDeleteSelectedEvent()
{
    const TaggingModel& m = GetTaggingModel();
    if (!EventsEditable(m)) return;
    if (const ShownEvent* e = SelectedEvent(m))
        if (!RowSkipped(m, e->block)) ToggleEvent(*e);
}

bool TaggingConsumeMenuRequest()
{
    const bool r = g_menu_request;
    g_menu_request = false;
    return r;
}

void TaggingEndGestures()
{
    if (GetTaggingModel().previewing) TaggingCommitPreview("RAV: Edit auto-tagging rule");
    g_drag = StripDrag::None;
    g_panel_drag = false;
    ui::DragNumberReset();
}

bool TaggingSelectedRuleBones(std::vector<int>* bones, unsigned int* colour)
{
    if (bones) bones->clear();
    if (!TaggingViewActive()) return false;
    const TaggingModel& m = GetTaggingModel();
    if (!m.file_loaded || m.bone_names.empty() || m.item != g_sel_item) return false;
    const ItemRules& rules = TaggingShownRules();
    if (g_sel < 0 || g_sel >= static_cast<int>(rules.blocks.size())) return false;
    const Block& blk = rules.blocks[static_cast<size_t>(g_sel)];
    AutoKind     auto_kind;
    char         auto_side = 'L';
    if (bones && AutoBlockKind(blk, &auto_kind, &auto_side)) {
        // Stories 10-8b, 10-8c: an auto block shows its kind's roles (a foot's parts, a hand),
        // each bone once.
        for (Role role : AutoKindRow(auto_kind).roles(auto_side)) {
            const size_t r = static_cast<size_t>(role);
            const int    bone = r < m.role_to_bone.size() ? m.role_to_bone[r] : -1;
            if (bone >= 0 && std::find(bones->begin(), bones->end(), bone) == bones->end()) bones->push_back(bone);
        }
    } else if (bones)
        *bones = RuleBonesOnSkeleton(blk, m.role_to_bone, m.custom_role_to_bone, m.bone_names, m.bone_parents);
    if (colour) *colour = RuleColor(rules.blocks[static_cast<size_t>(g_sel)]);
    return true;
}

void DrawTaggingStrip(float x, float y, float w, float h)
{
    RAV_QUIET_SCOPE("Tagging strip", nullptr);  // freeze audit
    const TaggingModel& m = GetTaggingModel();
    if (m.item != g_sel_item) OnItemChanged(m.item);
    const ItemRules& rules = TaggingShownRules();
    if (g_sel >= static_cast<int>(rules.blocks.size()) || g_sel < -1) g_sel = FirstRuleIndex(rules.blocks);

    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(std::max(w, ui::Dp(160.0f)), h), ImGuiCond_Always);
    ui::PushPanelStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Dp(8.0f), ui::Dp(6.0f)));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##tagstrip", nullptr, kFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        StripHeightGrip(g_strip_grip, "##tagstripgrip", &g_strip_h, h, ui::Dp(kTaggingStripMinHeight),
                        StripMaxHeight(ImGui::GetIO().DisplaySize.y), kPrefStripHeight);

        bool playing = false;
        const double playhead = Playhead(&playing);
        const double fps = ProjectFps();
        const float th = ImGui::GetTextLineHeight();

        // ---- Header: timecode, the selected rule, Analyse ----
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float head_h = ImGui::GetFrameHeight();
        char tc[32];
        FormatTime(playhead, tc, sizeof(tc));
        dl->AddText(ImVec2(c0.x, c0.y + (head_h - th) * 0.5f), ui::kMuted, tc);
        {
            const char* label = "Analyse##taganalyse";
            const float bw = ui::ButtonWidth(label);
            const float gap = ui::Dp(8.0f);
            // Story 10-4: "+ Event [E]" adds a user event at the playhead on the selected rule.
            // 13-14: the theme's add button with its key cap (G-15), the Signals toggle (.btn.on).
            {
                const char* key = ShortcutKeyLabel(kShortcutTagAddEvent);
                const float ew = ui::AddButtonWidth("+ Event##tagaddev", key);  // its natural width
                const ImVec2 ep(c0.x + avail_w - bw - gap - ew, c0.y);
                ImGui::SetCursorScreenPos(ep);
                const bool can_add = EventsEditableOn(m, g_sel) && g_sel >= 0 && g_sel < static_cast<int>(rules.blocks.size());
                if (!can_add) ImGui::BeginDisabled();
                if (ui::AddButton("+ Event##tagaddev", ImVec2(ew, 0.0f), key)) Later([]() { TaggingAddEventAtPlayhead(); });
                if (!can_add) ImGui::EndDisabled();
                ui::ItemTip("Adds your own event at the playhead on the selected rule.\n"
                            "Double-click a rule's row to add one there.");
                // Story 10-8s: "Signals" shows what a selected auto row reads (a viewer pref).
                if (g_auto_signals < 0) g_auto_signals = LoadPrefBool(kPrefAutoSignals, false) ? 1 : 0;
                const char* sl = "Signals##tagautosig";
                const float sw = ui::ButtonWidth(sl);
                const ImVec2 sp(ep.x - gap - sw, c0.y);
                ImGui::SetCursorScreenPos(sp);
                if (ui::ToggleButton(sl, g_auto_signals != 0, ImVec2(sw, 0.0f))) {
                    g_auto_signals = g_auto_signals ? 0 : 1;
                    SavePrefBool(kPrefAutoSignals, g_auto_signals != 0);
                }
                ui::ItemTip("Signals: with an auto row selected, shows each part it reads and\n"
                            "its sensitivity's line, to see why it found nothing.\n"
                            "A view setting only: nothing is written to the project.");
            }
            ImGui::SetCursorScreenPos(ImVec2(c0.x + avail_w - bw, c0.y));
            // Story 10-8b: auto blocks have no threshold: Analyse needs a rule.
            const bool can = m.item && m.has_record && m.missing_count == 0 && m.file_loaded &&
                             std::any_of(rules.blocks.begin(), rules.blocks.end(), [](const Block& b) { return !IsAutoBlock(b); });
            if (!can) ImGui::BeginDisabled();
            if (ui::SolidButton(label, ImVec2(bw, 0.0f))) Later([]() { TaggingAnalyse(); });
            if (!can) ImGui::EndDisabled();
            ui::ItemTip("Proposes this item's thresholds from the clip.\nFixed (locked) conditions keep theirs.");
        }

        // ---- The body: a gutter of labels, then the lanes over the view window ----
        const float body_top = c0.y + head_h + ui::Dp(6.0f);
        const float body_bottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - ui::Dp(6.0f);
        const float gutter = std::min(ui::Dp(160.0f), std::max(ui::Dp(90.0f), avail_w * 0.22f));
        const float lane_x = c0.x + gutter;
        // 2026-10-21: a fixed column at the right for the lanes' vertical scroll bar (reserved
        // even when everything fits, so the lanes never change width when it appears).
        const float sb_w = ui::Dp(10.0f);
        const float lane_w = std::max(ui::Dp(20.0f), avail_w - gutter - sb_w);
        const float ruler_h = std::floor(ImGui::GetFontSize()) + ui::Dp(kStripRulerTickRoom);
        const float rows_top = body_top + ruler_h;
        const ImVec2 area0(c0.x, body_top);
        const ImVec2 area1(c0.x + avail_w - sb_w, std::max(body_top + ui::Dp(10.0f), body_bottom));

        // One invisible button over the body: it takes the clicks (seek, select, line drags).
        ImGui::SetCursorScreenPos(area0);
        ImGui::InvisibleButton("##tagarea", ImVec2(area1.x - area0.x, area1.y - area0.y));
        const bool area_active = ImGui::IsItemActive();
        const bool area_hovered = ImGui::IsItemHovered();
        const bool area_pressed = ImGui::IsItemActivated();
        const bool area_released = ImGui::IsItemDeactivated();
        const ImVec2 mouse = ImGui::GetIO().MousePos;

        const char* msg1 = nullptr;
        const char* msg2 = nullptr;
        ImU32 msg_col = ui::kFaint;
        char miss_line[160];
        std::string miss_names;
        if (!m.item) {
            msg1 = "No animation item under the playhead";
        } else if (!m.file_loaded) {
            msg1 = "The animation file did not load: no signal to draw.";
        } else if (m.unreadable) {
            msg1 = "This item's rules could not be read.";
            msg2 = "Pick a preset in the panel to replace them.";
        } else if (m.nothing_runs) {
            // 10-8b fb-1: only when no rule is left to run and no auto block is on.
            std::snprintf(miss_line, sizeof(miss_line), "%d role%s no bone on this skeleton: no signal to draw.",
                          m.missing_count, m.missing_count == 1 ? " has" : "s have");
            msg1 = miss_line;
            msg_col = ui::kBadInk;
            miss_names = "Missing: " + m.missing + ". Commit skips this item until they have a bone.";
            msg2 = miss_names.c_str();
        } else if (!m.sample_error.empty()) {
            msg1 = m.sample_error.c_str();
        } else if (rules.blocks.empty()) {
            msg1 = "Nothing to detect yet. Tick event types under Smart Detection and press Detect,";
            msg2 = "or add a rule (+ Rule), or pick a preset.";
        }

        if (!m.item || !(m.map.item_len > 0.0)) {
            StripViewReset(g_view);
            g_vscroll = g_vcontent_h = 0.0f;  // review: no lanes, nothing to scroll (no stale bar on the next item)
            g_vsb_drag = false;
            dl->AddRectFilled(ImVec2(lane_x, rows_top), area1, ui::kBg, ui::kRadiusSm);
            CenterLines(dl, ImVec2(lane_x, rows_top), area1, msg1 ? msg1 : "No animation item under the playhead",
                        msg_col, msg2);
        } else {
            const double item_start = m.map.item_pos;
            const double item_end = m.map.item_pos + m.map.item_len;
            const bool hold = area_active && g_drag != StripDrag::None;
            // 2026-10-21: the vertical scroll of the lanes (last frame's content height). The user's
            // "Scroll vertically" wheel / keys (view_nav.h: REAPER's Ctrl+Alt+wheel by default), or
            // the plain wheel over the label column (as over REAPER's track panel) or over the bar's
            // column (review: as over any scroll bar), or the bar.
            const float vis_h = std::max(1.0f, area1.y - rows_top);
            const float v_max = std::max(0.0f, g_vcontent_h - vis_h);
            const bool  v_scrolls = v_max > 0.5f;
            const ImGuiIO& io = ImGui::GetIO();
            const bool off_lanes = mouse.x < lane_x || (mouse.x >= area1.x && mouse.x <= c0.x + avail_w);
            const bool gutter_wheel = v_scrolls && io.MouseWheel != 0.0f && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift &&
                                      ImGui::IsWindowHovered() && off_lanes && mouse.y >= rows_top &&
                                      mouse.y <= area1.y;
            ViewNavStep vnav;
            const StripWindow win = StripViewUpdate(g_view, item_start, item_end, playhead, playing, fps, hold,
                                                    ImGui::IsWindowHovered(), mouse.x, lane_x, lane_w,
                                                    v_scrolls ? kNavMovesScrollV : 0, &vnav, gutter_wheel);
            {
                // Units: a wheel notch scrolls 15 % of the room under the ruler, a page all of it.
                const double notches = gutter_wheel ? -static_cast<double>(io.MouseWheel)
                                                    : vnav.scroll_v + vnav.scroll_v_pages / 0.15;
                g_vscroll += static_cast<float>(notches * 0.15) * vis_h;
                // The bar: the reserved column at the right, under the ruler.
                if (v_scrolls) {
                    const float sx0 = area1.x + ui::Dp(2.0f), sx1 = c0.x + avail_w;
                    const float thumb_h = std::max(ui::Dp(16.0f), vis_h * vis_h / g_vcontent_h);
                    const float travel = std::max(1.0f, vis_h - thumb_h);
                    ImGui::SetCursorScreenPos(ImVec2(sx0, rows_top));
                    ImGui::InvisibleButton("##tagvsb", ImVec2(std::max(1.0f, sx1 - sx0), vis_h));
                    const bool  sb_hot = ImGui::IsItemHovered();
                    const float ty = rows_top + travel * std::min(1.0f, std::max(0.0f, g_vscroll / v_max));
                    if (ImGui::IsItemActivated()) {
                        // On the thumb: drag it from there; beside it: the thumb's middle jumps to the mouse.
                        g_vsb_grab = (mouse.y >= ty && mouse.y <= ty + thumb_h) ? mouse.y - ty : thumb_h * 0.5f;
                        g_vsb_drag = true;
                    }
                    if (!ImGui::IsItemActive()) g_vsb_drag = false;
                    if (g_vsb_drag) g_vscroll = (mouse.y - g_vsb_grab - rows_top) / travel * v_max;
                    if (sb_hot && !g_vsb_drag) ui::ItemTipText("Drag to scroll the lanes");
                    g_vscroll = std::min(std::max(g_vscroll, 0.0f), v_max);
                    const float ty2 = rows_top + travel * (g_vscroll / v_max);
                    dl->AddRectFilled(ImVec2(sx0, rows_top), ImVec2(sx1, rows_top + vis_h), ui::kBg, (sx1 - sx0) * 0.5f);
                    dl->AddRectFilled(ImVec2(sx0 + 1.0f, ty2 + 1.0f), ImVec2(sx1 - 1.0f, ty2 + thumb_h - 1.0f),
                                      g_vsb_drag || sb_hot ? ui::kMuted : ui::kStrokeStrong, (sx1 - sx0) * 0.5f);
                } else {
                    g_vsb_drag = false;
                }
                g_vscroll = std::min(std::max(g_vscroll, 0.0f), v_max);
            }
            auto x_of = [&](double t) { return StripX(win, lane_x, lane_w, t); };
            const double t_mouse = StripTimeAt(win, lane_x, lane_w, mouse.x);
            const StripRuler ruler = StripRulerFor(win, lane_w, fps);
            DrawStripRuler(dl, win, ruler, lane_x, lane_w, rows_top, ruler_h, fps);
            // Story 10-4: RAV plays the clip once then holds its last frame: the strip shows the
            // clip's first pass only (as Apply writes its markers).
            std::vector<ClipPass> passes;
            {
                ClipPass fp;
                if (FirstClipPass(m.map, &fp)) passes.push_back(fp);
            }
            const float zx0 = x_of(item_start), zx1 = x_of(item_end);

            // The item's zone in the lanes area (outside it: dimmed).
            auto dim_outside = [&](float ya, float yb) {
                if (zx0 > lane_x) dl->AddRectFilled(ImVec2(lane_x, ya), ImVec2(std::min(zx0, lane_x + lane_w), yb), ui::kOutsideDim);
                if (zx1 < lane_x + lane_w)
                    dl->AddRectFilled(ImVec2(std::max(zx1, lane_x), ya), ImVec2(lane_x + lane_w, yb), ui::kOutsideDim);
            };

            const bool can_draw = msg1 == nullptr && m.detected;
            if (!can_draw) {
                dl->AddRectFilled(ImVec2(lane_x, rows_top), area1, ui::kBg, ui::kRadiusSm);
                if (m.nothing_runs) dl->AddRect(ImVec2(lane_x, rows_top), area1, WithAlpha(kBad, 0x99), ui::kRadiusSm);
                CenterLines(dl, ImVec2(lane_x, rows_top), area1, msg1 ? msg1 : "Detecting...", msg_col, msg2);
                if (area_pressed) g_drag = StripDrag::Scrub;
                g_vcontent_h = 0.0f;
                g_vscroll = 0.0f;
            } else {
                // ---- Notify rows: one per rule, its markers ----
                // 2026-10-21: the rows and the lanes under them scroll (y_top: the content's top, under
                // the ruler less the scroll); drawn clipped to the room under the ruler.
                const float y_top = rows_top - g_vscroll;
                dl->PushClipRect(ImVec2(c0.x, rows_top), area1, true);
                const int nb = static_cast<int>(rules.blocks.size());
                const ShownEvent* sel_ev = SelectedEvent(m);
                const float row_h = std::max(ui::Dp(16.0f), th + ui::Dp(6.0f));
                // 10-3 fb-2: every notify row and condition lane is one boxed track (a header
                // cell in the gutter, its lane), kTrackGap apart. A shortened header keeps its
                // full text for the tooltip.
                const float kTrackGap = ui::Dp(3.0f);
                struct GutterTip {
                    float       y0, y1;
                    std::string text;
                };
                std::vector<GutterTip> gutter_tips;
                std::vector<float> row_y(static_cast<size_t>(nb));
                for (int b = 0; b < nb; ++b) {
                    const Block& blk = rules.blocks[static_cast<size_t>(b)];
                    const float ry = y_top + kTrackGap + static_cast<float>(b) * (row_h + kTrackGap);
                    row_y[static_cast<size_t>(b)] = ry;
                    const bool sel = b == g_sel;
                    TrackFill(dl, c0.x, lane_x, lane_x + lane_w, ry, ry + row_h, ui::kBg);
                    if (sel)
                        dl->AddRectFilled(ImVec2(lane_x, ry), ImVec2(lane_x + lane_w, ry + row_h), ui::kAccentFaint,
                                          ui::kRadiusSm, ImDrawFlags_RoundCornersRight);
                    dl->PushClipRect(ImVec2(lane_x, ry), ImVec2(lane_x + lane_w, ry + row_h), true);
                    // Story 10-4: the rule's events (detected, suppressed, orphan suppressions,
                    // the user's own), on the clip's first pass.
                    {
                        const ImU32 col = RuleColor(blk);
                        const bool dragging = g_drag == StripDrag::Event && g_drag_moved && g_drag_ev.block == b;
                        for (const ShownEvent& e : m.events) {
                            if (e.block != b) continue;
                            double pt = 0.0;
                            if (!FirstPassProjectTime(m.map, e.t, &pt) || pt < win.v0 || pt > win.v1) continue;
                            const bool is_sel = sel_ev && sel_ev->block == e.block && sel_ev->t == e.t && sel_ev->kind == e.kind;
                            const bool moving = dragging && e.kind == g_drag_ev.kind && e.t == g_drag_ev.t;
                            const float ex = std::floor(x_of(pt)) + 0.5f;
                            DrawEventMark(dl, e, ex, ry, row_h, moving ? WithAlpha(col, 0x40) : col, is_sel && !moving);
                            if constexpr (kWithSounds) DrawSoundStripGlyph(dl, m, e, ex, ry + row_h);  // Epic 13 (13-8)
                        }
                        if (dragging) {  // where it lands: the user's own event
                            double pt = 0.0;
                            if (FirstPassProjectTime(m.map, g_drag_ev_to, &pt)) {
                                ShownEvent ghost = g_drag_ev;
                                ghost.kind = ShownKind::User;
                                DrawEventMark(dl, ghost, std::floor(x_of(pt)) + 0.5f, ry, row_h, col, true);
                            }
                        }
                    }
                    // 10-8b fb-1: a rule skipped for a missing role names it (its marks are the
                    // last Commit's, kept until the role has a bone).
                    if (RowSkipped(m, b) && static_cast<size_t>(b) < m.skipped_missing.size()) {
                        const std::string note = "No bone for: " + m.skipped_missing[static_cast<size_t>(b)];
                        const ImVec2      tp(lane_x + ui::Dp(6.0f), ry + (row_h - th) * 0.5f);
                        const ImVec2      ts = ImGui::CalcTextSize(note.c_str());
                        dl->AddRectFilled(ImVec2(tp.x - ui::Dp(3.0f), ry + 1.0f),
                                          ImVec2(std::min(tp.x + ts.x + ui::Dp(3.0f), lane_x + lane_w), ry + row_h - 1.0f),
                                          WithAlpha(ui::kBg, 0x59), ui::kRadiusSm);  // light: the kept marks show through
                        dl->AddText(tp, ui::kBadInk, note.c_str());
                    }
                    dl->PopClipRect();
                    dim_outside(ry, ry + row_h);  // over the marks too (outside the item: dimmed)
                    TrackEdge(dl, c0.x, lane_x, lane_x + lane_w, ry, ry + row_h, sel ? ui::kAccentLine : ui::kStroke);
                    if (sel)  // the selected rule: a stripe in its colour on its header's left
                        RuleStripe(dl, ImVec2(c0.x, ry), ImVec2(lane_x + lane_w, ry + row_h), RuleColor(blk), ui::kRadiusSm);
                    dl->AddCircleFilled(ImVec2(c0.x + ui::Dp(11.0f), ry + row_h * 0.5f), ui::Dp(3.5f),
                                        blk.enabled ? RuleColor(blk) : WithAlpha(RuleColor(blk), 0x66), 12);
                    const std::string title = RuleTitle(blk);
                    if (EllipsisText(dl, ImVec2(c0.x + ui::Dp(20.0f), ry + (row_h - th) * 0.5f), lane_x - ui::Dp(5.0f),
                                     blk.enabled ? (sel ? ui::kText : ui::kMuted) : ui::kFaint, title))
                        gutter_tips.push_back({ry, ry + row_h, title});
                }
                const float rows_bottom = y_top + kTrackGap + static_cast<float>(nb) * (row_h + kTrackGap);
                float content_bottom = rows_bottom + g_vscroll;  // unscrolled: the content's height for the bar

                // ---- The selected rule's lanes ----
                std::vector<LaneGeom> lanes;
                const Block* sel_blk = (g_sel >= 0 && g_sel < nb) ? &rules.blocks[static_cast<size_t>(g_sel)] : nullptr;
                const BlockTrace* bt = (sel_blk && g_sel < static_cast<int>(m.trace.blocks.size()))
                                           ? &m.trace.blocks[static_cast<size_t>(g_sel)]
                                           : nullptr;
                const float lanes_top = rows_bottom + ui::Dp(4.0f);
                const float lanes_top_u = lanes_top + g_vscroll;  // unscrolled: the lanes' height never follows the scroll
                if (sel_blk && bt && bt->ran) {
                    const int nc = static_cast<int>(sel_blk->conditions.size());
                    const float gap = kTrackGap;
                    // They fill the room under the rows, at least 28 px each (more: the strip scrolls).
                    const float lh = std::max(ui::Dp(28.0f), (area1.y - lanes_top_u - gap * static_cast<float>(nc - 1)) / nc);
                    if (nc > 0) content_bottom = lanes_top_u + static_cast<float>(nc) * lh + gap * static_cast<float>(nc - 1);
                    const Block* saved_blk =
                        g_sel < static_cast<int>(m.rules.blocks.size()) ? &m.rules.blocks[static_cast<size_t>(g_sel)] : nullptr;
                    const ImU32 rc = RuleColor(*sel_blk);
                    const double rate_hz = m.trace.rate_hz > 0.0 ? m.trace.rate_hz : 240.0;
                    const double item_rate = m.map.rate > 0.0 ? m.map.rate : 1.0;
                    double clip_now = 0.0;
                    const bool now_in = FirstPassClipTime(m.map, playhead, &clip_now);
                    for (int c = 0; c < nc; ++c) {
                        LaneGeom L;
                        L.cond = c;
                        L.y0 = lanes_top + static_cast<float>(c) * (lh + gap);
                        L.y1 = L.y0 + lh;
                        if (L.y1 - L.y0 < ui::Dp(12.0f)) break;
                        const Condition& cd = sel_blk->conditions[static_cast<size_t>(c)];
                        const Condition* saved =
                            (saved_blk && c < static_cast<int>(saved_blk->conditions.size())) ? &saved_blk->conditions[static_cast<size_t>(c)]
                                                                                             : &cd;
                        const std::vector<double>& curve = bt->curves[static_cast<size_t>(c)];
                        const std::vector<char>& hold = bt->holds[static_cast<size_t>(c)];
                        LaneRange(curve, saved, &L.lo, &L.hi);
                        lanes.push_back(L);

                        TrackFill(dl, c0.x, lane_x, lane_x + lane_w, L.y0, L.y1, ui::kBg);
                        dl->PushClipRect(ImVec2(lane_x, L.y0), ImVec2(lane_x + lane_w, L.y1), true);
                        // Column by column over each pass of the clip: the whole-rule shading,
                        // then the curve (its min / max in the column), bright where it holds.
                        const int n = static_cast<int>(curve.size());
                        for (const ClipPass& p : passes) {
                            const double pa = std::max(p.p0, win.v0), pb = std::min(p.p1, win.v1);
                            if (!(pb > pa) || n < 1) continue;
                            const int xa = static_cast<int>(std::floor(x_of(pa)));
                            const int xb = static_cast<int>(std::ceil(x_of(pb)));
                            float shade_from = -1.0f;
                            bool have_prev = false;
                            float prev_y = 0.0f;
                            for (int px = xa; px < xb; ++px) {
                                const double ta = std::max(pa, StripTimeAt(win, lane_x, lane_w, static_cast<float>(px)));
                                const double tb = std::min(pb, StripTimeAt(win, lane_x, lane_w, static_cast<float>(px + 1)));
                                if (!(tb > ta)) continue;
                                const double sa = SamplePosInPass(p, ta, item_rate, rate_hz);
                                const double sb = SamplePosInPass(p, tb, item_rate, rate_hz);
                                const double va = InterpSample(curve, sa), vb = InterpSample(curve, sb);
                                double lo = std::min(va, vb), hi = std::max(va, vb);
                                const int i_lo = std::max(0, static_cast<int>(std::ceil(sa)));
                                const int i_hi = std::min(n - 1, static_cast<int>(std::floor(sb)));
                                for (int i = i_lo; i <= i_hi; ++i) {
                                    lo = std::min(lo, curve[static_cast<size_t>(i)]);
                                    hi = std::max(hi, curve[static_cast<size_t>(i)]);
                                }
                                const int h_lo = std::max(0, std::min(n - 1, static_cast<int>(std::floor(sa))));
                                const int h_hi = std::max(0, std::min(n - 1, static_cast<int>(std::ceil(sb))));
                                bool any_hold = false, any_active = false;
                                for (int i = h_lo; i <= h_hi; ++i) {
                                    if (static_cast<size_t>(i) < hold.size() && hold[static_cast<size_t>(i)]) any_hold = true;
                                    if (static_cast<size_t>(i) < bt->active.size() && bt->active[static_cast<size_t>(i)])
                                        any_active = true;
                                }
                                const float fx = static_cast<float>(px);
                                if (any_active && shade_from < 0.0f) shade_from = fx;
                                if (!any_active && shade_from >= 0.0f) {
                                    dl->AddRectFilled(ImVec2(shade_from, L.y0), ImVec2(fx, L.y1), WithAlpha(rc, 0x24));
                                    shade_from = -1.0f;
                                }
                                const ImU32 ink = any_hold ? ui::kText : ui::kFaint;
                                const float ya = L.Y(va), yb = L.Y(vb);
                                if (have_prev) dl->AddLine(ImVec2(fx, prev_y), ImVec2(fx + 0.5f, ya), ink, 1.3f);
                                dl->AddLine(ImVec2(fx + 0.5f, L.Y(hi)), ImVec2(fx + 0.5f, L.Y(lo) + 0.01f), ink, 1.3f);
                                dl->AddLine(ImVec2(fx + 0.5f, ya), ImVec2(fx + 1.0f, yb), ink, 1.3f);
                                prev_y = yb;
                                have_prev = true;
                            }
                            if (shade_from >= 0.0f)
                                dl->AddRectFilled(ImVec2(shade_from, L.y0), ImVec2(static_cast<float>(xb), L.y1), WithAlpha(rc, 0x24));
                        }
                        // Threshold (solid) and re-arm level (dashed), the band between them.
                        const float yt = L.Y(cd.threshold);
                        const double m_ = std::max(0.0, cd.margin);
                        const bool hot = (g_drag == StripDrag::Threshold || g_drag == StripDrag::Margin) &&
                                         g_drag_block == g_sel && g_drag_cond == c;
                        if (m_ > 0.0) {
                            const float yr = L.Y(c < static_cast<int>(bt->rearm.size()) ? bt->rearm[static_cast<size_t>(c)]
                                                                                        : cd.threshold + m_);
                            dl->AddRectFilled(ImVec2(lane_x, std::min(yt, yr)), ImVec2(lane_x + lane_w, std::max(yt, yr)),
                                              WithAlpha(rc, 0x14));
                            DashedHLine(dl, lane_x, lane_x + lane_w, std::floor(yr) + 0.5f,
                                        WithAlpha(rc, hot && g_drag == StripDrag::Margin ? 0xFF : 0x99));
                        }
                        dl->AddLine(ImVec2(lane_x, yt), ImVec2(lane_x + lane_w, yt), rc,
                                    hot && g_drag == StripDrag::Threshold ? 2.5f : 1.5f);
                        dl->PopClipRect();
                        dim_outside(L.y0, L.y1);
                        TrackEdge(dl, c0.x, lane_x, lane_x + lane_w, L.y0, L.y1, ui::kStroke);
                        dl->AddRectFilled(ImVec2(lane_x - ui::Dp(2.0f), yt - ui::Dp(4.0f)), ImVec2(lane_x + ui::Dp(6.0f), yt + ui::Dp(4.0f)), rc,
                                          ui::Dp(2.0f));

                        // The gutter (the track's header cell): the signal's name, its
                        // condition, its value now; shortened with "..." to the cell.
                        dl->PushClipRect(ImVec2(c0.x, L.y0), ImVec2(lane_x - ui::Dp(4.0f), L.y1), true);
                        const float gx = c0.x + ui::Dp(6.0f), gx1 = lane_x - ui::Dp(5.0f);
                        const std::string name = std::string(c ? "AND " : "IF ") +
                                                 SignalName(cd.signal, SignalBoneLabel(cd.signal)) +
                                                 ((sel_blk->landing == Landing::PeakOf && sel_blk->peak_condition == c)
                                                      ? (sel_blk->peak_max ? "  (peak)" : "  (low)")
                                                      : "");
                        bool cut = EllipsisText(dl, ImVec2(gx, L.y0 + ui::Dp(2.0f)), gx1, ui::kText, name);
                        std::string cond_text = std::string(cd.dir == Direction::Below ? "< " : "> ") +
                                                FormatDisplay(cd.signal, cd.threshold);
                        if (m_ > 0.0) cond_text += "  margin " + FormatDisplay(cd.signal, m_);
                        if (L.y1 - L.y0 > th * 2.0f + ui::Dp(4.0f)) {
                            if (EllipsisText(dl, ImVec2(gx, L.y0 + ui::Dp(3.0f) + th), gx1, rc, cond_text)) cut = true;
                        } else {
                            cut = true;  // the condition line has no room: the tooltip shows it
                        }
                        std::string tip = name + "\n" + cond_text;
                        if (now_in && L.y1 - L.y0 > th * 3.0f + ui::Dp(6.0f) && !curve.empty()) {
                            const double pos = clip_now * rate_hz;
                            const double v_now = InterpSample(curve, pos);
                            const size_t hi_ = static_cast<size_t>(std::min<double>(static_cast<double>(curve.size() - 1),
                                                                                    std::max(0.0, std::round(pos))));
                            const bool in_now = hi_ < hold.size() && hold[hi_];
                            const std::string now_text = "now " + FormatDisplay(cd.signal, v_now);
                            if (EllipsisText(dl, ImVec2(gx, L.y0 + ui::Dp(4.0f) + 2.0f * th), gx1, in_now ? ui::kText : ui::kFaint,
                                             now_text))
                                cut = true;
                            tip += "\n" + now_text;
                        }
                        if (cut) gutter_tips.push_back({L.y0, L.y1, tip});
                        dl->PopClipRect();
                    }
                } else if (sel_blk && sel_blk->enabled && g_auto_signals > 0 && IsAutoBlock(*sel_blk)) {
                    // ---- Story 10-8s: the selected auto block's signals (read-only) ----
                    // One lane per part it reads: its signal vs its sensitivity's threshold, shaded
                    // where the part is in contact. Not in `lanes`: no drag takes them.
                    std::vector<AutoLane> al;
                    std::string why;
                    TaggingAutoLanes(g_sel, &al, &why);
                    if (al.empty()) {
                        if (!why.empty()) {
                            const float wy1 = std::max(area1.y - g_vscroll, lanes_top + 3.0f * th);
                            CenterLines(dl, ImVec2(lane_x, lanes_top), ImVec2(area1.x, wy1), why.c_str(), ui::kFaint);
                            content_bottom = std::max(content_bottom, wy1 + g_vscroll);
                        }
                    } else {
                        const int na = static_cast<int>(al.size());
                        const float gap = kTrackGap;
                        const float lh = std::max(ui::Dp(28.0f), (area1.y - lanes_top_u - gap * static_cast<float>(na - 1)) / na);
                        content_bottom = lanes_top_u + static_cast<float>(na) * lh + gap * static_cast<float>(na - 1);
                        const ImU32 rc = RuleColor(*sel_blk);
                        const double item_rate = m.map.rate > 0.0 ? m.map.rate : 1.0;
                        double clip_now = 0.0;
                        const bool now_in = FirstPassClipTime(m.map, playhead, &clip_now);
                        for (int c = 0; c < na; ++c) {
                            const AutoLane& A = al[static_cast<size_t>(c)];
                            LaneGeom L;
                            L.y0 = lanes_top + static_cast<float>(c) * (lh + gap);
                            L.y1 = L.y0 + lh;
                            if (L.y1 - L.y0 < ui::Dp(12.0f)) break;
                            double vmax = A.threshold;
                            for (double v : A.curve)
                                if (std::isfinite(v)) vmax = std::max(vmax, v);
                            L.lo = 0.0;
                            L.hi = std::max(1e-6, std::min(vmax, A.threshold * 4.0)) * 1.05;
                            if (A.no_threshold) {
                                // Story 10-9a: a signed curve with no line (the hips' vertical
                                // speed): the range from the curve, 0 inside it.
                                double vmin = 0.0;
                                vmax = 0.0;
                                for (double v : A.curve)
                                    if (std::isfinite(v)) {
                                        vmin = std::min(vmin, v);
                                        vmax = std::max(vmax, v);
                                    }
                                const double pad = std::max(1e-6, (vmax - vmin) * 0.05);
                                L.lo = vmin - pad;
                                L.hi = vmax + pad;
                            }
                            const double rate_hz = A.rate_hz > 0.0 ? A.rate_hz : 240.0;
                            const std::vector<double>& curve = A.curve;
                            const int n = static_cast<int>(curve.size());
                            TrackFill(dl, c0.x, lane_x, lane_x + lane_w, L.y0, L.y1, ui::kBg);
                            dl->PushClipRect(ImVec2(lane_x, L.y0), ImVec2(lane_x + lane_w, L.y1), true);
                            for (const ClipPass& p : passes) {
                                const double pa = std::max(p.p0, win.v0), pb = std::min(p.p1, win.v1);
                                if (!(pb > pa) || n < 1) continue;
                                const int xa = static_cast<int>(std::floor(x_of(pa)));
                                const int xb = static_cast<int>(std::ceil(x_of(pb)));
                                float shade_from = -1.0f;
                                bool have_prev = false;
                                float prev_y = 0.0f;
                                for (int px = xa; px < xb; ++px) {
                                    const double ta = std::max(pa, StripTimeAt(win, lane_x, lane_w, static_cast<float>(px)));
                                    const double tb = std::min(pb, StripTimeAt(win, lane_x, lane_w, static_cast<float>(px + 1)));
                                    if (!(tb > ta)) continue;
                                    const double sa = SamplePosInPass(p, ta, item_rate, rate_hz);
                                    const double sb = SamplePosInPass(p, tb, item_rate, rate_hz);
                                    const double va = InterpSample(curve, sa), vb = InterpSample(curve, sb);
                                    double lo = std::min(va, vb), hi = std::max(va, vb);
                                    const int i_lo = std::max(0, static_cast<int>(std::ceil(sa)));
                                    const int i_hi = std::min(n - 1, static_cast<int>(std::floor(sb)));
                                    for (int i = i_lo; i <= i_hi; ++i) {
                                        lo = std::min(lo, curve[static_cast<size_t>(i)]);
                                        hi = std::max(hi, curve[static_cast<size_t>(i)]);
                                    }
                                    const int h_lo = std::max(0, std::min(n - 1, static_cast<int>(std::floor(sa))));
                                    const int h_hi = std::max(0, std::min(n - 1, static_cast<int>(std::ceil(sb))));
                                    bool any_contact = false;
                                    for (int i = h_lo; i <= h_hi; ++i)
                                        if (static_cast<size_t>(i) < A.contact.size() && A.contact[static_cast<size_t>(i)])
                                            any_contact = true;
                                    const float fx = static_cast<float>(px);
                                    if (any_contact && shade_from < 0.0f) shade_from = fx;
                                    if (!any_contact && shade_from >= 0.0f) {
                                        dl->AddRectFilled(ImVec2(shade_from, L.y0), ImVec2(fx, L.y1), WithAlpha(rc, 0x24));
                                        shade_from = -1.0f;
                                    }
                                    const bool hit = A.no_threshold || (A.above ? hi > A.threshold : lo < A.threshold);  // slides, pivots fire above
                                    const ImU32 ink = hit ? ui::kText : ui::kFaint;
                                    const float ya = L.Y(va), yb = L.Y(vb);
                                    if (have_prev) dl->AddLine(ImVec2(fx, prev_y), ImVec2(fx + 0.5f, ya), ink, 1.3f);
                                    dl->AddLine(ImVec2(fx + 0.5f, L.Y(hi)), ImVec2(fx + 0.5f, L.Y(lo) + 0.01f), ink, 1.3f);
                                    dl->AddLine(ImVec2(fx + 0.5f, ya), ImVec2(fx + 1.0f, yb), ink, 1.3f);
                                    prev_y = yb;
                                    have_prev = true;
                                }
                                if (shade_from >= 0.0f)
                                    dl->AddRectFilled(ImVec2(shade_from, L.y0), ImVec2(static_cast<float>(xb), L.y1),
                                                      WithAlpha(rc, 0x24));
                            }
                            if (A.no_threshold) {  // story 10-9a: the zero line, faint
                                const float y0l = L.Y(0.0);
                                dl->AddLine(ImVec2(lane_x, y0l), ImVec2(lane_x + lane_w, y0l), ui::kFaint, 1.0f);
                            } else {
                                const float yt = L.Y(A.threshold);
                                dl->AddLine(ImVec2(lane_x, yt), ImVec2(lane_x + lane_w, yt), rc, 1.5f);
                            }
                            dl->PopClipRect();
                            dim_outside(L.y0, L.y1);
                            TrackEdge(dl, c0.x, lane_x, lane_x + lane_w, L.y0, L.y1, ui::kStroke);

                            // The gutter: the part and signal, the threshold, its value now.
                            dl->PushClipRect(ImVec2(c0.x, L.y0), ImVec2(lane_x - ui::Dp(4.0f), L.y1), true);
                            const float gx = c0.x + ui::Dp(6.0f), gx1 = lane_x - ui::Dp(5.0f);
                            char buf[96];
                            std::snprintf(buf, sizeof(buf), "  %.2f %s", A.threshold, A.unit.c_str());
                            if (A.no_threshold) std::snprintf(buf, sizeof(buf), "  %s", A.unit.c_str());
                            const std::string head = A.label + buf;  // "Heel L  speed  0.32 leg/s"
                            EllipsisText(dl, ImVec2(gx, L.y0 + ui::Dp(2.0f)), gx1, ui::kText, head);
                            std::string tip = head + (A.no_threshold ? "\nThe faint line is 0 (up above it, down below)."
                                                                     : "\nThe line is the threshold this sensitivity gives.");
                            if (now_in && !curve.empty()) {
                                const double v_now = InterpSample(curve, clip_now * rate_hz);
                                std::snprintf(buf, sizeof(buf), "now %.2f %s", v_now, A.unit.c_str());
                                if (L.y1 - L.y0 > th * 2.0f + ui::Dp(4.0f))
                                    EllipsisText(dl, ImVec2(gx, L.y0 + ui::Dp(3.0f) + th), gx1,
                                                 (A.no_threshold || (A.above ? v_now > A.threshold : v_now < A.threshold)) ? ui::kText : ui::kFaint,
                                                 buf);
                                tip += std::string("\n") + buf;
                            }
                            if (!A.contact.empty() && !A.shade_note.empty())
                                tip += "\n" + A.shade_note;
                            else if (!A.contact.empty())
                                tip += A.above ? "\nShaded: the part is in contact. A slide is read where a part in contact\n"
                                                 "moves horizontally faster than the line (and slower than a swing)."
                                               : "\nShaded: the part is in contact. Contact is not a pure crossing of the\n"
                                                 "line (it weighs the evidence and a switch cost); the line is the\n"
                                                 "contact speed this sensitivity gives.";
                            gutter_tips.push_back({L.y0, L.y1, tip});
                            dl->PopClipRect();
                        }
                    }
                } else if (sel_blk && !sel_blk->enabled) {
                    const float oy1 = std::max(area1.y - g_vscroll, lanes_top + 3.0f * th);
                    CenterLines(dl, ImVec2(lane_x, lanes_top), ImVec2(area1.x, oy1),
                                "This rule is off: switch it on to see its signals.", ui::kFaint);
                    content_bottom = std::max(content_bottom, oy1 + g_vscroll);
                }

                // ---- Story 10-4 follow-up: the selected rule's events through its lanes ----
                // Each event draws a thin line in the rule's colour from its notify row down
                // through every condition lane to the strip's bottom, so the user sees where it
                // crosses each curve: suppressed faint, orphan dashed, the selected one brighter.
                // A dragged event's line follows the drop time (Esc: back where it was).
                if (sel_blk && !lanes.empty() && g_sel >= 0 && g_sel < nb) {
                    const ImU32 rc = RuleColor(*sel_blk);
                    const float ly0 = row_y[static_cast<size_t>(g_sel)] + row_h;
                    const float ly1 = area1.y;
                    const bool dragging = g_drag == StripDrag::Event && g_drag_moved && g_drag_ev.block == g_sel;
                    auto vline = [&](float x, ImU32 col, float thick, bool dashed) {
                        if (dashed) {
                            for (float y = ly0; y < ly1; y += ui::Dp(5.0f))
                                dl->AddLine(ImVec2(x, y), ImVec2(x, std::min(y + ui::Dp(2.5f), ly1)), col, thick);
                        } else {
                            dl->AddLine(ImVec2(x, ly0), ImVec2(x, ly1), col, thick);
                        }
                    };
                    dl->PushClipRect(ImVec2(lane_x, ly0), ImVec2(lane_x + lane_w, ly1), true);
                    for (const ShownEvent& e : m.events) {
                        if (e.block != g_sel) continue;
                        double pt = 0.0;
                        if (!FirstPassProjectTime(m.map, e.t, &pt) || pt < win.v0 || pt > win.v1) continue;
                        const bool is_sel = sel_ev && sel_ev->block == e.block && sel_ev->t == e.t && sel_ev->kind == e.kind;
                        const bool moving = dragging && e.kind == g_drag_ev.kind && e.t == g_drag_ev.t;
                        const float ex = std::floor(x_of(pt)) + 0.5f;
                        if (moving) {
                            vline(ex, WithAlpha(rc, 0x30), 1.0f, true);  // where it was
                        } else if (e.kind == ShownKind::Orphan) {
                            vline(ex, WithAlpha(rc, is_sel ? 0xC0 : 0x66), 1.0f, true);
                        } else if (e.kind == ShownKind::Suppressed) {
                            vline(ex, WithAlpha(DoubtfulEvent(e) ? ui::kWarn : rc, is_sel ? 0x99 : 0x38), 1.0f, false);
                        } else {
                            vline(ex, WithAlpha(DoubtfulEvent(e) ? ui::kWarn : rc, is_sel ? 0xF0 : 0x80), 1.0f, false);
                        }
                    }
                    if (dragging) {
                        double pt = 0.0;
                        if (FirstPassProjectTime(m.map, g_drag_ev_to, &pt) && pt >= win.v0 && pt <= win.v1)
                            vline(std::floor(x_of(pt)) + 0.5f, WithAlpha(rc, 0xF0), 1.0f, false);
                    }
                    dl->PopClipRect();
                }
                dl->PopClipRect();  // the room under the ruler
                // The content's height for the next frame's scroll (its bottom padded by a gap).
                g_vcontent_h = content_bottom + kTrackGap - rows_top;
                g_vscroll = std::min(g_vscroll, std::max(0.0f, g_vcontent_h - vis_h));
                // Only what shows under the ruler takes the mouse (a row scrolled under it does not).
                const bool in_rows = mouse.y >= rows_top && mouse.y <= area1.y;

                // ---- Mouse: the lines, the rows, the scrub ----
                auto line_at = [&](float mx, float my, int* cond, bool* margin) {
                    if (mx < lane_x || mx > lane_x + lane_w || !sel_blk || !in_rows) return false;
                    for (const LaneGeom& L : lanes) {
                        if (my < L.y0 || my > L.y1) continue;
                        const Condition& cd = sel_blk->conditions[static_cast<size_t>(L.cond)];
                        const float yt = L.Y(cd.threshold);
                        const double mg = std::max(0.0, cd.margin);
                        const float yr = L.Y(cd.dir == Direction::Below ? cd.threshold + mg : cd.threshold - mg);
                        if (std::fabs(my - yt) <= ui::Dp(5.0f)) {
                            *cond = L.cond;
                            *margin = false;
                            return true;
                        }
                        if (mg > 0.0 && std::fabs(my - yr) <= ui::Dp(5.0f)) {
                            *cond = L.cond;
                            *margin = true;
                            return true;
                        }
                    }
                    return false;
                };
                // Story 10-4: the notify row under the mouse (-1 = none) and its nearest event within 7 px.
                auto row_at = [&](float my) {
                    if (!in_rows) return -1;
                    for (int b = 0; b < nb; ++b) {
                        const float ry = row_y[static_cast<size_t>(b)];
                        if (my >= ry && my <= ry + row_h) return b;
                    }
                    return -1;
                };
                auto event_at = [&](float mx, float my) -> const ShownEvent* {
                    const int b = row_at(my);
                    // 10-8b fb-1: a skipped rule's events cannot be picked (nor edited).
                    if (b < 0 || RowSkipped(m, b) || mx < lane_x || mx > lane_x + lane_w) return nullptr;
                    const ShownEvent* best = nullptr;
                    float best_d = ui::Dp(7.0f);
                    for (const ShownEvent& e : m.events) {
                        double pt = 0.0;
                        if (e.block != b || !FirstPassProjectTime(m.map, e.t, &pt)) continue;
                        const float d = std::fabs(x_of(pt) - mx);
                        if (d <= best_d) {
                            best_d = d;
                            best = &e;
                        }
                    }
                    return best;
                };
                const bool events_ok = EventsEditable(m) && !m.previewing;
                if (area_pressed) {
                    g_drag = StripDrag::Scrub;
                    g_drag_moved = false;
                    int cond = -1;
                    bool margin = false;
                    const ShownEvent* hit = events_ok ? event_at(mouse.x, mouse.y) : nullptr;
                    if (hit) {
                        // An event: select it; a detection or a user event can be dragged.
                        SelectEvent(*hit);
                        g_drag = (hit->kind == ShownKind::Detected || hit->kind == ShownKind::User) ? StripDrag::Event
                                                                                                     : StripDrag::None;
                        g_drag_ev = *hit;
                        g_drag_ev_entry_t = EntryTime(*hit);
                        g_drag_ev_to = hit->t;
                        g_drag_press_x = mouse.x;
                    } else if (line_at(mouse.x, mouse.y, &cond, &margin)) {
                        g_drag = margin ? StripDrag::Margin : StripDrag::Threshold;
                        g_drag_block = g_sel;
                        g_drag_cond = cond;
                    } else {
                        ClearEventSelection();  // a click elsewhere: back to the rule
                        const int b = row_at(mouse.y);
                        if (b >= 0) {
                            g_sel = b;
                            ShowBlockTab(b);  // 10-10f: its tab
                            if (mouse.x < lane_x) g_drag = StripDrag::None;  // the row's label: select only
                        }
                    }
                }
                // Story 10-4: dragging an event (past 2 px) moves it; Esc cancels; release writes.
                if (area_active && g_drag == StripDrag::Event) {
                    if (!g_drag_moved && std::fabs(mouse.x - g_drag_press_x) > ui::Dp(2.0f)) g_drag_moved = true;
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        g_drag = StripDrag::None;  // inert until the release
                        g_drag_moved = false;
                    } else if (g_drag_moved) {
                        double to = 0.0;
                        if (ClipTimeForDrop(m.map, t_mouse, &to) && to != g_drag_ev_to) {
                            g_drag_ev_to = to;
                            // The animation follows the dragged event (the playhead goes to where it lands).
                            double pt = 0.0;
                            if (FirstPassProjectTime(m.map, to, &pt)) QueueVideoSeek(pt);
                        }
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    }
                }
                if (area_released && g_drag == StripDrag::Event) {
                    if (g_drag_moved && events_ok) MoveEvent(g_drag_ev, g_drag_ev_entry_t, g_drag_ev_to);
                    g_drag = StripDrag::None;
                    g_drag_moved = false;
                }
                // Right-click: suppress / restore / delete. Double-click on a row: a user event there.
                if (area_hovered && events_ok && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                    if (const ShownEvent* hit = event_at(mouse.x, mouse.y)) {
                        SelectEvent(*hit);
                        ToggleEvent(*hit);
                    }
                }
                if (area_hovered && events_ok && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && mouse.x >= lane_x &&
                    !event_at(mouse.x, mouse.y)) {
                    const int b = row_at(mouse.y);
                    double clip_t = 0.0;
                    if (b >= 0 && !RowSkipped(m, b) && FirstPassClipTime(m.map, t_mouse, &clip_t)) {
                        g_sel = b;
                        ShowBlockTab(b);  // 10-10f: its tab
                        AddUserEvent(b, clip_t);
                    }
                }
                if (area_active && (g_drag == StripDrag::Threshold || g_drag == StripDrag::Margin)) {
                    if (std::fabs(ImGui::GetIO().MouseDelta.y) > 0.0f) g_drag_moved = true;
                    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        Later([]() { TaggingCancelPreview(); });
                        g_drag = StripDrag::None;  // inert until the release
                    } else if (g_drag_moved) {
                        for (const LaneGeom& L : lanes) {
                            if (L.cond != g_drag_cond || g_drag_block != g_sel) continue;
                            ItemRules p = TaggingShownRules();
                            Condition* cd = CondAt(p, g_drag_block, g_drag_cond);
                            if (!cd) break;
                            const SignalUnit u = UnitOf(cd->signal);
                            const double k = std::pow(10.0, UnitDecimals(u));
                            const double v = FromDisplay(cd->signal,
                                                         std::round(ToDisplay(cd->signal, L.V(mouse.y)) * k) / k);
                            if (g_drag == StripDrag::Threshold) {
                                cd->threshold = v;
                            } else {
                                const double d = std::fabs(v - cd->threshold);
                                cd->margin = FromDisplay(cd->signal, std::round(ToDisplay(cd->signal, d) * k) / k);
                            }
                            Later([p]() { TaggingPreview(p); });
                            break;
                        }
                    }
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                }
                if (area_released && (g_drag == StripDrag::Threshold || g_drag == StripDrag::Margin)) {
                    if (g_drag_moved && GetTaggingModel().previewing) {
                        const Block* blk = (g_drag_block < nb) ? &rules.blocks[static_cast<size_t>(g_drag_block)] : nullptr;
                        const std::string desc = std::string(g_drag == StripDrag::Threshold ? "RAV: Set threshold" : "RAV: Set margin") +
                                                 (blk ? " (" + RuleTitle(*blk) + ")" : "");
                        Later([desc]() { TaggingCommitPreview(desc.c_str()); });
                    } else {
                        Later([]() { TaggingCancelPreview(); });
                    }
                    g_drag = StripDrag::None;
                }
                if (area_hovered && !area_active) {
                    int cond = -1;
                    bool margin = false;
                    if (const ShownEvent* hov = events_ok ? event_at(mouse.x, mouse.y) : nullptr) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        // Story 10-10a: a doubtful event says why first.
                        const std::string why = DoubtfulEvent(*hov) ? DoubtWhy(*hov) + "\n\n" : std::string();
                        ui::ItemTip("%sClick: select  " RAV_DOT "  Drag: make it yours at a new time\n"
                                    "Right-click / Del: suppress, restore or delete",
                                    why.c_str());
                    } else if (line_at(mouse.x, mouse.y, &cond, &margin)) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                    } else if (mouse.x < lane_x && in_rows) {
                        // 10-3 fb-2: a shortened header cell shows its full text.
                        for (const GutterTip& g : gutter_tips)
                            if (mouse.y >= g.y0 && mouse.y <= g.y1) {
                                ui::ItemTipText(g.text.c_str());
                                break;
                            }
                    } else {
                        // 13-45: the zoom / scroll gestures in force (view_nav.h).
                        const std::string nav = ViewNavTip();
                        ui::ItemTip("Click or drag to move the playhead\nDrag a threshold line (dashed: the re-arm "
                                    "level) to tune it\nDouble-click a rule's row: add an event there%s%s",
                                    nav.empty() ? "" : "\n", nav.c_str());
                    }
                }
            }

            // The playhead, over everything.
            if (playhead >= win.v0 && playhead <= win.v1) {
                const float px = x_of(playhead);
                dl->AddRectFilled(ImVec2(px - 1.0f, rows_top), ImVec2(px + 1.0f, area1.y), kPlayhead);
            }
            // Scrub: click / drag anywhere in the lanes (not on a line, not on a row's label).
            // The playhead stays on this item (its end is exclusive: just before it), so a click
            // beside the clip never switches the view to another item or to none.
            const double t_scrub = std::min(std::max(t_mouse, item_start), std::max(item_start, item_end - 1.0e-6));
            StripScrub(g_view, area_active && g_drag == StripDrag::Scrub && mouse.x >= lane_x, area_pressed, mouse.x,
                       t_scrub, &QueueVideoSeek);
        }
        if (!area_active && g_drag == StripDrag::Scrub) g_drag = StripDrag::None;
        if (!area_active && g_drag == StripDrag::Event) g_drag = StripDrag::None;  // the press was lost: nothing written
        if (!area_active && (g_drag == StripDrag::Threshold || g_drag == StripDrag::Margin)) {
            Later([]() { TaggingCancelPreview(); });  // the press was lost (the item went away): nothing written
            g_drag = StripDrag::None;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    RunLater();
}

namespace {

// ---- Panel: header -----------------------------------------------------------------------------

// ---- Panel: the preset field and its menu (story 10-3b) ---------------------------------------
// DM-XYZ-Pad's preset menu (lib/ui/preset_menu.lua) as an ImGui popup: search, Factory / User
// cascade, rows (click selects, double-click / Enter loads, right-click menu, F2 / Del / Esc),
// Save / Save as, the amber in-place confirm, the status line, the User folder with Copy, and
// Import / Export. Its logic is pure (preset_menu_model.h); disk actions run through Later and
// then read the files again. Only Load, Save / Save as, Update and Keep write the item (one undo
// point each); the files are never undo state.

PresetMenuState g_pm;
char g_pm_query[128] = {};
char g_pm_name[256] = {};
bool g_pm_focus_search = false;  // the search box takes the keyboard on the next frame
bool g_pm_focus_name = false;    // ...the name field
bool g_pm_search_active = false; // the search box had the keyboard last frame (Del edits its text)
bool g_pm_close = false;         // close the popup on the next frame (after a Load)
bool g_pm_arrowed = false;       // Up / Down this frame: the walked folder's submenu opens
int  g_pm_drawn_frame = -10;     // the last frame the field (and so the popup) was drawn
// The item a Save / Save as confirm or name field began on: confirmed on another item (the
// playhead moved meanwhile), nothing is saved.
MediaItem* g_pm_item = nullptr;

// Import / Export: the native pickers run a modal loop, so they run from the window procedure
// (TaggingRunPendingDialog), never inside the frame.
struct PendingDialog {
    enum class Kind { None, Import, Export, RolesImport, RolesExport };  // Roles*: story 10-3f
    Kind        kind = Kind::None;
    std::string id;
    std::string name;
    std::vector<std::string> bones;  // Roles*: the skeleton the Skeleton & roles window is open on
    std::vector<std::string> keys;   // RolesExport: the role keys the item's rules read
};
PendingDialog g_dialog;

// Story 10-3f -- the Skeleton & roles window's Import / Export (defined with the window).
void RolesRunDialog(HWND__* owner, const PendingDialog& d);

const FileDialogFilter kPresetFilter = {L"ReaAnimViewer preset (*.ravpreset)", L"*.ravpreset", L"ravpreset"};

void ResetPresetMenu()
{
    g_pm = PresetMenuState{};
    g_pm_query[0] = '\0';
    g_pm_name[0] = '\0';
    g_pm_focus_search = false;
    g_pm_focus_name = false;
    g_pm_search_active = false;
    g_pm_close = false;
    g_pm_item = nullptr;
}

constexpr char kItemChanged[] = "The item under the playhead changed. Nothing has been saved.";

// False (and the menu back to its list, saying so) when the item is no longer the one the
// Save / Save as began on.
bool PmSameItem()
{
    if (GetTaggingModel().item == g_pm_item) return true;
    g_pm.mode = PresetMenuMode::List;
    g_pm.confirm = PresetConfirm::None;
    g_pm.confirm_clash = false;
    g_pm.target_id.clear();
    g_pm.target_name.clear();
    g_pm.status = kItemChanged;
    return false;
}

const PresetInfo* PresetById(const std::string& id)
{
    for (const PresetInfo& p : CachedPresets())
        if (p.id == id) return &p;
    return nullptr;
}

// After a disk action: the list and the field read the files again.
void PresetFilesChanged()
{
    CachedPresets(/*refresh=*/true);
    TaggingPresetFilesChanged();
}

void PmStatus(const std::string& s)
{
    g_pm.status = s;
}

void PmStartNaming()
{
    g_pm_item = GetTaggingModel().item;
    g_pm.mode = PresetMenuMode::Naming;
    g_pm.target_id.clear();
    g_pm.target_name.clear();
    g_pm.status.clear();
    g_pm_name[0] = '\0';
    g_pm_focus_name = true;
}

void PmStartRenaming(const PresetInfo& p)
{
    if (p.factory) {
        PmStatus(kFactoryReadOnly);
        return;
    }
    g_pm.mode = PresetMenuMode::Renaming;
    g_pm.target_id = p.id;
    g_pm.target_name = p.name;
    g_pm.status.clear();
    std::snprintf(g_pm_name, sizeof(g_pm_name), "%s", p.name.c_str());
    g_pm_focus_name = true;
}

void PmConfirm(PresetConfirm kind, const std::string& id, const std::string& name, bool clash)
{
    if (kind == PresetConfirm::Overwrite && g_pm.mode != PresetMenuMode::Naming) g_pm_item = GetTaggingModel().item;
    g_pm.mode = PresetMenuMode::Confirm;
    g_pm.confirm = kind;
    g_pm.confirm_clash = clash;
    g_pm.target_id = id;
    g_pm.target_name = name;
    g_pm.status.clear();
}

void PmStartDelete(const PresetInfo& p)
{
    if (p.factory) {
        PmStatus(kFactoryReadOnly);
        return;
    }
    PmConfirm(PresetConfirm::Delete, p.id, p.name, false);
}

void PmCancel()
{
    g_pm.status = CancelStatus(g_pm.mode, g_pm.confirm);
    g_pm.mode = PresetMenuMode::List;
    g_pm.confirm = PresetConfirm::None;
    g_pm.confirm_clash = false;
    g_pm.target_id.clear();
    g_pm.target_name.clear();
}

void PmLoad(const std::string& id)
{
    Later([id]() { TaggingLoadPreset(id); });
    g_pm_close = true;
}

// Writes the item's rules to `id` (Save, or a Save as clash), then the item adopts it.
void PmOverwrite(const std::string& id, const std::string& name)
{
    Later([id, name]() {
        std::string saved, err;
        if (TaggingSavePreset(id, "", &saved, &err))
            PmStatus((saved.empty() ? name : saved) + " saved.");
        else
            PmStatus(err.empty() ? "The preset could not be saved." : err);
        PresetFilesChanged();
        g_pm.sel = id;
    });
}

void PmConfirmed()
{
    if (g_pm.confirm == PresetConfirm::Overwrite && !PmSameItem()) return;
    const PresetConfirm kind = g_pm.confirm;
    const std::string id = g_pm.target_id, name = g_pm.target_name;
    g_pm.mode = PresetMenuMode::List;
    g_pm.confirm = PresetConfirm::None;
    g_pm.confirm_clash = false;
    if (kind == PresetConfirm::Delete) {
        Later([id, name]() {
            std::string err;
            if (DeletePreset(RulesResourceRoot(), id, &err)) {
                PmStatus(name + " deleted.");
                if (g_pm.sel == id) g_pm.sel.clear();
            } else {
                PmStatus(err.empty() ? "The preset could not be deleted." : err);
            }
            PresetFilesChanged();
        });
    } else if (kind == PresetConfirm::Overwrite) {
        PmOverwrite(id, name);
    }
}

// Enter in the name field.
void PmSubmitName()
{
    const std::string name = TrimPresetName(g_pm_name);
    if (g_pm.mode == PresetMenuMode::Renaming) {
        const std::string id = g_pm.target_id, was = g_pm.target_name;
        g_pm.mode = PresetMenuMode::List;
        if (CheckRenameName(name) == NameCheck::Empty) {
            PmStatus(EmptyNameStatus(true));
            return;
        }
        Later([id, was, name]() {
            std::string err;
            if (RenamePreset(RulesResourceRoot(), id, name, &err))
                PmStatus(was + " renamed " + name + ".");
            else
                PmStatus(err.empty() ? "The preset could not be renamed." : err);
            PresetFilesChanged();
        });
        return;
    }
    // Save as.
    if (!PmSameItem()) return;
    PresetInfo clash;
    switch (CheckSaveAsName(CachedPresets(), name, &clash)) {
    case NameCheck::Empty:
        g_pm.mode = PresetMenuMode::List;
        PmStatus(EmptyNameStatus(false));
        return;
    case NameCheck::UserClash:
        PmConfirm(PresetConfirm::Overwrite, clash.id, clash.name, true);
        return;
    case NameCheck::Ok:
        break;
    }
    g_pm.mode = PresetMenuMode::List;
    Later([name]() {
        std::string saved, err;
        if (TaggingSavePreset("", name, &saved, &err)) {
            PmStatus((saved.empty() ? name : saved) + " saved to User.");
            g_pm.sel = GetTaggingModel().preset_id;
        } else {
            PmStatus(err.empty() ? "The preset could not be saved." : err);
        }
        PresetFilesChanged();
    });
}

void PmExport(const std::string& id, const std::string& name)
{
    g_dialog.kind = PendingDialog::Kind::Export;
    g_dialog.id = id;
    g_dialog.name = name;
    g_pm.status.clear();
}

void PmImport()
{
    g_dialog = PendingDialog{};
    g_dialog.kind = PendingDialog::Kind::Import;
    g_pm.status.clear();
}

// One preset row: the tick (the item's preset), the name, the padlock (Factory), the source tag
// while searching. Click selects, double-click loads, right-click opens its menu. `row_w` > 0
// fixes the width (a submenu sizes itself to its rows), else the row fills the window.
void PresetRow(const TaggingModel& m, const PresetInfo& p, bool with_source, float indent, float row_w = 0.0f)
{
    ImGui::PushID(p.id.c_str());
    const bool sel = g_pm.sel == p.id;
    const float rh = ImGui::GetFrameHeight();
    const ImVec2 r0 = ImGui::GetCursorScreenPos();
    const float rw = row_w > 0.0f ? row_w : ImGui::GetContentRegionAvail().x;
    // 13-14: a row on the menu's kRaised (hover kHover), `row_w` wide in a submenu (it sizes itself to it).
    if (ui::SelectRow("##prow", sel, ui::kRowHoverStrong, rh,
                      ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_NoAutoClosePopups, ui::kRadiusSm,
                      row_w)) {
        g_pm.sel = p.id;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) PmLoad(p.id);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = r0.y + (rh - ImGui::GetTextLineHeight()) * 0.5f;
    float x = r0.x + indent;
    if (m.has_preset && m.preset_id == p.id)
        DrawToolGlyphAt(dl, ImVec2(x + ui::Dp(5.0f), r0.y + rh * 0.5f), ui::Dp(4.0f), kToolCheck, ui::kAccent);
    x += ui::Dp(16.0f);
    const char* src = p.factory ? "Factory" : "User";
    const float src_w = with_source ? ImGui::CalcTextSize(src).x + ui::Dp(8.0f) : 0.0f;
    const float lock_w = p.factory ? ui::Dp(14.0f) : 0.0f;
    const float name_w =
        std::max(0.0f, std::min(ImGui::CalcTextSize(p.name.c_str()).x, r0.x + rw - src_w - lock_w - ui::Dp(6.0f) - x));
    EllipsisText(dl, ImVec2(x, ty), x + name_w, ui::kText, p.name);
    if (p.factory)
        DrawToolGlyphAt(dl, ImVec2(x + name_w + ui::Dp(9.0f), r0.y + rh * 0.5f + ui::Dp(1.0f)), ui::Dp(3.5f), kToolLockClosed,
                        ui::kMuted);
    if (with_source) dl->AddText(ImVec2(r0.x + rw - src_w + ui::Dp(2.0f), ty), ui::kFaint, src);
    if (ui::BeginMenuPopupContextItem("##pctx")) {
        g_pm.sel = p.id;
        if (ImGui::MenuItem("Load")) PmLoad(p.id);
        if (p.factory) {
            ui::MenuSeparator();
            ImGui::TextDisabled("%s", kFactoryReadOnly);
        }
        if (ui::MenuEntry("Rename...", "F2", false, !p.factory)) PmStartRenaming(p);
        if (ui::MenuEntry("Delete", "Del", false, !p.factory)) PmStartDelete(p);
        if (ImGui::MenuItem("Export...")) PmExport(p.id, p.name);
        ui::EndMenuPopup();
    }
    ImGui::PopID();
}

// A row's width in a cascade submenu (DM-XYZ-Pad's ROW_W), mockup px.
constexpr float kPresetRowW = 260.0f;

// One cascade entry, as DM-XYZ-Pad: "Factory (n) >" opens a submenu on hover with its rows (or
// the empty text), then the folder they come from. True while its submenu is open.
bool PresetCascadeMenu(const TaggingModel& m, const std::vector<PresetInfo>& presets, bool factory)
{
    const std::string label = CascadeLabel(factory, CountPresets(presets, factory)) + (factory ? "##pcf" : "##pcu");
    if (!ui::BeginSubMenu(label.c_str())) return false;
    const float row_w = ui::Dp(kPresetRowW);
    const std::vector<int> list = PresetMenuRows(presets, "", factory ? PresetCascade::Factory : PresetCascade::User);
    if (list.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + row_w);
        ImGui::TextDisabled("%s", EmptyCascadeText(factory));
        ImGui::PopTextWrapPos();
    }
    for (int i : list) PresetRow(m, presets[static_cast<size_t>(i)], /*with_source=*/false, ui::Dp(4.0f), row_w);
    ui::MenuSeparator();
    if (factory) {
        ImGui::TextDisabled("Built into ReaAnimViewer");
        ui::ItemTip("Factory presets ship with the extension and update with it (read-only)");
    } else {
        // The folder, shortened from the start (its end is what tells folders apart).
        const std::string dir = UserPresetDir(RulesResourceRoot());
        std::string shown = dir;
        while (shown.size() > 4 && ImGui::CalcTextSize(shown.c_str()).x > row_w) {
            shown.erase(0, 4);
            while (!shown.empty() && (static_cast<unsigned char>(shown[0]) & 0xC0) == 0x80) shown.erase(0, 1);
        }
        if (shown != dir) shown = "..." + shown;
        ImGui::TextDisabled("%s", shown.c_str());
        ui::ItemTipText(dir.c_str());
    }
    ImGui::EndMenu();
    return true;
}

// The keys, read before the widgets (a mode change takes effect on the next frame's widgets).
void PresetMenuKeys(const std::vector<std::string>& visible)
{
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    switch (g_pm.mode) {
    case PresetMenuMode::Confirm:
        if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) PmConfirmed();
        else if (pressed(ImGuiKey_Escape)) PmCancel();
        return;
    case PresetMenuMode::Naming:
    case PresetMenuMode::Renaming:
        if (pressed(ImGuiKey_Escape)) PmCancel();
        return;  // Enter: the name field's own
    case PresetMenuMode::List:
        break;
    }
    if (pressed(ImGuiKey_Escape)) {
        g_pm_close = true;
        return;
    }
    const bool down = ImGui::IsKeyPressed(ImGuiKey_DownArrow, true), up = ImGui::IsKeyPressed(ImGuiKey_UpArrow, true);
    if (down || up) {
        if (visible.empty()) return;
        g_pm.sel = StepPresetSelection(visible, g_pm.sel, down ? 1 : -1);
        g_pm_arrowed = true;
        return;
    }
    // Only a row the list shows (not one filtered out, or under a closed cascade).
    if (std::find(visible.begin(), visible.end(), g_pm.sel) == visible.end()) return;
    const PresetInfo* sel = PresetById(g_pm.sel);
    if (!sel) return;
    if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) PmLoad(sel->id);
    else if (pressed(ImGuiKey_F2)) PmStartRenaming(*sel);
    // Del edits the search text while there is some; an empty (even focused) search lets it delete.
    else if (pressed(ImGuiKey_Delete) && (!g_pm_search_active || g_pm_query[0] == '\0')) PmStartDelete(*sel);
}

void DrawPresetMenu(const TaggingModel& m)
{
    const std::vector<PresetInfo>& presets = CachedPresets();
    // 13-14: the panel popup's own padding (its width is fixed: the field's).
    const float inner_w = ImGui::GetContentRegionAvail().x;
    const bool busy = g_pm.mode == PresetMenuMode::Confirm;

    // The rows the keys walk (last frame's query and submenu): the search hits, else the open
    // submenu, else the selection's folder, else Factory (DM-XYZ-Pad).
    PresetCascade walk = g_pm.cascade;
    if (walk == PresetCascade::None) {
        const PresetInfo* s0 = g_pm.sel.empty() ? nullptr : PresetById(g_pm.sel);
        walk = (s0 && !s0->factory) ? PresetCascade::User : PresetCascade::Factory;
    }
    const std::vector<int> rows = PresetMenuRows(presets, g_pm_query, walk);
    std::vector<std::string> visible;
    for (int i : rows) visible.push_back(presets[static_cast<size_t>(i)].id);
    if (!g_pm.sel.empty() && !PresetById(g_pm.sel)) g_pm.sel.clear();  // deleted meanwhile
    PresetMenuKeys(visible);
    if (g_pm_close) return;

    // Search.
    ImGui::BeginDisabled(busy);
    if (g_pm_focus_search) {
        ImGui::SetKeyboardFocusHere();
        g_pm_focus_search = false;
    }
    const std::string ph = SearchPlaceholder(static_cast<int>(presets.size()));
    ui::TextField("##pq", ph.c_str(), g_pm_query, sizeof(g_pm_query), inner_w);
    g_pm_search_active = ImGui::IsItemActive();
    ImGui::Separator();

    // The list: the cascade, or one flat list while searching.
    if (g_pm_query[0] != '\0') {
        const std::vector<int> hits = PresetMenuRows(presets, g_pm_query, PresetCascade::None);
        if (hits.empty()) ImGui::TextDisabled("%s", kNoPresetMatches);
        for (int i : hits) PresetRow(m, presets[static_cast<size_t>(i)], /*with_source=*/true, ui::Dp(4.0f));
    } else {
        // Factory (n) > / User (n) >: submenus that open on hover.
        // Up / Down with no submenu open: open the walked folder's, so the selection shows.
        if (g_pm_arrowed && g_pm.cascade == PresetCascade::None) {
            const bool f = walk == PresetCascade::Factory;
            ImGui::OpenPopup((CascadeLabel(f, CountPresets(presets, f)) + (f ? "##pcf" : "##pcu")).c_str());
        }
        g_pm_arrowed = false;
        PresetCascade open = PresetCascade::None;
        if (PresetCascadeMenu(m, presets, /*factory=*/true)) open = PresetCascade::Factory;
        if (PresetCascadeMenu(m, presets, /*factory=*/false)) open = PresetCascade::User;
        g_pm.cascade = open;
    }
    ImGui::EndDisabled();
    ImGui::Separator();

    // The Save row, the name field, or the amber confirm.
    if (g_pm.mode == PresetMenuMode::Confirm) {
        ui::ConfirmBand band;
        ui::BeginConfirmBand(band, inner_w);
        ImGui::TextUnformatted(ConfirmQuestion(g_pm.confirm, g_pm.target_name).c_str());
        ui::ToneText(ConfirmDetail(g_pm.confirm, g_pm.confirm_clash), ui::kMuted, /*wrap=*/true);
        if (ui::SolidButton("Cancel##pccancel")) PmCancel();
        ImGui::SameLine();
        if (ui::ConfirmButton(ConfirmAction(g_pm.confirm))) PmConfirmed();
        ui::ToneText(ConfirmHint(g_pm.confirm), ui::kFaint);
        ui::EndConfirmBand(band);
    } else if (g_pm.mode == PresetMenuMode::Naming || g_pm.mode == PresetMenuMode::Renaming) {
        if (g_pm.mode == PresetMenuMode::Renaming) ui::ToneText("Rename " + g_pm.target_name, ui::kFaint);
        if (g_pm_focus_name) {
            ImGui::SetKeyboardFocusHere();
            g_pm_focus_name = false;
        }
        if (ui::TextField("##pname", "Preset name", g_pm_name, sizeof(g_pm_name), inner_w,
                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
            PmSubmitName();
    } else {
        const bool can_write = m.has_record && !m.rules.blocks.empty();
        const bool factory = m.has_preset && m.preset_factory;
        const std::string save_label =
            std::string("Save") + (m.has_preset && !factory ? " " + m.preset_name : std::string()) + "##psave";
        const float as_w = ui::ButtonWidth("+ Save as...##psaveas");
        const bool gone = m.has_preset && m.preset_gone;
        const bool unchanged = m.has_preset && !gone && m.preset_state == PresetState::UpToDate;
        ImGui::BeginDisabled(!can_write || factory || gone || unchanged);
        if (ui::SolidButton(save_label.c_str(), ImVec2(std::max(ui::Dp(40.0f), inner_w - as_w - ImGui::GetStyle().ItemSpacing.x), 0.0f))) {
            if (!m.has_preset) PmStatus(kNothingLoadedToSave);
            else PmConfirm(PresetConfirm::Overwrite, m.preset_id, m.preset_name, false);
        }
        ImGui::EndDisabled();
        if (m.has_preset && !factory && can_write) {
            if (gone)
                ui::ItemTip("%s: Save as writes it again", kPresetGoneTip);
            else if (unchanged)
                ui::ItemTip("No change to save: this item's rules are %s as it is", m.preset_name.c_str());
            else
                ui::ItemTip("Overwrite %s with this item's rules", m.preset_name.c_str());
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!can_write);
        if (ui::SolidButton("+ Save as...##psaveas")) PmStartNaming();
        ImGui::EndDisabled();
        if (factory) ui::ToneText(FactorySaveNote(m.preset_name), ui::kFaint, true, inner_w);
        if (!can_write) ui::ToneText("Nothing to save yet: add a rule (+ Rule) or load a preset.", ui::kFaint, true, inner_w);
    }

    // The status line (or the mode's hint).
    const std::string status = g_pm.status.empty() ? std::string(PresetMenuHint(g_pm.mode)) : g_pm.status;
    if (!status.empty()) ui::ToneText(status, ui::kMuted, true, inner_w);

    // The User folder, with Copy.
    ImGui::BeginDisabled(busy);
    {
        const std::string dir = UserPresetDir(RulesResourceRoot());
        const float fh = ImGui::GetFrameHeight();
        const ImVec2 r0 = ImGui::GetCursorScreenPos();
        const float path_w = std::max(ui::Dp(20.0f), inner_w - fh - ui::Dp(6.0f));
        ImGui::Dummy(ImVec2(path_w, fh));
        ui::ItemTipText((dir + "\nYour User presets").c_str());
        ImDrawList* dl = ImGui::GetWindowDrawList();
        EllipsisText(dl, ImVec2(r0.x, r0.y + (fh - ImGui::GetTextLineHeight()) * 0.5f), r0.x + path_w, ui::kFaint, dir);
        ImGui::SameLine();
        if (ui::IconOnlyButton("##pcopy", ToolIcon(kToolDuplicate), nullptr, fh)) {  // disabled while busy (above)
            ImGui::SetClipboardText(dir.c_str());
            PmStatus(kFolderCopied);
        }
        ui::ItemTip("Copy the folder path");
    }
    // Import / Export.
    if (ui::SolidButton("Import...##pimport")) PmImport();
    ui::ItemTip("Copies a .ravpreset file into your User folder");
    ImGui::SameLine();
    if (ui::SolidButton("Export...##pexport")) {
        const PresetInfo* p = !g_pm.sel.empty() ? PresetById(g_pm.sel) : nullptr;
        if (!p && m.has_preset && !m.preset_gone) p = PresetById(m.preset_id);
        if (p) PmExport(p->id, p->name);
        else PmStatus("Select a preset to export.");
    }
    ui::ItemTip("Writes the selected (or loaded) preset to a file you can send");
    ImGui::EndDisabled();
}

// The preset field: Preset: [padlock] Footsteps  edited / Legacy / kept v2, and its menu.
// Under it, the Legacy band (Update / Keep) when the preset on disk has another version.
void DrawPresetField(const TaggingModel& m)
{
    const float fh = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const char* name = m.has_preset ? m.preset_name.c_str() : "none";
    const bool legacy = m.has_preset && m.preset_state == PresetState::Legacy;
    const bool kept = ShowKeptTag(m.has_preset, m.preset_gone, m.kept_version, m.disk_version);
    std::string tag;
    if (legacy) {
        tag = "Legacy";
    } else if (m.has_preset) {
        if (m.preset_state == PresetState::Edited) tag = "edited";
        if (kept) tag += (tag.empty() ? "" : "  ") + KeptTag(m.preset_version);
    }
    // 13-14: the theme's select field (G-17): "Preset:", the padlock (Factory), the name, the tag.
    const ui::Icon lock = ToolIcon(kToolLockClosed);
    ui::SelectFieldOpts fo;
    fo.tag = tag.empty() ? nullptr : tag.c_str();
    fo.tag_tone = legacy ? ui::TagTone::Warn : ui::TagTone::Neutral;
    fo.open = g_pm.open;
    fo.width = w;
    fo.icon = (m.has_preset && m.preset_factory) ? &lock : nullptr;
    fo.value_col = m.preset_gone ? ui::kMuted : 0;
    if (ui::SelectField("##presetfield", "Preset:", name, fo)) {
        CachedPresets(/*refresh=*/true);  // the menu opens on the files as they are now
        ResetPresetMenu();
        g_pm.open = true;
        g_pm_focus_search = true;
        ImGui::OpenPopup("##tagpresets");
    }
    if (!g_pm.open) {
        if (m.preset_gone)
            ui::ItemTipText(kPresetGoneTip);
        else
            ui::ItemTipText(m.preset_factory ? "A factory preset (read-only). Click for the preset menu."
                                             : "Click for the preset menu: load, save, rename, import, export");
    }

    // The menu (13-14: the theme's panel popup, G-8).
    ImGui::SetNextWindowPos(ImVec2(p.x, p.y + ui::FieldH() + ui::Dp(2.0f)), ImGuiCond_Always);  // under the 24 px SelectField
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0.0f), ImVec2(w, ui::Dp(560.0f)));
    g_pm_drawn_frame = ImGui::GetFrameCount();
    if (ui::BeginPanelPopup("##tagpresets")) {
        if (!g_pm.open) {  // opened another way (never): start clean
            ResetPresetMenu();
            g_pm.open = true;
        }
        DrawPresetMenu(m);
        if (g_pm_close) {
            ImGui::CloseCurrentPopup();
            ResetPresetMenu();
        }
        ui::EndPanelPopup();
    } else if (g_pm.open) {
        ResetPresetMenu();  // closed (a click outside, Esc): a pending confirm or name counts as Cancel
    }

    // The Legacy band: "Legacy - v3 is installed  [Update] [Keep v2]" (the buttons wrap under
    // the text when the panel is narrow). 13-14: the theme's warn band (G-2).
    if (m.has_record && m.has_preset && !m.preset_gone && m.preset_state == PresetState::Legacy) {
        ImGui::Dummy(ImVec2(0.0f, 1.0f));
        const ImGuiStyle& st = ImGui::GetStyle();
        const std::string text = LegacyText(m.disk_version);
        const std::string keep = KeepLabel(m.preset_version) + "##lgkeep";
        const float keep_w = ui::ButtonWidth(keep.c_str());
        const float up_w = ui::ButtonWidth("Update##lgup");
        const float text_w = ImGui::CalcTextSize(text.c_str()).x;
        ui::ConfirmBand band;
        ui::BeginConfirmBand(band, w, /*warn=*/true);
        const float inner_r = ui::LineRight();
        const float inner_w = ImGui::GetContentRegionAvail().x;
        const bool one_line = text_w + ui::Dp(12.0f) + up_w + st.ItemSpacing.x + keep_w <= inner_w;
        ImGui::AlignTextToFramePadding();
        ui::ToneText(text, ui::kWarn);
        ui::ItemTip("This item uses v%d of %s. Update takes the installed version; Keep stays on v%d.",
                    m.preset_version, m.preset_name.c_str(), m.preset_version);
        const float bx = inner_r - keep_w - up_w - st.ItemSpacing.x;
        if (one_line) ImGui::SameLine();  // else under the text
        ImGui::SetCursorScreenPos(ImVec2(std::max(ImGui::GetCursorScreenPos().x, bx), ImGui::GetCursorScreenPos().y));
        if (ui::ConfirmButton("Update##lgup")) {
            Later([]() { TaggingUpdatePreset(); });  // the footer's last Commit line goes stale with the write
        }
        ImGui::SameLine();
        if (ui::SolidButton(keep.c_str())) Later([]() { TaggingKeepPreset(); });
        ui::EndConfirmBand(band);
    }
}

}  // namespace

bool TaggingPresetMenuOpen()
{
    // Only while it is drawn: the field goes when the item does (the popup is then gone too).
    if (!g_pm.open || !ImGui::GetCurrentContext()) return false;
    const int age = ImGui::GetFrameCount() - g_pm_drawn_frame;  // negative: another ImGui context since
    return age >= 0 && age <= 1;
}

bool TaggingHasPendingDialog()
{
    return g_dialog.kind != PendingDialog::Kind::None;
}

void TaggingRunPendingDialog(HWND__* owner)
{
    const PendingDialog d = g_dialog;  // taken first: the picker's modal loop runs frames
    g_dialog = PendingDialog{};
    const std::string root = RulesResourceRoot();
    if (d.kind == PendingDialog::Kind::Import) {
        std::string path;
        if (!PickOpenFile(owner, L"Import a preset", kPresetFilter, path)) return;  // cancelled
        std::string id, err;
        if (ImportPreset(root, path, &id, &err)) {
            PresetInfo info;
            const std::string name = FindPreset(root, id, &info) ? info.name : id;
            PmStatus(name + " imported.");
            g_pm.sel = id;
        } else {
            PmStatus(err.empty() ? "The file could not be imported." : err);
        }
        PresetFilesChanged();
    } else if (d.kind == PendingDialog::Kind::Export) {
        std::string path;
        if (!PickSaveFile(owner, L"Export a preset", kPresetFilter, ExportFileName(d.name), path)) return;
        std::string err;
        if (ExportPreset(root, d.id, path, &err))
            PmStatus(d.name + " exported.");
        else
            PmStatus(err.empty() ? "The preset could not be exported." : err);
    } else if (d.kind == PendingDialog::Kind::RolesImport || d.kind == PendingDialog::Kind::RolesExport) {
        RolesRunDialog(owner, d);
    }
}

namespace {

// ---- Story 10-3d: the Skeleton & roles window -------------------------------------------------
//
// Opened from Roles: one row per role, the bone that plays it, and where it comes from
// (auto = the guess, you = roles.txt, none). A choice is written at once to roles.txt (per
// skeleton, for every project: role_map_store.h), never to the project, so it is no REAPER
// undo point: the window keeps its own undo (Ctrl+Z, the undo button) while it is open.
//
// Story 10-3e: the rows are role keys: the built-in roles, then the user's own roles (created
// with + Role, renamed in place, deleted with an amber confirm), then the role keys the item's
// rules read that are in no list ("not in your roles", still mappable). Create, rename and
// delete are steps of the same undo. A caption heads each group of rows: the built-in roles'
// Legs, Arms and Body (RolesInListOrder), then "Your roles".

constexpr char  kRolesId[] = "##rolesdlg";
constexpr float kRolesW = 480.0f;  // "Right shoulder (upper arm)" fits the label column (45 %)

enum class RoleRowKind { Builtin, Custom, Foreign };
struct RoleRow {
    std::string key;
    RoleRowKind kind = RoleRowKind::Builtin;
    std::string name;        // the display name ("left heel", "sword tip", "tail end")
    const char* group = "";  // the caption of its group ("Legs", "Arms", "Body", "Your roles")
};

constexpr char kYourRoles[] = "Your roles";

enum class RoleUndoKind { Bone, Created, Renamed, Deleted, Imported };
struct RoleUndoStep {
    RoleUndoKind    kind = RoleUndoKind::Bone;
    std::string     key;
    StoredRoleEntry prev;       // Bone: the entry the change replaced, exactly as stored
    std::string     name;       // Renamed: the old name; Deleted: its name
    int             index = -1; // Deleted: its place in the list
    RoleMapSnapshot text;       // Imported: roles.txt as it was before the import
};

bool                                   g_roles_request = false;  // the Roles button asked for the window
bool                                   g_roles_open = false;
int                                    g_roles_drawn_frame = -10;
MediaItem*                             g_roles_item = nullptr;   // the item it was opened on
std::vector<std::string>               g_roles_names;            // ...its skeleton: the writes' key
std::vector<int>                       g_roles_depth;            // per bone: its depth (the menu's indent)
std::vector<std::string>               g_roles_read_keys;        // the row keys the entries below were read for
std::map<std::string, StoredRoleEntry> g_roles_entries;          // roles.txt's entries, read after each change
std::map<std::string, int>             g_roles_guess;            // the guess per key (the "Auto (...)" entry)
std::vector<RoleUndoStep>              g_roles_undo;
std::string                            g_roles_err;              // the last write's refusal
std::string                            g_roles_status;           // 10-3f: the last Import / Export result
char                                   g_roles_query[64] = {};
bool                                   g_roles_menu_appearing = false;  // a bone menu opened this frame
char                                   g_roles_new[64] = {};     // the + Role field
std::string                            g_roles_rename_key;       // the row renamed in place ("" = none)
char                                   g_roles_rename_buf[64] = {};
bool                                   g_roles_rename_focus = false;
std::string                            g_roles_confirm_key;      // the row whose delete is being confirmed
std::string                            g_roles_hovered_key;      // the custom row hovered last frame (F2)
std::string                            g_roles_last_custom;      // the custom row clicked last (F2)

// The rows: built-in (by group), the user's roles, then the keys the rules read that are in no list.
std::vector<RoleRow> RolesRows(const TaggingModel& m)
{
    std::vector<RoleRow> rows;
    for (Role r : RolesInListOrder())
        rows.push_back({RoleKey(r), RoleRowKind::Builtin, RoleName(r), RoleGroupName(RoleGroupOf(r))});
    if (m.roles_status == RoleMapStatus::Unreadable) return rows;  // no write can go through: built-in only
    for (const CustomRole& c : m.custom_roles) rows.push_back({c.key, RoleRowKind::Custom, c.name, kYourRoles});
    for (const std::string& k : m.rule_role_keys) {
        bool listed = false;
        for (const CustomRole& c : m.custom_roles) listed = listed || c.key == k;
        if (!listed) rows.push_back({k, RoleRowKind::Foreign, RoleNameFromKey(k), kYourRoles});
    }
    return rows;
}

std::vector<std::string> RowKeys(const std::vector<RoleRow>& rows)
{
    std::vector<std::string> keys;
    for (const RoleRow& r : rows) keys.push_back(r.key);
    return keys;
}

// The entries and guesses of these keys, as roles.txt is now.
void RolesReadEntries(const std::vector<std::string>& keys)
{
    const std::string                  root = RulesResourceRoot();
    const std::vector<StoredRoleEntry> e = GetStoredRoles(root, g_roles_names, keys);
    const RoleMapFile                  f = ReadRoleMapFile(root);
    g_roles_entries.clear();
    g_roles_guess.clear();
    for (size_t i = 0; i < keys.size(); ++i) {
        g_roles_entries[keys[i]] = i < e.size() ? e[i] : StoredRoleEntry{};
        g_roles_guess[keys[i]] = GuessRoleKey(f, g_roles_names, keys[i]);
    }
    g_roles_read_keys = keys;
}

// After a write: the model (bone column, rows, count, strip) first, then the entries of its rows.
void RolesRefresh()
{
    g_roles_status.clear();  // an Import / Export result sets it again after its refresh
    TaggingReread();
    if (g_roles_open) RolesReadEntries(RowKeys(RolesRows(GetTaggingModel())));
}

void RolesForget()
{
    g_roles_open = false;
    g_roles_item = nullptr;
    g_roles_names.clear();
    g_roles_depth.clear();
    g_roles_read_keys.clear();
    g_roles_entries.clear();
    g_roles_guess.clear();
    g_roles_undo.clear();  // the window's undo history goes with it
    g_roles_err.clear();
    g_roles_status.clear();
    g_roles_new[0] = '\0';
    g_roles_rename_key.clear();
    g_roles_confirm_key.clear();
    g_roles_hovered_key.clear();
    g_roles_last_custom.clear();
}

bool RolesSameSkeleton(const std::vector<std::string>& names)
{
    return g_roles_open && names == g_roles_names;
}

void RolesOpen(const TaggingModel& m)
{
    RolesForget();
    g_roles_item = m.item;
    g_roles_names = m.bone_names;
    const int n = static_cast<int>(m.bone_names.size());
    g_roles_depth.assign(static_cast<size_t>(n), 0);
    for (int i = 0; i < n && i < static_cast<int>(m.bone_parents.size()); ++i) {
        int d = 0;
        for (int p = m.bone_parents[static_cast<size_t>(i)]; p >= 0 && p < n && d < n; ++d)
            p = p < static_cast<int>(m.bone_parents.size()) ? m.bone_parents[static_cast<size_t>(p)] : -1;
        g_roles_depth[static_cast<size_t>(i)] = d;
    }
    g_roles_open = true;
    RolesReadEntries(RowKeys(RolesRows(m)));
    Later([]() { RolesRefresh(); });  // the bone column and the count follow roles.txt as it is now
    g_roles_drawn_frame = ImGui::GetFrameCount();
    ImGui::OpenPopup(kRolesId);
}

void RolesFailed(const std::string& err, const char* fallback)
{
    g_roles_err = err.empty() ? std::string(fallback) : err;
    g_roles_status.clear();
}

// One role change, written after the frame (ApplyRoleChange). The entry it replaced goes on the
// window's undo stack when the entry changed; a refusal shows in red.
void RolesChange(const std::string& key, RoleChangeKind kind, const std::string& bone)
{
    const std::vector<std::string> names = g_roles_names;
    Later([key, kind, bone, names]() {
        StoredRoleEntry prev;
        bool            changed = false;
        std::string     err;
        const bool ok = ApplyRoleChange(RulesResourceRoot(), names, key, kind, bone, &prev, &changed, &err);
        if (RolesSameSkeleton(names)) {
            if (ok) {
                if (changed) g_roles_undo.push_back({RoleUndoKind::Bone, key, prev, "", -1, RoleMapSnapshot{}});
                g_roles_err.clear();
            } else {
                RolesFailed(err, "The role mapping could not be saved.");
            }
        }
        RolesRefresh();  // the strip, Roles and the footer follow at once
    });
}

// The Up axis of the skeleton (up_axis.h), written after the frame to roles.txt; its parses are
// dropped, so the viewer and this view load the rig again (upright, re-framed, re-detected).
void RolesSetUpAxis(UpAxisChoice choice)
{
    const std::vector<std::string> names = g_roles_names;
    Later([choice, names]() {
        std::string err;
        const bool  ok = SetUpAxis(RulesResourceRoot(), names, choice, &err);
        if (ok) EvictCpuAssetsOfSkeleton(SkeletonKey(names));
        if (RolesSameSkeleton(names)) {
            if (ok) g_roles_err.clear();
            else RolesFailed(err, "The Up axis could not be saved.");
        }
        RolesRefresh();
    });
}

// The Up axis row: Auto (showing what it found), Y-up, Z-up.
void RolesUpAxisRow(const TaggingModel& m, bool writable, float label_w)
{
    const std::string auto_label =
        m.up_guess == UpAxisGuess::NoRoles
            ? std::string("Auto (no head / feet found)")
            : std::string("Auto (") + UpAxisRotationLabel(ResolveUpAxis(UpAxisChoice::Auto, m.up_guess)) + ")";
    const char* preview = m.up_choice == UpAxisChoice::Y   ? "Y-up"
                          : m.up_choice == UpAxisChoice::Z ? "Z-up"
                                                           : auto_label.c_str();
    const float x0 = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ui::kMuted));
    ImGui::TextUnformatted("Up axis");
    ImGui::PopStyleColor();
    ImGui::SameLine(x0 + label_w);
    ImGui::BeginDisabled(!writable || !m.file_loaded);
    if (ui::BeginComboStyled("##upaxis", preview, ui::Dp(140.0f))) {
        struct Opt { UpAxisChoice c; const char* label; };
        const Opt opts[] = {{UpAxisChoice::Auto, auto_label.c_str()}, {UpAxisChoice::Y, "Y-up"}, {UpAxisChoice::Z, "Z-up"}};
        for (const Opt& o : opts)
            if (ImGui::Selectable(o.label, m.up_choice == o.c) && m.up_choice != o.c) RolesSetUpAxis(o.c);
        ui::EndComboStyled();
    }
    ImGui::EndDisabled();
}

// Story 10-3e -- + Role: a new role from the typed name.
void RolesCreate(const std::string& name)
{
    const std::vector<std::string> names = g_roles_names;
    Later([name, names]() {
        std::string key, err;
        const bool  ok = AddCustomRole(RulesResourceRoot(), name, &key, &err);
        if (RolesSameSkeleton(names)) {
            if (ok) {
                g_roles_undo.push_back({RoleUndoKind::Created, key, StoredRoleEntry{}, "", -1, RoleMapSnapshot{}});
                g_roles_err.clear();
                g_roles_new[0] = '\0';
                g_roles_last_custom = key;
            } else {
                RolesFailed(err, "The role could not be saved.");
            }
        }
        RolesRefresh();
    });
}

void RolesRename(const std::string& key, const std::string& name)
{
    const std::vector<std::string> names = g_roles_names;
    Later([key, name, names]() {
        std::string old_name, err;
        const bool  ok = RenameCustomRole(RulesResourceRoot(), key, name, &old_name, &err);
        if (RolesSameSkeleton(names)) {
            if (ok) {
                // A rename to the same name writes nothing: no undo step.
                bool same = false;
                for (const CustomRole& c : GetCustomRoles(RulesResourceRoot()))
                    if (c.key == key) same = c.name == old_name;
                if (!same)
                    g_roles_undo.push_back({RoleUndoKind::Renamed, key, StoredRoleEntry{}, old_name, -1, RoleMapSnapshot{}});
                g_roles_err.clear();
            } else {
                RolesFailed(err, "The role could not be renamed.");
            }
        }
        RolesRefresh();
    });
}

void RolesDelete(const std::string& key)
{
    const std::vector<std::string> names = g_roles_names;
    Later([key, names]() {
        std::string name, err;
        int         index = -1;
        const bool  ok = DeleteCustomRole(RulesResourceRoot(), key, &name, &index, &err);
        if (RolesSameSkeleton(names)) {
            if (ok) {
                if (index >= 0)
                    g_roles_undo.push_back({RoleUndoKind::Deleted, key, StoredRoleEntry{}, name, index, RoleMapSnapshot{}});
                g_roles_err.clear();
                if (g_roles_last_custom == key) g_roles_last_custom.clear();
            } else {
                RolesFailed(err, "The role could not be deleted.");
            }
        }
        RolesRefresh();
    });
}

// The window's undo: the last step put back (an entry as it was stored, a role's name, a
// deleted role, a created one removed). Refused: the step stays.
void RolesUndo()
{
    if (g_roles_undo.empty()) return;
    const std::vector<std::string> names = g_roles_names;
    Later([names]() {
        if (!RolesSameSkeleton(names) || g_roles_undo.empty()) return;
        const RoleUndoStep s = g_roles_undo.back();
        const std::string  root = RulesResourceRoot();
        std::string        err;
        bool               ok = false;
        switch (s.kind) {
        case RoleUndoKind::Bone: ok = RestoreRole(root, names, s.key, s.prev, &err); break;
        case RoleUndoKind::Created: ok = DeleteCustomRole(root, s.key, nullptr, nullptr, &err); break;
        case RoleUndoKind::Renamed: ok = RestoreCustomRole(root, s.key, s.name, -1, &err); break;
        case RoleUndoKind::Deleted: ok = RestoreCustomRole(root, s.key, s.name, s.index, &err); break;
        case RoleUndoKind::Imported: ok = RestoreRoleMapText(root, s.text, &err); break;
        }
        if (ok) {
            g_roles_undo.pop_back();
            g_roles_err.clear();
        } else {
            RolesFailed(err, "The role mapping could not be saved.");
        }
        RolesRefresh();
    });
}

// ---- Story 10-3f: Import / Export of the role config (a .csv file) ----------------------------
//
// The pickers run from the window procedure (TaggingRunPendingDialog), never inside the frame.
// Export writes every role and this skeleton's choices; Import merges a file into roles.txt as
// one step of the window's undo (roles.txt put back byte-identical).

const FileDialogFilter kRolesCsvFilter = {L"CSV (*.csv)", L"*.csv", L"csv"};
// The proposed name: RAV knows no rig name (a skeleton is its bone list), so the user types it
// after the prefix (Antho, 2026-10-06); the picker adds .csv.
constexpr char         kRolesExportName[] = "RAV_Roles_";
constexpr char         kPrefRolesCsvSemicolon[] = "roles_csv_semicolon";  // the last export's separator

void RolesRequestDialog(PendingDialog::Kind kind, const TaggingModel& m)
{
    g_dialog = PendingDialog{};
    g_dialog.kind = kind;
    g_dialog.bones = g_roles_names;
    g_dialog.keys = m.rule_role_keys;
    g_roles_status.clear();
}

void RolesRunDialog(HWND__* owner, const PendingDialog& d)
{
    if (!RolesSameSkeleton(d.bones)) return;  // the window closed (or moved to another rig) meanwhile
    const std::string root = RulesResourceRoot();
    std::string       path, err;
    if (d.kind == PendingDialog::Kind::RolesExport) {
        const FileDialogFilter filters[] = {
            {L"CSV, comma separated (*.csv)", L"*.csv", L"csv"},
            {L"CSV, semicolon separated (Excel in French and other regions) (*.csv)", L"*.csv", L"csv"},
        };
        int type = LoadPrefBool(kPrefRolesCsvSemicolon, false) ? 1 : 0;
        if (!PickSaveFile(owner, L"Export roles", filters, 2, &type, kRolesExportName, path)) return;  // cancelled
        SavePrefBool(kPrefRolesCsvSemicolon, type == 1);
        const bool ok = ExportRoleConfig(root, d.bones, d.keys, type == 1 ? ';' : ',', path, &err);
        if (!RolesSameSkeleton(d.bones)) return;
        if (ok) {
            g_roles_err.clear();
            std::string file = path;
            const size_t slash = file.find_last_of("\\/");
            if (slash != std::string::npos) file.erase(0, slash + 1);
            g_roles_status = "Roles exported to " + file + ".";
        } else {
            RolesFailed(err, "The roles could not be exported.");
        }
        return;
    }
    if (!PickOpenFile(owner, L"Import roles", kRolesCsvFilter, path)) return;  // cancelled
    if (!RolesSameSkeleton(d.bones)) return;
    RoleImportReport rep;
    RoleMapSnapshot  prev;
    const bool       ok = ImportRoleConfig(root, d.bones, path, &rep, &prev, &err);
    if (ok && rep.changed()) g_roles_undo.push_back({RoleUndoKind::Imported, "", StoredRoleEntry{}, "", -1, prev});
    if (ok) g_roles_err.clear();
    RolesRefresh();  // the strip, Roles and the footer follow at once
    if (!RolesSameSkeleton(d.bones)) return;
    if (ok)
        g_roles_status = RoleImportSummary(rep);
    else
        RolesFailed(err, "The file could not be imported.");
}

void RolesStartRename(const std::string& key, const std::string& name)
{
    g_roles_confirm_key.clear();
    g_roles_rename_key = key;
    std::snprintf(g_roles_rename_buf, sizeof(g_roles_rename_buf), "%s", name.c_str());
    g_roles_rename_focus = true;
    g_roles_last_custom = key;
}

bool ContainsNoCase(const std::string& hay, const char* needle)
{
    const size_t n = std::strlen(needle);
    if (n == 0) return true;
    auto low = [](char ch) { return static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); };
    for (size_t i = 0; i + n <= hay.size(); ++i) {
        size_t k = 0;
        while (k < n && low(hay[i + k]) == low(needle[k])) ++k;
        if (k == n) return true;
    }
    return false;
}

// A row's menu: Auto (the guess), no bone, then the bones (searchable, indented by depth).
void RolesMenu(const std::string& key, const StoredRoleEntry& e)
{
    if (ImGui::IsWindowAppearing()) {
        g_roles_query[0] = '\0';
        g_roles_menu_appearing = true;
    }
    const auto        git = g_roles_guess.find(key);
    const int         guess = git != g_roles_guess.end() ? git->second : -1;
    const std::string auto_label =
        std::string("Auto (") +
        ((guess >= 0 && guess < static_cast<int>(g_roles_names.size())) ? g_roles_names[static_cast<size_t>(guess)]
                                                                        : std::string("no guess")) +
        ")";
    const bool builtin = RoleFromKey(key, nullptr);
    if (ImGui::Selectable(auto_label.c_str(), !e.stored) && e.stored) RolesChange(key, RoleChangeKind::Auto, "");
    ui::ItemTipText(builtin ? "Back to RAV's guess from the bone names"
                            : "Back to RAV's guess: a bone named like the one you picked for this role on "
                              "another skeleton");
    const bool is_none = e.stored && e.bone.empty();
    if (ImGui::Selectable("\xE2\x80\x94 none \xE2\x80\x94", is_none) && !is_none) RolesChange(key, RoleChangeKind::None, "");
    ui::ItemTip("No bone plays this role");
    ui::MenuSeparator();
    if (g_roles_menu_appearing) ImGui::SetKeyboardFocusHere();
    ui::TextField("##rq", "Search bones", g_roles_query, sizeof(g_roles_query), ImGui::GetContentRegionAvail().x);
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    const float list_h =
        std::min(ui::Dp(300.0f), lh * static_cast<float>(std::max<size_t>(1, g_roles_names.size())) + ui::Dp(8.0f));
    if (ImGui::BeginChild("##rbones", ImVec2(0.0f, list_h), ImGuiChildFlags_None)) {
        const bool searching = g_roles_query[0] != '\0';
        int shown = 0;
        for (size_t i = 0; i < g_roles_names.size(); ++i) {
            const std::string& nm = g_roles_names[i];
            if (searching && !ContainsNoCase(nm, g_roles_query)) continue;
            ++shown;
            ImGui::PushID(static_cast<int>(i));
            if (!searching && i < g_roles_depth.size())
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ui::Dp(10.0f) * static_cast<float>(std::min(g_roles_depth[i], 20)));
            // The store also matches a stored bone by its normalized name (another namespace).
            const bool sel = e.stored && !e.bone.empty() &&
                             (nm == e.bone || NormalizeBoneName(nm) == NormalizeBoneName(e.bone));
            if (ImGui::Selectable(nm.c_str(), sel)) {
                if (!sel) RolesChange(key, RoleChangeKind::Bone, nm);
                ImGui::CloseCurrentPopup();  // the list is a child: Selectable alone keeps the menu open
            }
            if (sel && g_roles_menu_appearing) ImGui::SetScrollHereY(0.5f);
            ImGui::PopID();
        }
        if (shown == 0) ImGui::TextDisabled("No bone matches");
    }
    ImGui::EndChild();
    g_roles_menu_appearing = false;
}

// The role's name as a row label: "Left heel", "Sword tip".
std::string RoleRowLabel(const std::string& name)
{
    std::string s = name;
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

// The amber in-place confirm of a role's delete (the preset menu's pattern).
void RolesDeleteConfirm(const RoleRow& row, bool used, float inner_w)
{
    ui::ConfirmBand band;
    ui::BeginConfirmBand(band, inner_w);
    ImGui::TextUnformatted(("Delete the role \"" + row.name + "\"?").c_str());
    ui::ToneText(std::string(used ? "These rules use it. " : "") + "Rules and presets keep it; its bones stay remembered.",
                 ui::kMuted, /*wrap=*/true);
    if (ui::SolidButton("Cancel##rdcancel")) g_roles_confirm_key.clear();
    ImGui::SameLine();
    if (ui::ConfirmButton("Delete##rdok")) {
        RolesDelete(row.key);
        g_roles_confirm_key.clear();
    }
    ui::EndConfirmBand(band);
}

void RolesWindow(const TaggingModel& m)
{
    if (g_roles_request) {
        g_roles_request = false;
        if (m.item && m.file_loaded && !m.bone_names.empty()) RolesOpen(m);
    }
    if (!g_roles_open) return;
    const int frame = ImGui::GetFrameCount();
    const int age = frame - g_roles_drawn_frame;
    // The item (or its skeleton) changed, or the window was not drawn (another view): it closes.
    bool close = age < 0 || age > 1 || m.item != g_roles_item || m.bone_names != g_roles_names;

    // The rows as the model has them now; their entries are read again when the set changed
    // (a role created, deleted, or read by the rules).
    const std::vector<RoleRow> rows = RolesRows(m);
    if (!close && RowKeys(rows) != g_roles_read_keys) RolesReadEntries(RowKeys(rows));
    if (!g_roles_rename_key.empty() || !g_roles_confirm_key.empty()) {
        bool rename_ok = g_roles_rename_key.empty(), confirm_ok = g_roles_confirm_key.empty();
        for (const RoleRow& r : rows) {
            if (r.kind != RoleRowKind::Custom) continue;
            rename_ok = rename_ok || r.key == g_roles_rename_key;
            confirm_ok = confirm_ok || r.key == g_roles_confirm_key;
        }
        if (!rename_ok) g_roles_rename_key.clear();
        if (!confirm_ok) g_roles_confirm_key.clear();
    }

    // 13-14: the theme's modal card (G-7): centred, its height capped to the viewport (a short docked
    // panel: the body scrolls instead of running off-screen).
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float width = std::max(ui::Dp(260.0f), std::min(ui::Dp(kRolesW), vp->Size.x - ui::Dp(32.0f)));
    if (ui::BeginModalCard(kRolesId, 0, width)) {
        g_roles_drawn_frame = frame;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fh = ImGui::GetFrameHeight();
        const bool  writable = m.roles_status != RoleMapStatus::Unreadable;
        // Esc cancels a rename or a delete confirm, else closes; Ctrl+Z undoes the last step;
        // F2 renames the hovered (else the last clicked) custom role (the viewer routes every key
        // here while the window is open: TaggingRolesWindowOpen). A bone menu open has them first.
        if (!close && ImGui::IsWindowFocused()) {
            const ImGuiIO& io = ImGui::GetIO();
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                if (!g_roles_rename_key.empty()) g_roles_rename_key.clear();
                else if (!g_roles_confirm_key.empty()) g_roles_confirm_key.clear();
                else if (!io.WantTextInput) close = true;  // in the + Role field, Esc only leaves it
            } else if (ImGui::IsKeyPressed(ImGuiKey_Z, false) && io.KeyCtrl && !io.KeyShift && !io.KeyAlt &&
                       !io.WantTextInput) {
                RolesUndo();
            } else if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && !io.WantTextInput && writable) {
                const std::string& target = !g_roles_hovered_key.empty() ? g_roles_hovered_key : g_roles_last_custom;
                for (const RoleRow& r : rows)
                    if (r.kind == RoleRowKind::Custom && r.key == target) RolesStartRename(r.key, r.name);
            }
        }
        g_roles_hovered_key.clear();

        // Title: the name, found / not found (every row), undo, close.
        int not_found = 0;
        for (const RoleRow& r : rows) {
            Role role;
            int  b = -1;
            if (RoleFromKey(r.key, &role)) {
                const size_t i = static_cast<size_t>(role);
                b = i < m.role_to_bone.size() ? m.role_to_bone[i] : -1;
            } else {
                const auto it = m.custom_role_to_bone.find(r.key);
                b = it != m.custom_role_to_bone.end() ? it->second : -1;
            }
            if (b < 0 || b >= static_cast<int>(m.bone_names.size())) ++not_found;
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Skeleton & roles");
        ImGui::SameLine(0.0f, ui::Dp(8.0f));
        char count[32];
        if (not_found > 0) {
            std::snprintf(count, sizeof(count), "%d not found", not_found);
            ui::Tag(count, ui::TagTone::Bad);
        } else {
            ui::Tag("all found");
        }
        // The explanation sits behind "?" (the window stays short; the README has the rest).
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ui::Dp(18.0f) - 2.0f * fh - ui::Dp(8.0f) - ui::Dp(8.0f));
        ui::HelpMark("##rhelp");
        if (ui::BeginItemTip()) {
            ImGui::TextUnformatted("Presets speak in roles (heel, toe, knee\xE2\x80\xA6). RAV guesses the bones from "
                                   "their names and remembers your choice for every item with this skeleton.");
            ImGui::TextUnformatted("+ Role adds your own roles, for every project. Right-click or F2 renames one.");
            ImGui::TextUnformatted("Role changes are saved at once. Ctrl+Z here undoes them while this window is open.");
            ImGui::TextUnformatted("Export... writes your roles and this skeleton's bones to a .csv file (a spreadsheet "
                                   "or a text editor opens it); Import... reads one into your roles for this skeleton.");
            ui::EndItemTip();
        }
        ImGui::SameLine(0.0f, ui::Dp(4.0f));
        ImGui::BeginDisabled(g_roles_undo.empty());
        if (ui::IconOnlyButton("##rundo", ToolIcon(kToolUndo), nullptr, fh)) RolesUndo();
        ImGui::EndDisabled();
        ui::ItemTip("Undo the last change (Ctrl+Z)");
        ImGui::SameLine(0.0f, ui::Dp(4.0f));
        if (ui::IconOnlyButton("##rclose", ToolIcon(kToolCross), "Close (Esc)", fh)) close = true;

        char sub[64];
        std::snprintf(sub, sizeof(sub), "Skeleton: %d bones", static_cast<int>(g_roles_names.size()));
        ui::SubText(sub);
        ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));

        // One row per role: the role, its bone menu, where the bone comes from, ✕ (custom roles).
        const float inner_w = ImGui::GetContentRegionAvail().x;
        float label_w = 0.0f;
        for (const RoleRow& r : rows) {
            std::string l = RoleRowLabel(r.name);
            if (r.kind == RoleRowKind::Foreign) l += kNotInRoles;
            label_w = std::max(label_w, ImGui::CalcTextSize(l.c_str()).x);
        }
        label_w = std::min(label_w + ui::Dp(12.0f), std::max(ui::Dp(80.0f), inner_w * 0.45f));

        // The skeleton's Up axis (per skeleton, in roles.txt like the roles).
        RolesUpAxisRow(m, writable, label_w);
        ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
        const float src_w = ImGui::CalcTextSize("auto").x + ui::Dp(10.0f);
        const float x_w = fh;  // the ✕ column (empty on built-in and foreign rows)
        const char* group = nullptr;
        for (const RoleRow& row : rows) {
            if (!group || std::strcmp(group, row.group) != 0) {
                if (group) ImGui::Dummy(ImVec2(0.0f, 1.0f));
                group = row.group;
                ui::GroupCaption(group);
            }
            ImGui::PushID(row.key.c_str());
            Role      role;
            const bool builtin = RoleFromKey(row.key, &role);
            int        bone = -1;
            if (builtin) {
                const size_t i = static_cast<size_t>(role);
                bone = i < m.role_to_bone.size() ? m.role_to_bone[i] : -1;
            } else {
                const auto it = m.custom_role_to_bone.find(row.key);
                bone = it != m.custom_role_to_bone.end() ? it->second : -1;
            }
            const bool has_bone = bone >= 0 && bone < static_cast<int>(m.bone_names.size());
            const auto eit = g_roles_entries.find(row.key);
            const StoredRoleEntry e = eit != g_roles_entries.end() ? eit->second : StoredRoleEntry{};
            // A stored bone this rig lacks is still the user's choice ("you"), shown as not found.
            const char* src = has_bone ? (e.stored ? "you" : "auto") : (e.stored && !e.bone.empty() ? "you" : "none");
            const ImU32 src_col = !has_bone ? kBad : e.stored ? ui::kAccent : ui::kMuted;
            const std::string preview = has_bone ? m.bone_names[static_cast<size_t>(bone)]
                                        : (e.stored && e.bone.empty()) ? std::string("\xE2\x80\x94 none \xE2\x80\x94")
                                                                       : std::string("\xE2\x80\x94 not found \xE2\x80\x94");
            const bool renaming = row.kind == RoleRowKind::Custom && row.key == g_roles_rename_key;
            const float x0 = ImGui::GetCursorPosX();
            if (renaming) {
                // In place: Enter applies, Esc (or a click elsewhere) cancels.
                if (g_roles_rename_focus) {
                    ImGui::SetKeyboardFocusHere();
                    g_roles_rename_focus = false;
                }
                const bool enter = ui::RenameField("##rename", g_roles_rename_buf, sizeof(g_roles_rename_buf),
                                                   std::max(ui::Dp(60.0f), inner_w - src_w - x_w - ui::Dp(12.0f)),
                                                   ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll,
                                                   "Role name");
                if (enter) {
                    RolesRename(row.key, g_roles_rename_buf);
                    g_roles_rename_key.clear();
                } else if (ImGui::IsItemDeactivated()) {
                    g_roles_rename_key.clear();
                }
                ui::ItemTip("Enter renames (its rules and bones keep working), Esc cancels");
            } else {
                // The label: a custom role's is clickable (F2 / right-click renames it).
                std::string label = RoleRowLabel(row.name);
                const ImVec2 lp = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##label", ImVec2(std::max(1.0f, label_w - ui::Dp(8.0f)), fh));
                const bool hovered = ImGui::IsItemHovered();
                const ImU32 label_col = row.kind == RoleRowKind::Builtin ? ui::kMuted : ui::kText;
                const float ty = lp.y + (fh - ImGui::GetTextLineHeight()) * 0.5f;
                dl->PushClipRect(lp, ImVec2(lp.x + label_w - ui::Dp(8.0f), lp.y + fh), true);
                dl->AddText(ImVec2(lp.x, ty), label_col, label.c_str());
                if (row.kind == RoleRowKind::Foreign)
                    dl->AddText(ImVec2(lp.x + ImGui::CalcTextSize(label.c_str()).x, ty), ui::kFaint, kNotInRoles);
                dl->PopClipRect();
                if (row.kind == RoleRowKind::Custom) {
                    if (hovered) g_roles_hovered_key = row.key;
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g_roles_last_custom = row.key;
                    if (ui::BeginMenuPopupContextItem("##rowctx")) {
                        g_roles_last_custom = row.key;
                        if (ui::MenuEntry("Rename", "F2", false, writable)) RolesStartRename(row.key, row.name);
                        if (ui::MenuEntry("Delete\xE2\x80\xA6", nullptr, false, writable)) {
                            g_roles_rename_key.clear();
                            g_roles_confirm_key = row.key;
                        }
                        ui::EndMenuPopup();
                    }
                }
                if (!ImGui::IsPopupOpen("##rowctx")) {
                    if (row.kind == RoleRowKind::Custom)
                        ui::ItemTip("%s (role:%s)\nYour role, for every project. Right-click or F2 renames it.",
                                          row.name.c_str(), row.key.c_str());
                    else if (row.kind == RoleRowKind::Foreign)
                        ui::ItemTip("%s (role:%s)\nRead by these rules but not in your roles (a colleague's "
                                          "preset?). Map it here, or create it with + Role to name it.",
                                          row.name.c_str(), row.key.c_str());
                }
                ImGui::SameLine(x0 + label_w);
                const float combo_w = std::max(ui::Dp(60.0f), ImGui::GetContentRegionAvail().x - src_w - x_w - ui::Dp(12.0f));
                // 13-14: a role with no bone reads in red (the theme's bad tone, G-6).
                if (ui::BeginComboStyled("##bone", preview.c_str(), combo_w, ImGuiComboFlags_HeightLargest,
                                         has_bone ? ui::TagTone::Neutral : ui::TagTone::Bad)) {
                    RolesMenu(row.key, e);
                    ui::EndComboStyled();
                }
            }
            ImGui::SameLine(0.0f, ui::Dp(6.0f));
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(src_w, fh));
            const float sw = ImGui::CalcTextSize(src).x;
            dl->AddText(ImVec2(sp.x + src_w - sw, sp.y + (fh - ImGui::GetTextLineHeight()) * 0.5f), src_col, src);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
                std::string tip;
                if (!has_bone && e.stored && !e.bone.empty())
                    tip = "Your choice, " + e.bone + ", is not a bone of this skeleton.";
                else if (e.stored && has_bone)
                    tip = "Your choice, remembered for every item with this skeleton.";
                else if (has_bone)
                    tip = builtin ? "RAV's guess from the bone names."
                                  : "RAV's guess: named like the bone you picked for this role on another skeleton.";
                else
                    tip = "No bone plays this role.";
                ui::ShowTip(tip.c_str());
            }
            ImGui::SameLine(0.0f, ui::Dp(4.0f));
            if (row.kind == RoleRowKind::Custom) {
                ImGui::BeginDisabled(!writable);
                if (ui::IconOnlyButton("##rdel", ToolIcon(kToolCrossSmall), nullptr, fh)) {
                    g_roles_rename_key.clear();
                    g_roles_confirm_key = row.key;
                }
                ImGui::EndDisabled();
                ui::ItemTip("Delete this role (its bones stay remembered)");
            } else {
                ImGui::Dummy(ImVec2(x_w, fh));
            }
            if (row.kind == RoleRowKind::Custom && row.key == g_roles_confirm_key) {
                bool used = false;
                for (const std::string& k : m.rule_role_keys) used = used || k == row.key;
                RolesDeleteConfirm(row, used, inner_w);
            }
            ImGui::PopID();
        }

        // + Role: a new role, for every project.
        ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
        {
            if (!writable) ImGui::BeginDisabled();
            const float btn_w = ui::ButtonWidth("+ Role");
            // 10-3f: Import... / Export... share the row.
            const float io_w = ui::ButtonWidth("Import...##rimport") + ui::ButtonWidth("Export...##rexport") + ui::Dp(10.0f);
            const bool enter = ui::TextField("##newrole", "New role name, e.g. sword tip", g_roles_new, sizeof(g_roles_new),
                                             std::max(ui::Dp(60.0f), inner_w - btn_w - io_w - ui::Dp(6.0f)),
                                             ImGuiInputTextFlags_EnterReturnsTrue);
            ui::ItemTip("A role of your own (a weapon tip, a tail, a finger...): rules and presets can "
                        "then name it, and it is mapped per skeleton like the others");
            ImGui::SameLine(0.0f, ui::Dp(6.0f));
            const bool click = ui::SolidButton("+ Role");
            if ((enter || click) && writable) RolesCreate(g_roles_new);  // refused (red line) when empty or taken
            // 10-3f: Import (a write: refused like the others when roles.txt cannot be read).
            ImGui::SameLine(0.0f, ui::Dp(6.0f));
            if (ui::SolidButton("Import...##rimport") && writable && !TaggingHasPendingDialog())
                RolesRequestDialog(PendingDialog::Kind::RolesImport, m);
            ui::ItemTip("Reads a role .csv file into your roles and this skeleton's bones (Ctrl+Z undoes it)");
            if (!writable) ImGui::EndDisabled();
            // Export works from what is shown, even when roles.txt cannot be read.
            ImGui::SameLine(0.0f, ui::Dp(4.0f));
            if (ui::SolidButton("Export...##rexport") && !TaggingHasPendingDialog())
                RolesRequestDialog(PendingDialog::Kind::RolesExport, m);
            ui::ItemTip("Writes your roles and this skeleton's bones to a .csv file you can send");
        }

        // roles.txt that RAV cannot read, a refused write: in red, never silent.
        if (m.roles_status == RoleMapStatus::Unreadable)
            ui::ToneText("roles.txt could not be read: choices are not saved.", ui::kBadInk, true);
        else if (m.roles_status == RoleMapStatus::NotRolesFile)
            ui::ToneText("roles.txt is not a roles file: your next choice moves it aside and starts a new one.", ui::kBadInk,
                         true);
        if (!g_roles_err.empty()) ui::ToneText(g_roles_err, ui::kBadInk, true);
        if (!g_roles_status.empty()) ui::ToneText(g_roles_status, ui::kMuted, true);


        if (close) {
            ImGui::CloseCurrentPopup();
            RolesForget();
        }
        ui::EndModalCard();
    } else {
        RolesForget();
    }
}

void ItemOptionsPopup(const ItemRules& rules)
{
    // 13-14: a content popup (two number rows), the theme's panel popup (G-8). It sizes itself to its
    // content (ui::LabelRow keeps the labels beside their fields in it).
    const float field_w = ui::Dp(70.0f);
    const float label_col = ui::Dp(110.0f);
    if (!ui::BeginPanelPopup("##tagoptions")) return;
    ui::Caption("Item options");
    ImGui::SameLine();
    ui::ToneText("(all its rules)", ui::kFaint);
    ui::LabelRow("Sensitivity", ui::NumberFieldWidth(field_w, "%"), label_col, ui::kText);
    NumberField("##sens", rules.options.sensitivity * 100.0, 0.5, 0, "%", field_w, "RAV: Set sensitivity",
                [](ItemRules& r, double v) {
                    r.options.sensitivity = std::min(1.0, std::max(0.0, v / 100.0));
                    return true;
                });
    ui::ItemTip("Drops events weaker than this share of the clip's strongest (0 = off)");
    ui::LabelRow("Edge margin", ui::NumberFieldWidth(field_w, "ms"), label_col, ui::kText);
    NumberField("##edge", rules.options.edge_margin_ms, 1.0, 0, "ms", field_w, "RAV: Set edge margin",
                [](ItemRules& r, double v) {
                    r.options.edge_margin_ms = std::max(0.0, v);
                    return true;
                });
    ui::ItemTip("Ignores events this close to the clip's start and end (T-pose frames)");
    ui::EndPanelPopup();
}

// ---- 10-6: pooled copies ---------------------------------------------------------------------------

// The line under the item's name: "Linked · N other copies" and Make unique, or "Not linked" and a
// greyed "Unique" once the item was made unique. Nothing for an item no other item shares a
// tagging with. Styled like the Legacy band's text and buttons.
void DrawPoolLine(const TaggingModel& m)
{
    if (m.pool_others <= 0 && !m.pool_unique) return;
    const bool linked = m.pool_others > 0;
    char       text[64];
    if (linked)
        std::snprintf(text, sizeof(text), "Linked " RAV_DOT " %d other %s", m.pool_others,
                      m.pool_others == 1 ? "copy" : "copies");
    else
        std::snprintf(text, sizeof(text), "Not linked");
    const char* label = linked ? "Make unique##pool" : "Unique##pool";
    const float bw = ui::ButtonWidth(label);
    ImGui::AlignTextToFramePadding();
    ui::ToneText(text, ui::kMuted);
    // The button right-aligned, never over the text on a narrow panel (from the text's right edge).
    const float after_text = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ui::Dp(6.0f);
    ui::ItemTipText(linked ? "Linked items play the same animation file and share one tagging: rules, thresholds,\n"
                                   "item options, preset and events. A change on one reaches every linked item, markers\n"
                                   "included, in one undo step. Each item places the events on its own position, trim\n"
                                   "and rate. Commit and Cancel act on every linked item of the selected ones."
                                 : "This item's tagging is its own: a change on it reaches no other item.\n"
                                   "A duplicate of it is linked to it.");
    ImGui::SameLine(std::max(after_text, ImGui::GetContentRegionMax().x - bw));
    if (!linked) ImGui::BeginDisabled();
    MediaItem* item = m.item;
    if (ui::SolidButton(label)) Later([item]() { TaggingMakeUnique(item); });
    if (!linked) ImGui::EndDisabled();
    ui::ItemTipText(linked ? "Gives this item a tagging of its own, as it is now: from then on a change on it no\n"
                                   "longer reaches the linked items, nor theirs this one. One undo step (Ctrl+Z links it\n"
                                   "back). A duplicate of it is linked to it. Also: action \"RAV: Tagging - Make tagging unique\n"
                                   "(selected items)\"."
                                 : "Made unique: Ctrl+Z right after Make unique links it back.");
}

void DrawHeader(const TaggingModel& m, const ItemRules& rules)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fh = ImGui::GetFrameHeight();
    // Item name, Roles, options.
    {
        // 10-3 fb-1: Roles and options show on an item without a record too (a gesture creates it).
        const float right_w = fh + ui::Dp(4.0f) + ui::Dp(8.0f) + ImGui::CalcTextSize("Roles " RAV_DOT " 00 missing").x + ui::Dp(16.0f);
        const float name_w = std::max(ui::Dp(40.0f), ImGui::GetContentRegionAvail().x - right_w);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(name_w, fh));
        EllipsisText(dl, ImVec2(p.x, p.y + (fh - ImGui::GetTextLineHeight()) * 0.5f), p.x + name_w, ui::kText, m.item_name);
        ui::ItemTip("%s\nThe item under the playhead", m.path.c_str());
        {
            ImGui::SameLine();
            char label[64];
            if (m.missing_count > 0)
                std::snprintf(label, sizeof(label), "Roles " RAV_DOT " %d missing###roles", m.missing_count);
            else
                std::snprintf(label, sizeof(label), "Roles###roles");
            // Story 10-3d: it opens the Skeleton & roles window (disabled without a skeleton).
            // 13-14: the theme's tone button (G-24): red edge and text while roles miss, a check once
            // every role the rules read has a bone.
            const bool no_skeleton = !m.file_loaded || m.bone_names.empty();
            const bool no_rule = rules.blocks.empty();  // 10-3 fb-1: nothing to check yet
            ui::Icon check = ToolIcon(kToolCheck);
            check.col = ui::kOk;
            const bool show_check = m.missing_count == 0 && !no_rule;
            if (no_skeleton) ImGui::BeginDisabled();
            if (ui::ToneButton(label, m.missing_count > 0 ? ui::TagTone::Bad : ui::TagTone::Neutral,
                               show_check ? &check : nullptr))
                g_roles_request = true;
            if (no_skeleton) ImGui::EndDisabled();
            if (no_skeleton)
                ui::ItemTipText(m.file_loaded ? "This file has no skeleton: no bone to map roles on."
                                              : "The animation file is not loaded: no skeleton to map roles on.");
            else if (m.missing_count > 0 && m.nothing_runs)
                ui::ItemTip("No bone plays: %s.\nDetection and Commit skip this item until they are mapped."
                            "\nClick to pick their bones.",
                            m.missing.c_str());
            else if (m.missing_count > 0)  // 10-8b fb-1
                ui::ItemTip("No bone plays: %s.\nOnly the rules that read them are skipped: their markers "
                            "stay as last committed.\nThe other rules and Smart Detection still run.\n"
                            "Click to pick their bones.",
                            m.missing.c_str());
            else if (no_rule)
                ui::ItemTip("No rule reads a role yet.\nClick to see which bone plays each role.");
            else
                ui::ItemTip("Every role these rules read has a bone on this skeleton.\nClick to see or "
                            "change which bone plays each role.");
            ImGui::SameLine();
            if (ui::IconOnlyButton("##opts", ToolIcon(kToolGear), "Item options", fh)) ImGui::OpenPopup("##tagoptions");
            ItemOptionsPopup(rules);
        }
    }

    // 10-6: pooled copies. "Linked · N other copies" with Make unique, or "Not linked" with a
    // greyed "Unique" once detached. Nothing for an item alone with its file.
    DrawPoolLine(m);

    // The preset field and its menu, the Legacy band (story 10-3b).
    DrawPresetField(m);

}

// ---- Panel: inspector ----------------------------------------------------------------------------

void ConditionEditor(const Block& blk, int b, int c)
{
    const Condition& cd = blk.conditions[static_cast<size_t>(c)];
    const std::string rule = RuleTitle(blk);
    // 10-4 follow-up: the kind (Bone / Joint angle / Rotation). Bend / Turn are older
    // flexion / yaw conditions, shown as they are (their bones are not picked here).
    const ConditionKind kind = ConditionKindOf(cd.signal);
    const bool legacy = kind == ConditionKind::Bend || kind == ConditionKind::Turn;
    const float fh = ImGui::GetFrameHeight();
    ImGui::PushID(c);
    // 10-3 fb-2: the condition is a card read top-down as a sentence (decision A):
    //    IF [kind] [bone] +      lock x  /  reads [measure] [axis]  /  from [reference]
    //    goes [direction] [threshold]  /  margin [margin]  -- rows a kind lacks are omitted.
    Card card;
    ui::BeginCard(card);
    Sentence s = InspectorSentence(card.p0.x + kCardPad, card.p0.x + card.w - kCardPad);
    // IF / AND, kind, Bone, lock, delete.
    {
        SentenceRow(s, c ? "AND" : "IF", true);
        ui::SentenceChip(s, ChipWidth(ConditionKindLabel(kind), 50.0f));
        if (BeginSentenceChip(s, "##kind", ConditionKindLabel(kind), 50.0f)) {
            for (ConditionKind k : kConditionKindChoices)
                if (ImGui::Selectable(ConditionKindLabel(k), k == kind) && k != kind)
                    Edit("RAV: Condition kind (" + rule + ")", [b, c, k](ItemRules& r) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        SetConditionKind(*x, k);
                        // The kept bone applies only when it is a joint here: else the left knee.
                        if (k == ConditionKind::JointAngle && x->signal.bones.size() == 1) {
                            const TaggingModel& tm = GetTaggingModel();
                            const int bone = ResolveOnSkeleton(tm, x->signal.bones[0]);
                            if (bone >= 0 && !IsJointBone(tm, bone))
                                x->signal.bones = {static_cast<int>(Role::LeftKnee)};
                        }
                        return true;
                    });
            ui::EndChipCombo();
        }
        ui::ItemTipText(legacy ? "An older condition: changing its kind starts it over"
                               : "What this condition reads: a bone's position, the angle at a joint, or a "
                                       "bone's rotation (changing it starts the condition over)");
        const std::string bone = SignalBoneLabel(cd.signal);
        ui::SentenceChip(s, ChipWidth(bone.empty() ? "?" : bone.c_str(), 60.0f));
        const int single = cd.signal.bones.size() == 1 ? cd.signal.bones[0] : -1;
        if (BeginSentenceChip(s, "##bone", bone.empty() ? "?" : bone.c_str(), 60.0f, legacy)) {
            const int id = BoneMenuItems(single, kind == ConditionKind::JointAngle);
            ui::EndChipCombo();
            if (id >= 0) {
                Edit("RAV: Condition bone (" + rule + ")", [b, c, id](ItemRules& r) {
                    Condition* x = CondAt(r, b, c);
                    if (!x) return false;
                    const ConditionKind k = ConditionKindOf(x->signal);
                    if (k == ConditionKind::Bend || k == ConditionKind::Turn) return false;
                    x->signal.bones = {id};
                    x->signal.combine = Combine::Single;
                    x->signal.bone_floors.clear();
                    return true;
                });
            }
        }
        ui::ItemTipText(legacy ? "An older angle reads several bones: they are not picked here (another kind starts over)"
                              : kind == ConditionKind::JointAngle
                                  ? "The joint: RAV reads the angle between its parent and its child (180 = straight)"
                              : kind == ConditionKind::Rotation ? "The bone whose rotation this condition reads"
                                                                : "The bone this condition reads: a role, or a bone of this skeleton");
        // Spec 10-3c -- "+" puts the bone selected in the 3D view (Skeleton mode): its role when
        // it plays exactly one on this skeleton (rules stay portable), else the raw bone. With
        // none selected, it switches the view to Skeleton (nothing written).
        {
            const TaggingModel& tm = GetTaggingModel();
            const std::string&  sel_bone = SkeletonSelectedBone();
            int         put = -1;
            std::string what;
            std::string why;  // non-empty: refused
            if (!sel_bone.empty()) {
                int sel_idx = -1;
                for (size_t i = 0; i < tm.bone_names.size() && sel_idx < 0; ++i)
                    if (tm.bone_names[i] == sel_bone) sel_idx = static_cast<int>(i);
                put = BoneRefForPickedBone(sel_idx, sel_bone, tm.role_to_bone, tm.custom_role_to_bone);
                what = put == BoneRefForBone(sel_bone) ? sel_bone : BoneRefLabel(put) + " (" + sel_bone + ")";
                if (sel_idx < 0)
                    why = sel_bone + " is not on this item's skeleton";
                else if (kind == ConditionKind::JointAngle && !IsJointBone(tm, sel_idx))
                    why = sel_bone + " has no parent or no child: no joint angle there";
            }
            const bool enabled = !legacy && why.empty();
            ui::SentenceChip(s, fh, ui::Dp(2.0f));
            ImGui::BeginDisabled(!enabled);
            const bool use = ui::IconOnlyButton("##usebone", ToolIcon(kToolPlus), nullptr, fh);
            ImGui::EndDisabled();
            if (use) {
                if (sel_bone.empty()) {
                    SetSkeletonModeOn(true);
                } else {
                    Edit("RAV: Condition bone (" + rule + ")", [b, c, put](ItemRules& r) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        const ConditionKind k = ConditionKindOf(x->signal);
                        if (k == ConditionKind::Bend || k == ConditionKind::Turn) return false;
                        if (x->signal.bones.size() == 1 && x->signal.bones[0] == put &&
                            x->signal.combine == Combine::Single && x->signal.bone_floors.empty())
                            return false;  // already this bone: nothing to write
                        x->signal.bones = {put};
                        x->signal.combine = Combine::Single;
                        x->signal.bone_floors.clear();
                        return true;
                    });
                }
            }
            if (legacy)
                ui::ItemTip("An older angle: its bones are not picked here");
            else if (sel_bone.empty())
                ui::ItemTip("Select a bone in the 3D view (this switches it to Skeleton), then + uses it");
            else if (!why.empty())
                ui::ItemTipText(why.c_str());
            else
                ui::ItemTip("Use %s", what.c_str());
        }
        // Lock and delete, right-aligned in the card (under the chips when they do not fit).
        const int nconds = static_cast<int>(blk.conditions.size());
        const float right = (nconds > 1 ? 2.0f : 1.0f) * (fh + ui::Dp(2.0f)) - ui::Dp(2.0f);
        {
            const float rx = std::max(s.chips_x, s.right - right);
            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x <= rx) ImGui::SameLine();
            ImGui::SetCursorScreenPos(ImVec2(rx, ImGui::GetCursorScreenPos().y));
        }
        const bool fixed = !cd.auto_threshold;
        ui::IconOnlyOpts lock_o;
        lock_o.w = fh;
        lock_o.tint = fixed ? ui::kAccent : 0;  // a fixed threshold: the closed padlock in the accent
        if (ui::IconOnlyButton("##lock", ToolIcon(fixed ? kToolLockClosed : kToolLockOpen),
                               fixed ? "Fixed: Analyse keeps this threshold and margin" : "Analyse may change this threshold",
                               lock_o)) {
            Edit(std::string(fixed ? "RAV: Unlock threshold (" : "RAV: Lock threshold (") + rule + ")", [b, c](ItemRules& r) {
                Condition* x = CondAt(r, b, c);
                if (!x) return false;
                x->auto_threshold = !x->auto_threshold;
                return true;
            });
        }
        if (nconds > 1) {
            ImGui::SameLine(0.0f, ui::Dp(2.0f));
            if (ui::IconOnlyButton("##rmc", ToolIcon(kToolCross), "Remove this condition", fh)) {
                Edit("RAV: Delete condition (" + rule + ")", [b, c](ItemRules& r) {
                    Block* x = BlockAt(r, b);
                    if (!x || x->conditions.size() < 2 || c >= static_cast<int>(x->conditions.size())) return false;
                    RemoveCondition(*x, static_cast<size_t>(c));
                    return true;
                });
            }
        }
    }
    // reads [Measure] [axis]  /  from [reference]   --   reads [Measure] (angle: no from)
    {
        SentenceRow(s, "reads");
        ui::SentenceChip(s, ChipWidth(MeasureLabelFor(cd.signal, cd.signal.measure), 70.0f));
        if (BeginSentenceChip(s, "##measure", MeasureLabelFor(cd.signal, cd.signal.measure), 70.0f)) {
            for (Measure ms : kMeasureChoices) {
                const bool picked = ImGui::Selectable(MeasureLabelFor(cd.signal, ms), ms == cd.signal.measure);
                // Spike 10-7a: what Stillness and Relative drop read (their windows are the defaults).
                const std::string hint = MeasureHint(ms);
                if (!hint.empty()) ui::ItemTipText(hint.c_str());
                if (picked && ms != cd.signal.measure)
                    Edit("RAV: Condition measure (" + rule + ")", [b, c, ms](ItemRules& r) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        // A rotation's angle, stillness and relative drop have no total: they
                        // read X (the axis chip shows it).
                        if (x->signal.quantity == Quantity::Rotation)
                            x->signal.axis = RotationAxisOf(x->signal);
                        x->signal.measure = ms;
                        x->signal.window_ms = 0.0;  // the new measure's default window (spike 10-7a)
                        if (x->signal.quantity == Quantity::Rotation && !RotationAxisOffered(ms, x->signal.axis))
                            x->signal.axis = Axis::X;
                        // 10-11: the new measure's own starting level (not the old number in a new unit).
                        ApplyMeasureDefaults(*x);
                        return true;
                    });
            }
            ui::EndChipCombo();
        }
        if (legacy) {
            const char* what = kind == ConditionKind::Bend ? "(bend)" : "(turn)";
            ui::SentenceChip(s, ImGui::CalcTextSize(what).x);
            ImGui::AlignTextToFramePadding();
            ui::ToneText(what, ui::kFaint);
        } else if (kind == ConditionKind::JointAngle) {
            // The angle at the joint: no axis, no reference.
        } else if (kind == ConditionKind::Rotation) {
            const Axis cur = RotationAxisOf(cd.signal);
            ui::SentenceChip(s, ChipWidth(AxisLabel(cur), 50.0f));
            if (BeginSentenceChip(s, "##raxis", AxisLabel(cur), 50.0f)) {
                for (Axis a : kRotationAxisChoices) {
                    if (!RotationAxisOffered(cd.signal.measure, a)) continue;
                    if (ImGui::Selectable(AxisLabel(a), a == cur) && a != cur)
                        Edit("RAV: Condition axis (" + rule + ")", [b, c, a](ItemRules& r) {
                            Condition* x = CondAt(r, b, c);
                            if (!x) return false;
                            x->signal.axis = a;
                            return true;
                        });
                }
                ui::EndChipCombo();
            }
            ui::ItemTip("The rotation axis (rotate order XYZ, like a 3D tool's rotate channels); total = "
                        "the overall turning rate");
            const char* ref = RotationReferenceLabel(cd.signal.reference);
            SentenceRow(s, "from");
            ui::SentenceChip(s, ChipWidth(ref, 70.0f));
            if (BeginSentenceChip(s, "##rref", ref, 70.0f)) {
                for (Reference rf : {Reference::Parent, Reference::Floor})
                    if (ImGui::Selectable(RotationReferenceLabel(rf), rf == cd.signal.reference) &&
                        rf != cd.signal.reference)
                        Edit("RAV: Condition reference (" + rule + ")", [b, c, rf](ItemRules& r) {
                            Condition* x = CondAt(r, b, c);
                            if (!x) return false;
                            x->signal.reference = rf;
                            x->signal.ref_bones.clear();
                            return true;
                        });
                ui::EndChipCombo();
            }
        } else {
            ui::SentenceChip(s, ChipWidth(AxisLabel(cd.signal.axis), 60.0f));
            if (BeginSentenceChip(s, "##axis", AxisLabel(cd.signal.axis), 60.0f)) {
                for (Axis a : kAxisChoices)
                    if (ImGui::Selectable(AxisLabel(a), a == cd.signal.axis) && a != cd.signal.axis)
                        Edit("RAV: Condition axis (" + rule + ")", [b, c, a](ItemRules& r) {
                            Condition* x = CondAt(r, b, c);
                            if (!x) return false;
                            x->signal.axis = a;
                            return true;
                        });
                ui::EndChipCombo();
            }
            const std::string ref = cd.signal.reference == Reference::Floor ? std::string("the floor")
                                                                            : RefLabel(cd.signal.ref_bones);
            SentenceRow(s, "from");
            ui::SentenceChip(s, ChipWidth(ref.c_str(), 70.0f));
            if (BeginSentenceChip(s, "##ref", ref.c_str(), 70.0f)) {
                int picked = -2;
                if (ImGui::Selectable("the floor", cd.signal.reference == Reference::Floor)) picked = -1;
                ui::MenuSeparator();
                const int single = (cd.signal.reference == Reference::Bones && cd.signal.ref_bones.size() == 1)
                                       ? cd.signal.ref_bones[0]
                                       : -3;
                const int id = BoneMenuItems(single);
                if (id >= 0) picked = id;
                ui::EndChipCombo();
                if (picked != -2)
                    Edit("RAV: Condition reference (" + rule + ")", [b, c, picked](ItemRules& r) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        if (picked == -1) {
                            x->signal.reference = Reference::Floor;
                            x->signal.ref_bones.clear();
                        } else {
                            x->signal.reference = Reference::Bones;
                            x->signal.ref_bones = {picked};
                            x->signal.ref_combine = Combine::Average;
                            x->signal.bone_floors.clear();
                        }
                        return true;
                    });
            }
        }
        // goes [below|above] N unit  /  margin N unit
        SentenceRow(s, "goes");
        ui::SentenceChip(s, ChipWidth(DirectionLabel(cd.dir), 56.0f));
        if (BeginSentenceChip(s, "##dir", DirectionLabel(cd.dir), 56.0f)) {
            for (Direction d : kDirectionChoices)
                if (ImGui::Selectable(DirectionLabel(d), d == cd.dir) && d != cd.dir)
                    Edit("RAV: Condition direction (" + rule + ")", [b, c, d](ItemRules& r) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        x->dir = d;
                        return true;
                    });
            ui::EndChipCombo();
        }
        const SignalUnit u = UnitOf(cd.signal);
        ui::SentenceChip(s, NumberFieldWidth(ui::Dp(64.0f), UnitLabel(u)));
        NumberField("##thr", ToDisplay(cd.signal, cd.threshold), UnitDragStep(u), UnitDecimals(u), UnitLabel(u), ui::Dp(64.0f),
                    "RAV: Set threshold (" + rule + ")", [b, c](ItemRules& r, double v) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        x->threshold = FromDisplay(x->signal, v);
                        return true;
                    });
        ui::ItemTip("Threshold: drag sideways (Shift: fine), click to type");
        SentenceRow(s, "margin");
        ui::SentenceChip(s, NumberFieldWidth(ui::Dp(64.0f), UnitLabel(u)));
        NumberField("##margin", ToDisplay(cd.signal, std::max(0.0, cd.margin)), UnitDragStep(u), UnitDecimals(u),
                    UnitLabel(u), ui::Dp(64.0f), "RAV: Set margin (" + rule + ")", [b, c](ItemRules& r, double v) {
                        Condition* x = CondAt(r, b, c);
                        if (!x) return false;
                        x->margin = std::max(0.0, FromDisplay(x->signal, v));
                        return true;
                    });
        ui::ItemTip("Hysteresis: how far back past the threshold before it can fire again");
    }
    ui::EndCard(card, ui::kSurface, ui::kStroke);
    ImGui::PopID();
}

// Story 10-4 -- the selected event: its state, time, values and rule; Suppress / Restore /
// Delete; Go to event. A user event's time is typed here (ms in the clip): it moves there.
// Story 10-10f: what an event shows, read once for the Rules tab's inspector and the Smart Detection strip's
// Event mode.
struct EventFacts {
    const char* state = "";
    bool        values = false;  // Strength / Speed (not for an orphan suppression)
    std::string strength, speed;
    std::string found_by;        // "" = not shown (a kind with one signature)
    bool        confidence = false;
    std::string conf;
    bool        doubt = false;
    std::string conf_tip;
    const char* hint = "";
};

constexpr char kFoundByTip[] = "The way of recognising this event that found it (a kind can have several;\n"
                               "when two find the same moment, the first in the list gives its time).";

EventFacts ReadEventFacts(const TaggingModel& m, const ItemRules& rules, const ShownEvent& e)
{
    const Block& blk = rules.blocks[static_cast<size_t>(e.block)];
    EventFacts   f;
    f.state = e.kind == ShownKind::Detected     ? "Detected"
              : e.kind == ShownKind::User       ? "Yours (fixed time)"
              : e.kind == ShownKind::Suppressed ? "Suppressed"
                                                : "Suppression (nothing detected here now)";
    // Values: a detection's own; a user event's measured at its time, as detection measures them.
    double strength = e.strength, speed = e.speed;
    // 10-8b fb-1: a skipped rule cannot measure (its role has no bone): its stored values show.
    if (e.kind == ShownKind::User && !RowSkipped(m, e.block)) TaggingMeasureEvent(rules, e.block, e.t, &strength, &speed);
    SignalSpec speed_spec = blk.conditions.empty() ? SignalSpec{} : blk.conditions[0].signal;
    speed_spec.measure = Measure::Speed;
    const SignalSpec strength_spec = blk.strength_signal.bones.empty() ? speed_spec : blk.strength_signal;
    if (e.kind != ShownKind::Orphan && IsAutoBlock(blk)) {
        // Story 10-8b: the physics' values: leg lengths per second (degrees for a pivot), m/s.
        AutoKind   k = AutoKind::Step;
        const bool known = AutoBlockKind(blk, &k, nullptr);
        const bool pivot = known && AutoKindRow(k).degrees;
        // Story 10-9g: a strength in its own unit (a jolt's g), with no speed.
        const char* unit = known ? AutoKindRow(k).strength_unit : nullptr;
        char        buf[64];
        // A user event on an auto row has no measured values (EventValuesAt: none for auto blocks).
        const bool user = e.kind == ShownKind::User;
        if (user) std::snprintf(buf, sizeof(buf), "-");
        else if (unit) std::snprintf(buf, sizeof(buf), "%.2f %s", strength, unit);
        else std::snprintf(buf, sizeof(buf), pivot ? "%.0f deg" : "%.2f leg/s", strength);
        f.strength = buf;
        if (pivot || unit || user) std::snprintf(buf, sizeof(buf), "-");
        else std::snprintf(buf, sizeof(buf), "%.2f m/s", speed);
        f.speed = buf;
        f.values = true;
    } else if (e.kind != ShownKind::Orphan) {
        f.strength = FormatDisplay(strength_spec, strength);
        f.speed = FormatDisplay(speed_spec, speed);
        f.values = true;
    }
    if constexpr (kWithSounds)  // the Built-in Parameter its sounds can follow
        if (f.values && (e.kind == ShownKind::Detected || e.kind == ShownKind::User)) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), " " RAV_DOT " Intensity %.0f", ShownIntensity(m.events, rules.blocks, e));
            f.strength += buf;
        }
    // Story 10-9a-2: which of its kind's signatures found a detection (only for a kind with more than one).
    if ((e.kind == ShownKind::Detected || e.kind == ShownKind::Suppressed) && IsAutoBlock(blk)) {
        AutoKind k = AutoKind::Step;
        if (AutoBlockKind(blk, &k, nullptr)) {
            const AutoKindInfo& row = AutoKindRow(k);
            const int           nsig = AutoSignatureCount(row);
            if (nsig > 1 && e.signature >= 0 && e.signature < nsig) f.found_by = row.sigs[e.signature].name;
        }
        // Story 10-10a: its confidence, amber with a "doubtful" tag under the limit (Options).
        char cb[32];
        std::snprintf(cb, sizeof(cb), "%.0f %%", e.confidence * 100.0);
        f.confidence = true;
        f.conf = cb;
        f.doubt = DoubtfulEvent(e);
        f.conf_tip = (f.doubt ? DoubtWhy(e) + "\n\n" : std::string()) +
                     "How much stricter this rule's thresholds can get before the event disappears\n"
                     "(100 %: still found when they are twice as strict). Amber below the limit set in\n"
                     "Options > Tagging > Doubtful events.";
    }
    f.hint = e.kind == ShownKind::User       ? "Detection never moves your events. Their values are measured at their time."
             : e.kind == ShownKind::Detected ? "Drag it in the strip to make it yours, or suppress it."
                                             : "Masks any detection of this rule within 30 ms of this time.";
    return f;
}

// An event's time in the clip: a user event's is typed or dragged sideways (previews live, Enter / release
// writes one undo point), another's is read only.
void EventTimeField(const TaggingModel& m, const ShownEvent& e, const std::string& rule, float w)
{
    const bool editable = !RowSkipped(m, e.block);  // 10-8b fb-1: a skipped rule's events stay as committed
    if (e.kind == ShownKind::User && e.entry >= 0 && editable) {
        const int    entry = e.entry, block = e.block;
        const double clip_len = m.map.clip_len > 0.0 ? m.map.clip_len : 1e9;
        double ms = e.t * 1000.0;
        const double saved_t = (entry < static_cast<int>(m.rules.events.size()) &&
                                m.rules.events[static_cast<size_t>(entry)].kind == EventKind::User)
                                   ? m.rules.events[static_cast<size_t>(entry)].t
                                   : e.t;
        switch (ui::DragNumber("##evtime", &ms, 1.0, 1, "ms", w)) {
        case ui::DragNumberEvent::Live: {
            const double t = std::min(std::max(0.0, ms / 1000.0), clip_len);
            Later([entry, block, t, item = m.item]() {
                if (GetTaggingModel().item != item) return;
                ItemRules p = TaggingShownRules();
                if (entry >= static_cast<int>(p.events.size())) return;
                EventEntry& x = p.events[static_cast<size_t>(entry)];
                if (x.kind != EventKind::User || x.block != block) return;
                x.t = t;
                TaggingPreview(p, true);  // an event's time: its commit auto-applies
            });
            g_sel_ev.t = t;
            break;
        }
        case ui::DragNumberEvent::Commit: {
            const double t = std::min(std::max(0.0, ms / 1000.0), clip_len);
            if (t != saved_t) {
                EventEdit("RAV: Set event time (" + rule + ")", [block, saved_t, t](ItemRules& r) {
                    const int i = FindEntry(r, EventKind::User, block, saved_t);
                    if (i < 0) return false;
                    EventEntry& x = r.events[static_cast<size_t>(i)];
                    x.t = t;
                    TaggingMeasureEvent(r, block, t, &x.strength, &x.speed);
                    x.has_strength = x.has_speed = true;
                    return true;
                });
            } else {
                Later([]() { TaggingCancelPreview(); });
            }
            SelectEventAt(block, t, EvGroup::User);
            break;
        }
        case ui::DragNumberEvent::Cancel:
            Later([]() { TaggingCancelPreview(); });
            g_sel_ev.t = saved_t;
            break;
        default:
            break;
        }
        ui::ItemTip("Its time in the clip: drag sideways, or click to type (Enter)");
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%.1f ms", e.t * 1000.0);
    }
}

// The event's gesture: Suppress (a detection), Delete (yours), Restore (a suppression).
const char* EventActionWord(const ShownEvent& e)
{
    return e.kind == ShownKind::Detected ? "Suppress" : e.kind == ShownKind::User ? "Delete" : "Restore";
}

void EventActionButton(const TaggingModel& m, const ShownEvent& e, const char* label, const char* key)
{
    const bool editable = !RowSkipped(m, e.block);
    if (!editable) ImGui::BeginDisabled();
    if (ui::SolidButton(label)) {
        const ShownEvent copy = e;
        ToggleEvent(copy);
    }
    if (!editable) ImGui::EndDisabled();
    if (!editable)
        ui::ItemTip("No bone for: %s.\nThis rule is skipped: its events stay as last committed.",
                    static_cast<size_t>(e.block) < m.skipped_missing.size()
                        ? m.skipped_missing[static_cast<size_t>(e.block)].c_str()
                        : "");
    else if (key && *key)
        ui::ItemTip("%s (%s)", EventActionWord(e), key);
}

void EventGoButton(const TaggingModel& m, const ShownEvent& e, const char* label)
{
    double     project_t = 0.0;
    const bool on_timeline = FirstPassProjectTime(m.map, e.t, &project_t);
    if (!on_timeline) ImGui::BeginDisabled();
    if (ui::SolidButton(label)) QueueVideoSeek(project_t);
    if (!on_timeline) ImGui::EndDisabled();
    if (!on_timeline) ui::ItemTipText("Outside the item: not written");
}

void DrawEventInspector(const TaggingModel& m, const ItemRules& rules, const ShownEvent& e)
{
    const Block& blk = rules.blocks[static_cast<size_t>(e.block)];
    const std::string rule = RuleTitle(blk);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Crumb: < rule  >  (dot) Event rule
    {
        // 13-14: the crumb's back link (.crumb .btn: muted, kText under the mouse).
        const std::string back = "< " + rule + "##evback";
        if (ui::LinkButton(back.c_str(), ui::kMuted)) ClearEventSelection();
        ui::ItemTip("Back to the rule");
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ui::Caption(">");
        ImGui::SameLine();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float  lh = ImGui::GetFrameHeight();
        dl->AddCircleFilled(ImVec2(p.x + ui::Dp(4.0f), p.y + lh * 0.5f), ui::Dp(4.0f), RuleColor(blk), 12);
        ImGui::Dummy(ImVec2(ui::Dp(10.0f), lh));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(("Event " + rule).c_str());
    }
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));
    const EventFacts f = ReadEventFacts(m, rules, e);

    // 13-14: the theme's labelled rows (ui::LabelRow: the key in its column, the value beside it).
    constexpr float kKeyW = 78.0f;
    auto key = [&](const char* k) {
        ImGui::AlignTextToFramePadding();
        ui::LabelRow(k, ui::Dp(90.0f), ui::Dp(kKeyW));
    };
    key("State");
    ImGui::TextUnformatted(f.state);

    key("Time");
    const float value_x = ImGui::GetCursorPosX();
    EventTimeField(m, e, rule, ui::Dp(90.0f));
    {
        double     project_t = 0.0;
        const bool on_timeline = FirstPassProjectTime(m.map, e.t, &project_t);
        char       tl[48];
        if (on_timeline) FormatTime(project_t, tl, sizeof(tl));
        ImGui::SetCursorPosX(value_x);
        if (on_timeline) ui::Caption((std::string("at ") + tl + " on the timeline").c_str());
        else ui::Caption("outside the item: not written");
    }
    if (f.values) {
        key("Strength");
        ImGui::TextUnformatted(f.strength.c_str());
        key("Speed");
        ImGui::TextUnformatted(f.speed.c_str());
    }
    key("Rule");
    ImGui::TextUnformatted(rule.c_str());
    if (!f.found_by.empty()) {
        key("Found by");
        ImGui::TextUnformatted(f.found_by.c_str());
        ui::ItemTipText(kFoundByTip);
    }
    if (f.confidence) {
        key("Confidence");
        if (f.doubt) ui::ToneText(f.conf, ui::kWarn);
        else ImGui::TextUnformatted(f.conf.c_str());
        ui::ItemTipText(f.conf_tip.c_str());
        if (f.doubt) {
            ImGui::SameLine();
            ui::Tag("doubtful", ui::TagTone::Warn);
            ui::ItemTipText(f.conf_tip.c_str());
        }
    }

    ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
    ui::SubText(f.hint);
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));

    const char*       dk = ShortcutKeyLabel(kShortcutTagDelEvent);
    const std::string act = std::string(EventActionWord(e)) + ShortcutSuffix(dk, "  (") + "##evact";
    EventActionButton(m, e, act.c_str(), nullptr);
    ImGui::SameLine();
    EventGoButton(m, e, "Go to event##evgo");
    // Epic 13 (D20): the event's sounds (13-8). Release: only with the sound library.
    if constexpr (kWithSounds) DrawEventSoundSection(SoundContextOf(m, rules, e.block), e);
}

// ---- Story 10-8b: the Smart Detection section -------------------------------------------------------

// What Detect will write: the ticks, Separate / Combined, and the values of the types not detected
// yet. The types the item has (its auto blocks) are read again when they change (Detect, an undo,
// a value written); a pending tick of another type is kept.
AutoSettings g_auto_ui;
AutoSettings g_auto_seen;  // the item's own, as last read
MediaItem*   g_auto_item = nullptr;
bool         g_auto_init = false;

void SyncAutoSettings(const TaggingModel& m)
{
    const AutoSettings cur = ReadAutoSettings(m.rules.blocks);
    if (!g_auto_init || g_auto_item != m.item) {
        g_auto_ui = g_auto_seen = cur;
        g_auto_item = m.item;
        g_auto_init = true;
        return;
    }
    if (cur == g_auto_seen) return;
    for (int t = 0; t < kAutoTypeCount; ++t) {
        if (cur.type[t] == g_auto_seen.type[t]) continue;
        if (cur.type[t].on) g_auto_ui.type[t] = cur.type[t];
        else g_auto_ui.type[t].on = false;
    }
    const int step = static_cast<int>(AutoType::Step);
    if (cur.type[step].on && (!g_auto_seen.type[step].on || cur.separate_steps != g_auto_seen.separate_steps))
        g_auto_ui.separate_steps = cur.separate_steps;
    // Story 10-8e: hand pivots after a grab only, or any resting hand, as the steps' mode.
    const int hp = static_cast<int>(AutoType::HandPivot);
    if (cur.type[hp].on && (!g_auto_seen.type[hp].on || cur.hand_pivot_any != g_auto_seen.hand_pivot_any))
        g_auto_ui.hand_pivot_any = cur.hand_pivot_any;
    // Story 10-8m: the slide and pivot part modes, as the steps' mode.
    const int sl = static_cast<int>(AutoType::Slide), pv = static_cast<int>(AutoType::Pivot);
    if (cur.type[sl].on && (!g_auto_seen.type[sl].on || cur.slide_parts != g_auto_seen.slide_parts))
        g_auto_ui.slide_parts = cur.slide_parts;
    if (cur.type[pv].on && (!g_auto_seen.type[pv].on || cur.pivot_parts != g_auto_seen.pivot_parts))
        g_auto_ui.pivot_parts = cur.pivot_parts;
    // Story 10-9a-3: Combined / Separate of lift-off, jump and land, as the steps' mode.
    for (int t = 0; t < kAutoTypeCount; ++t)
        if (AutoTypeRow(static_cast<AutoType>(t)).part_split && cur.type[t].on &&
            (!g_auto_seen.type[t].on || cur.separate_parts[t] != g_auto_seen.separate_parts[t]))
            g_auto_ui.separate_parts[t] = cur.separate_parts[t];
    // Story 10-9c: Peak / Start of kick, swing and punch, as the steps' mode.
    for (int t = 0; t < kAutoTypeCount; ++t)
        if (AutoTypeRow(static_cast<AutoType>(t)).start_option && cur.type[t].on &&
            (!g_auto_seen.type[t].on || cur.at_start[t] != g_auto_seen.at_start[t]))
            g_auto_ui.at_start[t] = cur.at_start[t];
    // Story 10-12e: Start & Stop, as Peak / Start.
    for (int t = 0; t < kAutoTypeCount; ++t)
        if (AutoTypeRow(static_cast<AutoType>(t)).stop_option && cur.type[t].on &&
            (!g_auto_seen.type[t].on || cur.with_stop[t] != g_auto_seen.with_stop[t]))
            g_auto_ui.with_stop[t] = cur.with_stop[t];
    // Story 10-9o: Punch at its Stop or its Peak, as the steps' mode.
    const int pu = static_cast<int>(AutoType::Punch);
    if (cur.type[pu].on && (!g_auto_seen.type[pu].on || cur.punch_peak != g_auto_seen.punch_peak))
        g_auto_ui.punch_peak = cur.punch_peak;
    g_auto_seen = cur;
}

// One value (sensitivity or offset) of every block of type t. Story 10-8h: a sensitivity edit
// clears Detect's raise (sens_from).
bool SetAutoValue(ItemRules& r, AutoType t, bool sens, double v)
{
    bool any = false;
    for (Block& b : r.blocks) {
        AutoKind k;
        if (!AutoBlockKind(b, &k, nullptr) || AutoTypeOfKind(k) != t) continue;
        (sens ? b.sens : b.offset_ms) = v;
        if (sens) b.sens_from = -1.0;
        any = true;
    }
    return any;
}

// Story 10-8h: one value of one auto block (its kind word and side), as SetAutoValue.
bool SetAutoBlockValue(ItemRules& r, const std::string& auto_type, char side, bool sens, double v)
{
    bool any = false;
    for (Block& b : r.blocks) {
        if (b.auto_type != auto_type || b.auto_side != side || !AutoBlockKind(b, nullptr, nullptr)) continue;
        (sens ? b.sens : b.offset_ms) = v;
        if (sens) b.sens_from = -1.0;
        any = true;
    }
    return any;
}

double ClampAutoValue(bool sens, double v)
{
    return sens ? std::min(100.0, std::max(0.0, v)) : std::min(1000.0, std::max(-1000.0, v));
}

// The undo name of a type's value ("RAV: Set auto sensitivity (Slide scuff)"); `part` (a block's
// marker) names one block.
std::string AutoValueUndo(AutoType t, bool sens, const std::string& part = std::string())
{
    // Story 10-8e: the hand's Pivot scuff is named with its category ("Arms Pivot scuff": the
    // type's row).
    std::string label = AutoTypeRow(t).undo_label;
    if (!part.empty()) label += ", " + part;
    return std::string(sens ? "RAV: Set auto sensitivity (" : "RAV: Set auto offset (") + label + ")";
}

// Antho 2026-10-12 (13-8): the sound keys of a type's rows (sound_auto_assign.h), each once.
std::vector<std::string> AutoSoundKeys(const std::vector<Block>& rows)
{
    std::vector<std::string> out;
    for (const Block& b : rows) {
        const std::string k = AutoSoundKeyOf(b);
        if (!k.empty() && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
    }
    return out;
}

// Story 10-8h: a sensitivity Detect raised (raised_from >= 0) is drawn in amber (13-14: the
// number field's own tone).
ImU32 RaisedTone(double raised_from)
{
    return raised_from >= 0.0 ? ui::kWarn : 0;
}

// A type's sensitivity (%) or offset (ms). On a detected type it edits the item's blocks as a
// rule field does (a preview while dragging, one undo point on release); else the section's own
// value, written by Detect. `raised_from` (story 10-8h, >= 0): Detect raised it (amber).
void AutoValueField(const char* id, AutoType t, bool sens, bool detected, double shown, float w, double raised_from = -1.0)
{
    const int    ti = static_cast<int>(t);
    const double step = 1.0;  // whole % and ms (the fields show no decimals)
    const char*  unit = sens ? "%" : "ms";
    if (detected) {
        NumberField(id, shown, step, 0, unit, w, AutoValueUndo(t, sens),
                    [t, sens](ItemRules& r, double v) { return SetAutoValue(r, t, sens, ClampAutoValue(sens, v)); },
                    RaisedTone(raised_from));
    } else {
        double& slot = sens ? g_auto_ui.type[ti].sens : g_auto_ui.type[ti].offset_ms;
        double  v = shown;
        if (ui::DragNumber(id, &v, step, 0, unit, w) != ui::DragNumberEvent::None) {
            // Story 10-8h: the type's one field sets every row.
            slot = ClampAutoValue(sens, v);
            for (AutoRowValue& r : g_auto_ui.type[ti].rows) (sens ? r.sens : r.offset_ms) = slot;
        }
    }
}

// Story 10-8h: one block's sensitivity or offset (the type's per-block rows).
void AutoBlockField(const char* id, AutoType t, const Block& b, bool sens, float w)
{
    const double      raised_from = sens ? b.sens_from : -1.0;
    const std::string type = b.auto_type;
    const char        side = b.auto_side;
    NumberField(id, sens ? b.sens : b.offset_ms, 1.0, 0, sens ? "%" : "ms", w, AutoValueUndo(t, sens, b.marker),
                [type, side, sens](ItemRules& r, double v) { return SetAutoBlockValue(r, type, side, sens, ClampAutoValue(sens, v)); },
                RaisedTone(raised_from));
}

// The sensitivity field's tooltip (story 10-8h: and where Detect raised it from).
void AutoSensTooltip(double raised_from)
{
    if (raised_from >= 0.0)
        ui::ItemTip("Raised by Detect from %.0f %%: it found no event there.\n"
                    "Sensitivity: higher finds more events, lower fewer (50 %% = the default).",
                    raised_from);
    else
        ui::ItemTip("Sensitivity: higher finds more events, lower fewer (50 %% = the default).");
}

const char* AutoTypeHint(AutoType t)
{
    return AutoTypeRow(t).hint;
}

// ---- Story 10-10e / 10-10f: the Smart Detection tab (mockup maquette-tagging-footer-reorg-v3) -------
// Every type is a two-zone chip (ui::SplitChip, the Assign chips' pill): its name ticks / unticks it, its
// ⚙ shows its settings in the strip under the list (and ticks it when it was not). The user's presets (a
// named set of ticks, kept on this PC across projects) sit above the search. Only the chip list takes the
// tab's free height and scrolls. Story 10-10f: the strip keeps one fixed, compact height (a header, four
// rows, the Sound row: the tallest type in its compact form) and never reserves empty room: the type's
// description fills the lines its settings leave free, and a type that needs more scrolls inside the strip.
// An event of a Smart Detection type selected on the timeline strip shows in the same strip (Event mode).

constexpr char kPrefAutoPresets[] = "tagging.auto_presets";

char g_auto_search[64] = {};    // the search box
std::vector<AutoPreset> g_auto_presets;
bool g_auto_presets_loaded = false;
int  g_preset_edit = -1;        // the preset the ⚙ menu / rename is about (-1: a new one)
bool g_preset_delete_ask = false;
bool g_preset_name_focus = false;
char g_preset_name[64] = {};

// The presets as stored; a bad value reads as none (never breaks the panel).
std::vector<AutoPreset>& AutoPresets()
{
    if (!g_auto_presets_loaded) {
        g_auto_presets_loaded = true;
        try {
            g_auto_presets = DecodeAutoPresets(LoadPrefString(kPrefAutoPresets));
        } catch (...) {
            g_auto_presets.clear();
        }
    }
    return g_auto_presets;
}

void SaveAutoPresets()
{
    try {
        SavePrefString(kPrefAutoPresets, EncodeAutoPresets(g_auto_presets));
    } catch (...) {
    }
}

// What the item's blocks say about one type: Detect's raise and the sides that found nothing.
struct AutoTypeState {
    std::vector<const Block*> blocks;
    bool                      differ = false;
    double                    raised_from = -1.0;
    std::string               raised_marker;
    std::string               none_parts;
};

AutoTypeState ReadAutoTypeState(const TaggingModel& m, const ItemRules& rules, AutoType t)
{
    AutoTypeState s;
    for (const Block& b : rules.blocks) {
        AutoKind k;
        if (!AutoBlockKind(b, &k, nullptr) || AutoTypeOfKind(k) != t) continue;
        if (!s.blocks.empty() && (b.sens != s.blocks[0]->sens || b.offset_ms != s.blocks[0]->offset_ms ||
                                  b.sens_from != s.blocks[0]->sens_from))
            s.differ = true;
        if (s.raised_from < 0.0 && b.sens_from >= 0.0) {
            s.raised_from = b.sens_from;
            s.raised_marker = b.marker;
        }
        if (AutoSearchedAt(m.auto_none, b)) s.none_parts += (s.none_parts.empty() ? "" : ", ") + b.marker;
        s.blocks.push_back(&b);
    }
    return s;
}

// Story 10-10f: the mockup's (i): a small circled "i" whose tooltip is `tip` (the type's whole description).
void InfoMark(const char* id, const char* tip)
{
    const float  s = ui::Dp(16.0f);
    const float  h = ImGui::GetFrameHeight();
    ImGui::InvisibleButton(id, ImVec2(s, h));
    const bool   hovered = ImGui::IsItemHovered();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 c(a.x + s * 0.5f, a.y + h * 0.5f);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    if (hovered) dl->AddCircleFilled(c, s * 0.5f - 0.5f, ui::kHover, 24);
    dl->AddCircle(c, s * 0.5f - 0.5f, ui::kStrokeStrong, 24, 1.0f);
    ImFont*      f = ui::FontSmall();
    const ImVec2 ts = ui::TextSizeIn(f, "i");
    ui::AddTextIn(dl, f, ImVec2(std::floor(c.x - ts.x * 0.5f), std::floor(c.y - ts.y * 0.5f)), hovered ? ui::kText : ui::kMuted, "i");
    ui::ItemTipText(tip);
}

// The rows a type's settings edit: the item's blocks of the type, or the blocks Detect would create
// (`differ`: their values are not all the same).
std::vector<Block> AutoTypeRows(const AutoTypeState& st, AutoType t, bool detected, bool* differ)
{
    const int          ti = static_cast<int>(t);
    std::vector<Block> rows;
    *differ = st.differ;
    if (detected) {
        for (const Block* b : st.blocks) rows.push_back(*b);
    } else {
        AutoSettings one = g_auto_ui;
        for (AutoTypeSettings& o : one.type) o.on = false;
        one.type[ti] = g_auto_ui.type[ti];
        one.type[ti].on = true;
        rows = AutoBlocks(one);
        for (size_t i = 1; i < rows.size(); ++i)
            if (rows[i].sens != rows[0].sens || rows[i].offset_ms != rows[0].offset_ms) *differ = true;
    }
    return rows;
}

// The frame rows a type's settings take in the strip under its header: Sensitivity / Offset, its per-side
// rows (while Per side is open), its own options. The description fills what they leave.
int CompactRowCount(AutoType t, bool split, size_t n_rows)
{
    const AutoTypeInfo& row = AutoTypeRow(t);
    int                 n = 1;
    if (split) n += static_cast<int>(n_rows);
    if (t == AutoType::Step) ++n;
    if (row.part_split) ++n;
    if (t == AutoType::Slide || t == AutoType::Pivot) ++n;
    if (!AutoMarkAtOptions(t).empty()) ++n;  // story 10-12e-3: the Marker at row
    if (t == AutoType::HandPivot) ++n;
    return n;
}

// The strip's header for a type: the mockup's accent ⚙ badge, the type's tick and name, its category, its (i)
// and hide.
void DrawStripTypeHeader(AutoType t)
{
    const int           ti = static_cast<int>(t);
    const AutoTypeInfo& row = AutoTypeRow(t);
    const float         badge = ui::Dp(18.0f);
    const float         fh = ImGui::GetFrameHeight();
    const ImVec2        bp = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(badge, fh));
    {
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        const ImVec2 c(bp.x + badge * 0.5f, bp.y + fh * 0.5f);
        dl->AddCircleFilled(c, badge * 0.5f, ui::kAccent);
        DrawToolGlyph(dl, ImVec2(c.x - ui::Dp(6.0f), c.y - ui::Dp(6.0f)), ui::Dp(12.0f), kToolGear, ui::kWhite);
    }
    ImGui::SameLine(0.0f, ui::Dp(7.0f));
    bool              on = g_auto_ui.type[ti].on;
    const std::string lbl = std::string(AutoTypeLabel(t)) + "##striptick";
    if (ui::Checkbox(lbl.c_str(), &on)) g_auto_ui.type[ti].on = on;
    ui::ItemTipText(on ? "Untick: Detect removes this type from the item." : "Tick: Detect adds this type to the item.");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ui::Caption(AutoCategoryLabel(row.category));
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - fh - sp - ui::Dp(16.0f)));
    InfoMark("##stripinfo", AutoTypeHint(t));
    ImGui::SameLine();
    if (ui::IconOnlyButton("##striphide", ToolIcon(kToolCrossSmall), "Hide the settings", fh)) g_auto_sel = -1;
}

// The strip's middle for a type, `mid_h` high (a child that scrolls when the type needs more): one note line
// when there is something to say, the description in the lines left free, Sensitivity / Offset (+ Per side),
// the per-side rows, the type's own options. Every option comes from the type's row.
void DrawStripTypeBody(const TaggingModel& m, const ItemRules& rules, AutoType t, float mid_h,
                       std::vector<Block>* rows_out)
{
    const AutoSettings& item = g_auto_seen;
    const int           ti = static_cast<int>(t);
    const AutoTypeInfo& row = AutoTypeRow(t);
    ImGuiStorage*       storage = ImGui::GetStateStorage();
    const bool          on = g_auto_ui.type[ti].on;
    const bool          detected = item.type[ti].on;
    const AutoTypeState st = ReadAutoTypeState(m, rules, t);
    bool                differ = false;
    std::vector<Block>  rows = AutoTypeRows(st, t, detected, &differ);
    const bool          can_split = rows.size() > 1;
    const ImGuiID       split_id = ImGui::GetID("##autosplit");
    const int           split_state = storage->GetInt(split_id, -1);  // -1: default (open when rows differ)
    const bool          split = can_split && (split_state < 0 ? differ : split_state == 1);
    auto row_list = [&rows](bool sens) {
        std::string out;
        char        buf[64];
        for (const Block& b : rows) {
            std::snprintf(buf, sizeof(buf), sens ? " %.0f %%" : " %.0f ms", sens ? b.sens : b.offset_ms);
            out += (out.empty() ? "" : ", ") + b.marker + buf;
        }
        return out;
    };
    // The note (Detect's raise or a part that found nothing, in amber; a type not ticked), before the
    // description.
    std::string note;
    ImU32       note_col = ui::kFaint;
    if (!on) {
        note = "Not ticked: Detect does not place it.";
    } else if (detected && !st.none_parts.empty()) {
        note = "No event up to 100 % (" + st.none_parts + ")";
        note_col = ui::kWarn;
    } else if (detected && st.raised_from >= 0.0 && !split) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), " (from %.0f %%): it found no event there.", st.raised_from);
        note = "Raised by Detect on " + st.raised_marker + buf;
        note_col = ui::kWarn;
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       fh = ImGui::GetFrameHeight();
    const float       lh = ImGui::GetTextLineHeight();
    float free_h = mid_h + style.ItemSpacing.y - static_cast<float>(CompactRowCount(t, split, rows.size())) * (fh + style.ItemSpacing.y);
    if (!note.empty()) {
        ui::FitText(note, note_col);
        if (note_col == ui::kWarn && !st.none_parts.empty())
            ui::ItemTip("Detect tried up to 100 %% and found nothing there: the value is unchanged.");
        free_h -= lh + style.ItemSpacing.y;
    }
    // The description fills the lines left (none when the settings take them all): its whole text on (i).
    const int lines = std::min(4, static_cast<int>(std::floor((free_h - style.ItemSpacing.y + 0.5f) / lh)));
    if (lines > 0) ui::ClampedText(AutoTypeHint(t), ui::kMuted, lines);

    const float fw = ui::Dp(40.0f);
    if (!on) ImGui::BeginDisabled();
    // Sensitivity / Offset, each caption with its field (a pair wraps as a whole), then Per side.
    {
        const double sens_v = rows.empty() ? g_auto_ui.type[ti].sens : rows[0].sens;
        const double off_v = rows.empty() ? g_auto_ui.type[ti].offset_ms : rows[0].offset_ms;
        const float  gap = style.ItemSpacing.x;
        ImGui::AlignTextToFramePadding();
        ui::Caption("Sensitivity");
        ImGui::SameLine();
        if (split) {
            ui::ToneText("per side", ui::kFaint);
        } else {
            AutoValueField("##sens", t, true, detected, sens_v, fw, detected ? st.raised_from : -1.0);
            if (differ)
                ui::ItemTip("%s\n%s", row_list(true).c_str(),
                            st.raised_from >= 0.0 ? "Raised by Detect on a row. An edit sets every row." : "An edit sets every row.");
            else
                AutoSensTooltip(detected ? st.raised_from : -1.0);
        }
        const float off_w = ui::TextWidth("Offset") + gap + ui::NumberFieldWidth(fw, "ms");
        if (ui::SameLineIfFits(off_w)) ImGui::SameLine(0.0f, ui::Dp(12.0f));
        ImGui::AlignTextToFramePadding();
        ui::Caption("Offset");
        ImGui::SameLine();
        if (split) {
            ui::ToneText("per side", ui::kFaint);
        } else {
            AutoValueField("##offset", t, false, detected, off_v, fw);
            if (differ) ui::ItemTip("%s\nAn edit sets every row.", row_list(false).c_str());
            else ui::ItemTip("Moves every marker of this type, in ms (+ = later).");
        }
        if (can_split) {
            if (ui::SameLineIfFits(ui::IconButtonWidth("Per side"))) ImGui::SameLine(0.0f, ui::Dp(12.0f));
            if (ui::IconButton(ToolIcon(split ? kToolFoldOpen : kToolFoldClosed), "Per side##autosplitbtn"))
                storage->SetInt(split_id, split ? 0 : 1);
            ui::ItemTipText(split ? "One sensitivity and offset for the whole type (an edit sets every row)."
                                  : "Sensitivity and offset per side or part.");
        }
    }
    const float lcol = ui::Dp(64.0f);
    // Per side: one row per block, labelled by its marker.
    if (split) {
        for (size_t bi = 0; bi < rows.size(); ++bi) {
            const Block& b = rows[bi];
            ImGui::PushID(static_cast<int>(bi));
            ui::LabelRowText(b.marker, ui::NumberFieldWidth(fw, "%"), lcol, ui::kMuted);
            for (int f = 0; f < 2; ++f) {
                const bool sens = f == 0;
                if (!sens) ImGui::SameLine();
                if (detected) {
                    AutoBlockField(sens ? "##bsens" : "##boffset", t, b, sens, fw);
                } else {
                    double v = sens ? b.sens : b.offset_ms;
                    if (ui::DragNumber(sens ? "##bsens" : "##boffset", &v, 1.0, 0, sens ? "%" : "ms", fw) != ui::DragNumberEvent::None)
                        SetAutoRowValue(g_auto_ui.type[ti], b.auto_type, b.auto_side, sens, ClampAutoValue(sens, v));
                }
                if (sens) AutoSensTooltip(b.sens_from);
                else ui::ItemTip("Moves this row's markers, in ms (+ = later).");
            }
            if (b.sens_from >= 0.0) {  // the mockup's "raised from 50" beside the row
                char buf[48];
                std::snprintf(buf, sizeof(buf), "raised from %.0f", b.sens_from);
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ui::FitText(buf, ui::kWarn);
            }
            ImGui::PopID();
        }
    }
    // The type's own options (each waits for Detect).
    if (t == AutoType::Step) {
        static const char* const kStepModes[] = {"Combined", "Separate"};
        ui::LabelRow("Parts", ui::Dp(120.0f), lcol);
        int sel = g_auto_ui.separate_steps ? 1 : 0;
        if (ui::Segmented("##stepmode", kStepModes, 2, &sel)) g_auto_ui.separate_steps = sel == 1;
        ui::ItemTip("Combined: one marker per landing (FS L / FS R).\nSeparate: the heel and the toe "
                    "each get theirs (Heel L, Toe L...).");
    }
    if (row.part_split) {
        // Story 10-9a-3: lift-off, jump, land, kick: each event on its part's block.
        static const char* const kPartModes[] = {"Combined", "Separate"};
        const char*              word = AutoKindRow(AutoKindsOf(t).front()).marker;
        ui::LabelRow("Parts", ui::Dp(120.0f), lcol);
        int               sel = g_auto_ui.separate_parts[ti] ? 1 : 0;
        const std::string id = std::string("##partmode") + std::to_string(ti);
        if (ui::Segmented(id.c_str(), kPartModes, 2, &sel)) g_auto_ui.separate_parts[ti] = sel == 1;
        ui::ItemTip("Combined: one marker per event (%s L / %s R).\nSeparate: on the part that %s "
                    "(%s Heel L, %s Toe L...).",
                    word, word,
                    t == AutoType::Land   ? "touches first"
                    : t == AutoType::Kick ? "is fastest"
                                          : "leaves last",
                    word, word);
    }
    if (t == AutoType::Slide || t == AutoType::Pivot) {
        // Story 10-8m: heel / toe separate scuffs, and Each part or Longest part while Separate.
        static const char* const kScuffModes[] = {"Combined", "Separate"};
        static const char* const kScuffParts[] = {"Each part", "Longest part"};
        ScuffParts& mode = t == AutoType::Slide ? g_auto_ui.slide_parts : g_auto_ui.pivot_parts;
        const char* word = t == AutoType::Slide ? "Slide" : "Pivot";
        ui::LabelRow("Parts", ui::Dp(120.0f), lcol);
        int sel = mode == ScuffParts::Combined ? 0 : 1;
        if (ui::Segmented(t == AutoType::Slide ? "##slidemode" : "##pivotmode", kScuffModes, 2, &sel))
            mode = sel == 0 ? ScuffParts::Combined : ScuffParts::EachPart;
        ui::ItemTip("Combined: one marker per scuff (%s L / %s R).\nSeparate: the heel and the toe "
                    "each get their block (%s Heel L, %s Toe L...).",
                    word, word, word, word);
        if (mode != ScuffParts::Combined) {
            if (ui::SameLineIfFits(ui::Dp(150.0f))) ImGui::SameLine();
            else ImGui::SetCursorPosX(ImGui::GetCursorPosX() + lcol);
            int part = mode == ScuffParts::Longest ? 1 : 0;
            if (ui::Segmented(t == AutoType::Slide ? "##slideparts" : "##pivotparts", kScuffParts, 2, &part))
                mode = part == 1 ? ScuffParts::Longest : ScuffParts::EachPart;
            ui::ItemTip("Each part: every part that scuffs gets its event (a whole-foot scuff gives a "
                        "heel and a toe one).\nLongest part: one event per scuff, on the part that "
                        "holds longest.");
        }
    }
    // Story 10-12e-3: one "Marker at" component for every card: the options its type row offers
    // (AutoMarkAtOptions: Stop for Punch, Peak / Start, Start & Stop), in a fixed order.
    if (const std::vector<AutoMarkAt> opts = AutoMarkAtOptions(t); !opts.empty()) {
        const char* labels[kAutoMarkAtCount] = {};
        std::string tip;
        int         sel = 0;
        const AutoMarkAt cur = AutoMarkAtOf(t, g_auto_ui);
        const bool       blow = AutoTypeRow(t).stop_mark;  // Punch: a blow's words
        // The marker the Stop names: the first Start kind the current settings make (Slide Heel in
        // Each part).
        std::string word = AutoKindRow(AutoKindsOf(t).front()).marker;
        {
            AutoSettings only = g_auto_ui;
            for (int i = 0; i < kAutoTypeCount; ++i) only.type[i].on = i == ti;
            SetAutoMarkAt(t, AutoMarkAt::StartStop, only);
            AutoKind k;
            const std::vector<Block> made = AutoBlocks(only);
            if (!made.empty() && AutoBlockKind(made.front(), &k, nullptr)) word = AutoKindRow(k).marker;
        }
        for (size_t i = 0; i < opts.size(); ++i) {
            labels[i] = AutoMarkAtLabel(opts[i]);
            if (opts[i] == cur) sel = static_cast<int>(i);
            if (!tip.empty()) tip += "\n";
            switch (opts[i]) {
            case AutoMarkAt::Stop:
                tip += "Stop: the marker where the arm stops (full extension, or the contact).";
                break;
            case AutoMarkAt::Peak:
                tip += blow ? "Peak: where the hand is fastest (a whoosh)."
                            : "Peak: the marker where the motion is fastest.";
                break;
            case AutoMarkAt::Start: tip += blow ? "Start: where the motion starts." : "Start: where it starts."; break;
            case AutoMarkAt::StartStop:
                tip += std::string("Start & Stop: where it starts, and \"") + word +
                       " Stop\" where it ends (a sound of its own).";
                break;
            }
        }
        ui::LabelRow("Marker at", ui::Dp(90.0f), lcol);
        const std::string id = std::string("##startmode") + std::to_string(ti);
        if (ui::Segmented(id.c_str(), labels, static_cast<int>(opts.size()), &sel) && sel >= 0 &&
            sel < static_cast<int>(opts.size()))
            SetAutoMarkAt(t, opts[static_cast<size_t>(sel)], g_auto_ui);
        ui::ItemTip("%s", tip.c_str());
    }
    if (t == AutoType::HandPivot) {
        // Story 10-8e: on, only a hand that came to rest with a grab pivots.
        bool after_grab = !g_auto_ui.hand_pivot_any;
        if (ui::Checkbox("Only after a Grab##handpivotgrab", &after_grab)) g_auto_ui.hand_pivot_any = !after_grab;
    }
    if (!on) ImGui::EndDisabled();
    if (rows_out) *rows_out = std::move(rows);
}

// The strip with no type shown and no event: how to show one (same height).
void DrawStripEmpty(float inner_h)
{
    const char* l1 = "Click a type's \xE2\x9A\x99 to see its settings";
    const char* l2 = "Click an event of a type on the timeline strip to see it here.";
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), (inner_h - 2.0f * lh) * 0.5f));
    for (const char* l : {l1, l2}) {
        const float w = ImGui::GetContentRegionAvail().x;
        const float tw = ImGui::CalcTextSize(l).x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (w - tw) * 0.5f));
        ui::FitText(l, l == l1 ? ui::kMuted : ui::kFaint);
    }
}

// The Sound row's height at the bottom of the strip: DrawAssignSummaryRow's (two lines when narrow, with its ↗),
// none while the project has no library (the row is not drawn). Measured at the tab's width (the strip's inner
// width is that less its 8 px padding each side): the strip's height and its rows use this one value.
float StripSoundRowHeight()
{
    if (!kWithSounds || GetSoundStore(nullptr).libraries.empty()) return 0.0f;  // release: no Sound row without the sounds
    const ImGuiStyle& st = ImGui::GetStyle();
    const float       fh = ImGui::GetFrameHeight();
    const bool        narrow = ImGui::GetContentRegionAvail().x - 2.0f * ui::Dp(8.0f) <
                        ImGui::CalcTextSize("Sound:").x + ui::Dp(6.0f) + ui::Dp(120.0f) +
                            ui::ButtonWidth("Assign...##assign") + ui::ControlH() + 2.0f * st.ItemSpacing.x;
    return narrow ? 2.0f * fh + st.ItemSpacing.y : fh;
}

// The strip's middle zone: a child `h` high with no padding, that scrolls only when its content needs more.
bool BeginStripMiddle(float h)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool open = ImGui::BeginChild("##stripmid", ImVec2(0.0f, std::max(1.0f, h)), ImGuiChildFlags_None);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    return open;
}

// Story 10-10f (the mockup's figure 3): the strip in Event mode, for an event of a Smart Detection type selected
// on the timeline strip: "‹ Jump › Event Jump L", Go to event, Suppress, ✕; its State / Time / Strength / Speed /
// Found by / Confidence; what it is; its own sounds (scrolling); the type's Sound row at the bottom.
void DrawStripEvent(const TaggingModel& m, const ItemRules& rules, const ShownEvent& e, float mid_h)
{
    const Block& blk = rules.blocks[static_cast<size_t>(e.block)];
    AutoKind     k = AutoKind::Step;
    const bool   known = AutoBlockKind(blk, &k, nullptr);
    const AutoType t = known ? AutoTypeOfKind(k) : AutoType::Step;
    const std::string rule = RuleTitle(blk);
    const float  fh = ImGui::GetFrameHeight();
    const float  sp = ImGui::GetStyle().ItemSpacing.x;
    // Header.
    {
        const std::string back = std::string("< ") + AutoTypeLabel(t) + "##stripevback";
        if (ui::LinkButton(back.c_str(), ui::kMuted)) {
            ClearEventSelection();
            g_auto_sel = static_cast<int>(t);
        }
        ui::ItemTip("Back to the %s settings", AutoTypeLabel(t));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ui::Caption(">");
        ImGui::SameLine();
        const char* dk = ShortcutKeyLabel(kShortcutTagDelEvent);
        const std::string act = std::string(EventActionWord(e)) + "##stripevact";
        const ImVec2 p = ImGui::GetCursorScreenPos();
        // Review 10-10f: on a narrow panel "Go to event" shortens to "Go" (its tooltip says it), so the
        // buttons never run past the strip's edge.
        const float row_end = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const char* go = "Go to event##stripevgo";
        float right_w = ui::ButtonWidth(go) + ui::ButtonWidth(act.c_str()) + fh + 2.0f * sp;
        if (row_end - right_w - sp - (p.x + ui::Dp(12.0f)) < ui::Dp(40.0f)) {
            go = "Go##stripevgo";
            right_w = ui::ButtonWidth(go) + ui::ButtonWidth(act.c_str()) + fh + 2.0f * sp;
        }
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        dl->AddCircleFilled(ImVec2(p.x + ui::Dp(4.0f), p.y + fh * 0.5f), ui::Dp(4.0f), RuleColor(blk), 12);
        const float name_x = p.x + ui::Dp(12.0f);
        const float name_end = row_end - right_w - sp;
        ImGui::Dummy(ImVec2(std::max(1.0f, name_end - p.x), fh));
        ui::EllipsisTextTip(dl, ImVec2(name_x, p.y + (fh - ImGui::GetTextLineHeight()) * 0.5f), name_end, ui::kText,
                            "Event " + rule);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - right_w + sp));
        EventGoButton(m, e, go);
        if (go[2] == '#') ui::ItemTipText("Go to event (the playhead to it)");
        ImGui::SameLine();
        EventActionButton(m, e, act.c_str(), dk);
        ImGui::SameLine();
        if (ui::IconOnlyButton("##stripevclose", ToolIcon(kToolCrossSmall), "Close the event", fh)) {
            ClearEventSelection();
            g_auto_sel = -1;
        }
    }
    if (BeginStripMiddle(mid_h)) {
        const EventFacts f = ReadEventFacts(m, rules, e);
        if (ImGui::BeginTable("##stripevkv", 4, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("k1", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("v1", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("k2", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("v2", ImGuiTableColumnFlags_WidthStretch);
            auto key = [](const char* text) {
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ui::Caption(text);
            };
            auto value = [](const std::string& text, ImU32 col = ui::kText) {
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ui::FitText(text, col);
            };
            key("State");
            value(f.state);
            key("Time");
            ImGui::TableNextColumn();
            EventTimeField(m, e, rule, ui::Dp(70.0f));
            {
                double     pt = 0.0;
                const bool on_tl = FirstPassProjectTime(m.map, e.t, &pt);
                char       tl[48];
                if (on_tl) FormatTime(pt, tl, sizeof(tl));
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                ui::FitText(on_tl ? std::string(RAV_DOT " at ") + tl : std::string(RAV_DOT " not written"), ui::kMuted);
            }
            if (f.values) {
                key("Strength");
                value(f.strength);
                key("Speed");
                value(f.speed);
            }
            if (!f.found_by.empty() || f.confidence) {
                key("Found by");
                value(f.found_by.empty() ? std::string("-") : f.found_by);
                if (!f.found_by.empty()) ui::ItemTipText(kFoundByTip);
                key("Confidence");
                value(f.confidence ? f.conf : std::string("-"), f.doubt ? ui::kWarn : ui::kText);
                if (f.confidence) ui::ItemTipText(f.conf_tip.c_str());
            }
            ImGui::EndTable();
        }
        std::string hint = f.hint;
        hint += std::string(" < ") + AutoTypeLabel(t) + " shows the type's settings.";
        ui::ClampedText(hint.c_str(), ui::kMuted, 2);
        // Epic 13 (D20): the event's own sounds (13-8), below (the strip scrolls to them). Release: with the sounds only.
        if constexpr (kWithSounds) DrawEventSoundSection(SoundContextOf(m, rules, e.block), e);
    }
    ImGui::EndChild();
}

// The strip (variant B), `strip_h` high: the selected type's compact settings, an event of a type (Event mode),
// or how to show one.
void DrawAutoStrip(const TaggingModel& m, const ItemRules& rules, float strip_h, float sound_h)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::kRaised);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::kStrokeStrong);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::Dp(7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Dp(8.0f), ui::Dp(6.0f)));
    const bool open = ImGui::BeginChild("##autostrip", ImVec2(0.0f, strip_h), ImGuiChildFlags_Borders,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (open) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, ui::Dp(4.0f)));
        const ImGuiStyle& st = ImGui::GetStyle();
        const float       fh = ImGui::GetFrameHeight();
        const float       inner_h = strip_h - 2.0f * ui::Dp(6.0f);
        const float       mid_h = inner_h - fh - st.ItemSpacing.y - (sound_h > 0.0f ? sound_h + st.ItemSpacing.y : 0.0f);
        const ShownEvent* ev = SelectedEvent(m);
        const bool        auto_ev = ev && ev->block >= 0 && ev->block < static_cast<int>(rules.blocks.size()) &&
                             IsAutoBlock(rules.blocks[static_cast<size_t>(ev->block)]);
        if (g_auto_sel >= kAutoTypeCount) g_auto_sel = -1;
        std::vector<std::string> keys;
        bool                     sound_on = true;
        if (auto_ev) {
            ImGui::PushID("##stripev");
            DrawStripEvent(m, rules, *ev, mid_h);
            ImGui::PopID();
            keys = AutoSoundKeys({rules.blocks[static_cast<size_t>(ev->block)]});
        } else if (g_auto_sel >= 0) {
            const AutoType t = static_cast<AutoType>(g_auto_sel);
            ImGui::PushID(g_auto_sel);
            DrawStripTypeHeader(t);
            std::vector<Block> rows;
            if (BeginStripMiddle(mid_h)) DrawStripTypeBody(m, rules, t, mid_h, &rows);
            ImGui::EndChild();
            ImGui::PopID();
            keys = AutoSoundKeys(rows);
            sound_on = g_auto_ui.type[g_auto_sel].on;
        } else {
            DrawStripEmpty(inner_h);
        }
        // The Sound row, pinned at the bottom of the strip (the same place for every type and event).
        if (kWithSounds && !keys.empty() && sound_h > 0.0f) {
            ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ui::Dp(6.0f) + inner_h - sound_h));
            if (!sound_on) ImGui::BeginDisabled();
            DrawAutoSoundRow(m.item, rules, keys);
            if (!sound_on) ImGui::EndDisabled();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
}

// The strip's height: its header, four rows and the Sound row (`sound_h`: StripSoundRowHeight at the tab's
// width; the tallest type in its compact form).
float AutoStripHeight(float sound_h)
{
    const float fh = ImGui::GetFrameHeight();
    const float gap = ui::Dp(4.0f);
    return std::floor(2.0f * ui::Dp(6.0f) + fh + gap + 4.0f * fh + 3.0f * gap + (sound_h > 0.0f ? gap + sound_h : 0.0f));
}

// The presets row: + Preset first (it never moves), then the user's presets.
void DrawAutoPresetsRow()
{
    std::vector<AutoPreset>& presets = AutoPresets();
    int                      on_count = 0;
    for (const AutoTypeSettings& t : g_auto_ui.type) on_count += t.on ? 1 : 0;
    bool       open_name = false;
    const bool full = static_cast<int>(presets.size()) >= kAutoPresetMax;
    if (full) ImGui::BeginDisabled();
    if (ui::AddButton("+ Preset##autonewpreset", ImVec2(0.0f, 0.0f), nullptr, /*pill=*/true)) {  // .tchip.plus
        g_preset_edit = -1;
        g_preset_name[0] = '\0';
        open_name = true;
    }
    if (full) ImGui::EndDisabled();
    if (full)
        ui::ItemTipText("You have the most presets kept (64): delete one (its gear) to make another.");
    else
        ui::ItemTip("A preset of the %d type%s ticked now: it asks its name.\nYour presets are kept on this "
                    "PC, in every project.",
                    on_count, on_count == 1 ? "" : "s");
    if (presets.empty()) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ui::FitText("Tick types, then + Preset to keep them as a button.", ui::kFaint);
    }
    bool open_gear = false;
    for (size_t i = 0; i < presets.size(); ++i) {
        const AutoPreset& p = presets[i];
        const std::string lbl = p.name + "##autopreset" + std::to_string(i);
        const float lmax = ui::Dp(140.0f);  // the mockup's .preset .lbl max-width
        ui::SameLineIfFits(ui::SplitChipWidth(lbl.c_str(), false, lmax));
        const ui::SplitChipClick c = ui::SplitChip(lbl.c_str(), ToolIcon(kToolGear), AutoPresetMatches(p, g_auto_ui),
                                                   g_preset_edit == static_cast<int>(i) && ImGui::IsPopupOpen("##autopresetgear"),
                                                   false, false, lmax);
        if (c.main_hovered) {
            std::string list;
            for (AutoType t : p.types) list += (list.empty() ? "" : ", ") + std::string(AutoTypeRow(t).undo_label);
            if (list.empty()) list = "no type";
            ui::ItemTip("Ticks exactly: %s\n(unticks the others; Detect places them)", list.c_str());
        } else if (c.gear_hovered) {
            ui::ItemTipText("Rename, store the current ticks, delete.");
        }
        // A preset is a set of ticks: applying it ticks exactly its types, which wait for Detect
        // like a tick by hand (Detect writes them in one undo point).
        if (c.main) ApplyAutoPreset(p, g_auto_ui);
        if (c.gear) {
            g_preset_edit = static_cast<int>(i);
            g_preset_delete_ask = false;
            open_gear = true;
        }
    }
    if (open_gear) ImGui::OpenPopup("##autopresetgear");
    if (ui::BeginMenuPopup("##autopresetgear")) {
        if (g_preset_edit < 0 || g_preset_edit >= static_cast<int>(presets.size())) {
            ImGui::CloseCurrentPopup();
        } else if (g_preset_delete_ask) {
            ui::ToneText("Delete \"" + presets[static_cast<size_t>(g_preset_edit)].name + "\"? (every project)", ui::kText);
            if (ui::SolidButton("Cancel##presetdelno")) g_preset_delete_ask = false;
            ImGui::SameLine();
            if (ui::ConfirmButton("Delete##presetdelyes")) {
                presets.erase(presets.begin() + g_preset_edit);
                SaveAutoPresets();
                g_preset_edit = -1;
                g_preset_delete_ask = false;
                ImGui::CloseCurrentPopup();
            }
        } else {
            AutoPreset& p = presets[static_cast<size_t>(g_preset_edit)];
            char        hint[32];
            std::snprintf(hint, sizeof(hint), "%d ticked", on_count);
            {
                char n[32];
                std::snprintf(n, sizeof(n), " \xC2\xB7 %d type%s", static_cast<int>(p.types.size()), p.types.size() == 1 ? "" : "s");
                ui::ToneText(p.name + n, ui::kFaint);  // the mockup's menu title
            }
            if (ui::MenuEntry("Rename...")) {
                std::snprintf(g_preset_name, sizeof(g_preset_name), "%s", p.name.c_str());
                open_name = true;
            }
            if (ui::MenuEntry("Store current ticks", hint)) {
                p = AutoPresetFromTicks(p.name, g_auto_ui);
                SaveAutoPresets();
            }
            ImGui::Separator();
            if (ImGui::Selectable("Delete...", false, ImGuiSelectableFlags_NoAutoClosePopups)) g_preset_delete_ask = true;
        }
        ui::EndMenuPopup();
    }
    if (open_name) {
        g_preset_name_focus = true;
        ImGui::OpenPopup("##autopresetname");
    }
    if (ui::BeginMenuPopup("##autopresetname")) {
        const bool renaming = g_preset_edit >= 0 && g_preset_edit < static_cast<int>(presets.size());
        char       title[64];
        if (renaming) std::snprintf(title, sizeof(title), "Rename the preset");
        else std::snprintf(title, sizeof(title), "New preset: the %d type%s ticked now", on_count, on_count == 1 ? "" : "s");
        ui::ToneText(title, ui::kFaint);
        if (g_preset_name_focus) {
            ImGui::SetKeyboardFocusHere();
            g_preset_name_focus = false;
        }
        const bool enter = ui::RenameField("##presetname", g_preset_name, sizeof(g_preset_name), ui::Dp(200.0f),
                                           ImGuiInputTextFlags_EnterReturnsTrue, "Name, then Enter");
        if (ui::SolidButton("Cancel##presetnameno")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        const std::string name = CleanAutoPresetName(g_preset_name);
        if (name.empty()) ImGui::BeginDisabled();
        const bool ok = ui::PrimaryButton(renaming ? "Rename##presetnameok" : "Create##presetnameok");
        if (name.empty()) ImGui::EndDisabled();
        if ((ok || enter) && !name.empty()) {
            if (renaming) {
                presets[static_cast<size_t>(g_preset_edit)].name = name;
            } else if (static_cast<int>(presets.size()) < kAutoPresetMax) {
                presets.push_back(AutoPresetFromTicks(name, g_auto_ui));
            }
            SaveAutoPresets();
            g_preset_edit = -1;
            ImGui::CloseCurrentPopup();
        }
        ui::EndMenuPopup();
    }
}


// The search, its clear button, then "Is looping" (story 10-8i: a setting of the item, one undo point).
void DrawAutoSearch(const TaggingModel& m, const ItemRules& rules)
{
    const float fh = ImGui::GetFrameHeight();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    {
        // The mockup's magnifier before the field (drawn: the default font has no symbol).
        const float  s = ui::Dp(14.0f);
        const float  h = ui::FieldH();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(s, h));
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        const ImVec2 c(p.x + s * 0.42f, p.y + h * 0.5f - s * 0.08f);
        const float  r = s * 0.28f;
        dl->AddCircle(c, r, ui::kFaint, 0, ui::Dp(1.5f));
        dl->AddLine(ImVec2(c.x + r * 0.72f, c.y + r * 0.72f), ImVec2(c.x + s * 0.48f, c.y + s * 0.48f), ui::kFaint, ui::Dp(1.5f));
        ImGui::SameLine(0.0f, ui::Dp(4.0f));
    }
    const float loop_w = ui::Dp(14.0f) + ui::Dp(6.0f) + ui::TextWidth("Is looping");
    const float w = std::max(ui::Dp(40.0f), ImGui::GetContentRegionAvail().x - fh - loop_w - 2.0f * gap - ui::Dp(4.0f));
    ui::TextField("##autosearch", "Search a type (step, clap, pivot...)", g_auto_search, sizeof(g_auto_search), w,
                  ImGuiInputTextFlags_EscapeClearsAll);
    ImGui::SameLine();
    if (g_auto_search[0]) {
        if (ui::IconOnlyButton("##autosearchclear", ToolIcon(kToolCrossSmall), "Clear the search", fh)) g_auto_search[0] = '\0';
    } else {
        ImGui::Dummy(ImVec2(fh, fh));
    }
    ImGui::SameLine(0.0f, gap + ui::Dp(4.0f));
    bool loop = rules.clip.loop;
    if (ui::Checkbox("Is looping##autoloop", &loop)) Later([loop, item = m.item]() { TaggingSetLooping(loop, item); });
    ui::ItemTip("The animation loops: its end continues into its start.\nSmart Detection reads the "
                "motion as a cycle, so a contact, step, grab or release\nthat crosses the loop point "
                "is found whole. Saved on the item.");
}

// The messages about the ticked types (bones missing, nothing detected), at the top of the chip list (the
// tab's scrolling part). True when there is one (the tab's amber dot).
bool AutoMessages(const TaggingModel& m, bool draw)
{
    bool any = false;
    if (m.file_loaded && !m.bone_names.empty()) {
        std::vector<std::string> miss;
        for (int ti = 0; ti < kAutoTypeCount; ++ti) {
            if (!g_auto_ui.type[ti].on) continue;
            // Story 10-8m: `separate` is the type's own mode.
            const bool separate = AutoTypeSeparate(static_cast<AutoType>(ti), g_auto_ui);
            for (const std::string& r : AutoMissingParts(static_cast<AutoType>(ti), separate, m.role_to_bone))
                if (std::find(miss.begin(), miss.end(), r) == miss.end()) miss.push_back(r);
        }
        if (!miss.empty()) {
            any = true;
            std::string line = "Smart Detection: no bone for ";
            for (size_t i = 0; i < miss.size(); ++i) line += (i ? ", " : "") + miss[i];
            line += ". Their events are skipped: map them in Roles.";
            if (draw) ui::ToneText(line, ui::kBadInk, /*wrap=*/true);
        }
    }
    if (!m.auto_error.empty()) {
        any = true;
        if (draw) ui::ToneText("Nothing detected: " + m.auto_error + ".", ui::kMuted, /*wrap=*/true);
    }
    return any;
}

// The chip list, `list_h` high (the only part of the tab that scrolls): the messages, then per category its
// caption, ticked count and an untick-all x, then its chips (common types first, in bold). A chip that does not
// match the search is faded in place.
void DrawAutoChipList(const TaggingModel& m, const ItemRules& rules, float list_h)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::kBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::kStroke);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::Dp(7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Dp(6.0f), ui::Dp(4.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui::Dp(4.0f), ui::Dp(4.0f)));
    if (ImGui::BeginChild("##autochips", ImVec2(0.0f, list_h), ImGuiChildFlags_Borders)) {
        AutoMessages(m, /*draw=*/true);  // story 10-10f: at the top of the tab's scrolling part
        const AutoSettings& item = g_auto_seen;
        for (int c = 0; c < kAutoCategoryCount; ++c) {
            const AutoCategory          cat = static_cast<AutoCategory>(c);
            const std::vector<AutoType> types = AutoPickerOrder(cat);
            if (types.empty()) continue;
            ImGui::PushID(1000 + c);
            // Caption row.
            {
                const float  fh = ImGui::GetFrameHeight();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float  w = ImGui::GetContentRegionAvail().x;
                ImDrawList*  dl = ImGui::GetWindowDrawList();
                std::string  label = AutoCategoryLabel(cat);
                for (char& ch : label) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                const int n = AutoCategoryOnCount(g_auto_ui, cat);
                char      cnt[32];
                std::snprintf(cnt, sizeof(cnt), "%d / %d", n, static_cast<int>(types.size()));
                float x = p.x;
                {
                    ui::FontScope f(ui::FontRole::CaptionBold);
                    const float ty = p.y + (fh - ImGui::GetTextLineHeight()) * 0.5f;
                    dl->AddText(ImVec2(x, ty), ui::kMuted, label.c_str());
                    x += ImGui::CalcTextSize(label.c_str()).x + ui::Dp(6.0f);
                }
                {
                    ui::FontScope f(ui::FontRole::Small);
                    const float ty = p.y + (fh - ImGui::GetTextLineHeight()) * 0.5f;
                    dl->AddText(ImVec2(x, ty), ui::kFaint, cnt);
                    x += ImGui::CalcTextSize(cnt).x + ui::Dp(8.0f);
                }
                const float rule_end = p.x + w - fh - ui::Dp(6.0f);
                if (rule_end > x) dl->AddLine(ImVec2(x, std::floor(p.y + fh * 0.5f) + 0.5f), ImVec2(rule_end, std::floor(p.y + fh * 0.5f) + 0.5f), ui::kStroke);
                ImGui::Dummy(ImVec2(std::max(1.0f, w - fh - ui::Dp(4.0f)), fh));
                ImGui::SameLine(0.0f, ui::Dp(4.0f));
                if (n == 0) ImGui::BeginDisabled();
                std::string tip = std::string("Untick every ") + AutoCategoryLabel(cat) + " type (Detect removes them).";
                if (ui::IconOnlyButton("##untick", ToolIcon(kToolCrossSmall), tip.c_str(), fh)) UntickAutoCategory(g_auto_ui, cat);
                if (n == 0) ImGui::EndDisabled();
            }
            for (size_t i = 0; i < types.size(); ++i) {
                const AutoType t = types[i];
                const int      ti = static_cast<int>(t);
                const bool     on = g_auto_ui.type[ti].on;
                const bool     common = AutoTypeCommon(t);
                const bool     match = AutoTypeMatches(t, g_auto_search);
                // Detect raised its sensitivity, or found nothing up to 100 % (an amber dot on the ⚙).
                bool flag = false;
                if (item.type[ti].on && on) {
                    const AutoTypeState st = ReadAutoTypeState(m, rules, t);
                    flag = st.raised_from >= 0.0 || !st.none_parts.empty();
                }
                const std::string lbl = std::string(AutoTypeLabel(t)) + "##chip" + std::to_string(ti);
                if (i > 0) ui::SameLineIfFits(ui::SplitChipWidth(lbl.c_str(), common));
                if (!match) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.28f);
                const ui::SplitChipClick ck = ui::SplitChip(lbl.c_str(), ToolIcon(kToolGear), on, g_auto_sel == ti, flag, common);
                if (!match) ImGui::PopStyleVar();
                if (ck.main_hovered) {
                    ui::ItemTip("%s\n%s", AutoTypeHint(t), on ? "Click: untick (Detect removes it)." : "Click: tick (Detect adds it).");
                } else if (ck.gear_hovered) {
                    ui::ItemTip("%s%s", g_auto_sel == ti ? "Its settings are shown below (click to hide)."
                                        : on            ? "Show its settings below."
                                                        : "Tick it and show its settings below.",
                                flag ? "\nDetect raised its sensitivity or found nothing up to 100 %." : "");
                }
                if (ck.main) g_auto_ui.type[ti].on = !on;
                if (ck.gear) {
                    ClearEventSelection();  // 10-10f: the strip shows the type, not an event
                    // Antho 2026-10-21: the ⚙ of an unticked type ticks it too.
                    if (!on) {
                        g_auto_ui.type[ti].on = true;
                        g_auto_sel = ti;
                    } else {
                        g_auto_sel = g_auto_sel == ti ? -1 : ti;
                    }
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

// True when a ticked, detected type has a note for the user (Detect raised its sensitivity, or found nothing up
// to 100 %), or a message waits: the Smart Detection tab's amber dot.
bool AutoTabFlag(const TaggingModel& m, const ItemRules& rules)
{
    if (AutoMessages(m, /*draw=*/false)) return true;
    for (int ti = 0; ti < kAutoTypeCount; ++ti) {
        if (!g_auto_seen.type[ti].on || !g_auto_ui.type[ti].on) continue;
        const AutoTypeState st = ReadAutoTypeState(m, rules, static_cast<AutoType>(ti));
        if (st.raised_from >= 0.0 || !st.none_parts.empty()) return true;
    }
    return false;
}

// Story 10-10f: the Smart Detection tab, the whole height of its body: presets, search + Is looping, the chip
// list (the free height), the strip.
void DrawSmartTab(const TaggingModel& m, const ItemRules& rules)
{
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
    DrawAutoPresetsRow();
    DrawAutoSearch(m, rules);
    const float fh = ImGui::GetFrameHeight();
    const float sound_h = StripSoundRowHeight();
    const float strip_h = AutoStripHeight(sound_h);
    const float min_h = 2.0f * fh + ui::Dp(16.0f);  // a caption and a chip row
    const float list_h = std::floor(std::max(min_h, ImGui::GetContentRegionAvail().y - strip_h - ImGui::GetStyle().ItemSpacing.y));
    DrawAutoChipList(m, rules, list_h);
    DrawAutoStrip(m, rules, strip_h, sound_h);
}

// Detect, the footer's first button (`w` wide): lit while a tick or a mode waits for it.
void DrawAutoDetect(const TaggingModel& m, const ItemRules& rules, float w)
{
    const AutoSettings& item = g_auto_seen;
    // Detect: lit while a tick or Separate / Combined waits for it.
    const bool pending = AutoPending(g_auto_ui, item);
    // Story 10-8h: also lit when a ticked block that can run found no event and was not
    // searched in this session (Detect raises its sensitivity).
    bool search_waiting = false;
    if (m.detected && m.auto_error.empty())
        for (size_t i = 0; i < rules.blocks.size() && i < m.trace.blocks.size() && !search_waiting; ++i) {
            const Block& b = rules.blocks[i];
            if (!IsActiveAutoBlock(b) || AutoBlockPartMissing(b, m.role_to_bone) || !m.trace.blocks[i].events.empty())
                continue;
            if (!AutoSearchedAt(m.auto_searched, b))
                search_waiting = true;
        }
    const bool lit = pending || search_waiting;
    const bool can = lit && m.item && m.file_loaded;
    if (!can) ImGui::BeginDisabled();
    const bool clicked = lit ? ui::PrimaryButton("Detect##autodetect", ImVec2(w, 0.0f))
                             : ui::SolidButton("Detect##autodetect", ImVec2(w, 0.0f));
    if (!can) ImGui::EndDisabled();
    ui::ItemTipText(pending ? "Adds the ticked types to this item and removes the unticked ones (one undo "
                              "point).\nYour corrections stay, except on a type you untick.\n"
                              "A side or part that finds no event gets the lowest sensitivity that finds one."
                    : search_waiting
                        ? "A ticked type finds no event on a side or part: Detect raises its sensitivity\n"
                          "to the lowest that finds one, up to 100 % (one undo point)."
                        : "Tick or untick a type, or switch Combined / Separate or Only after a Grab, then Detect.\n"
                          "Sensitivity and offset of a detected type apply at once.");
    if (clicked) {
        const AutoSettings s = g_auto_ui;
        ClearEventSelection();
        // The selection follows its block (Detect removes and adds blocks); a removed one falls
        // back to the first rule, else nothing.
        std::vector<Block>     after = rules.blocks;
        const std::vector<int> map = ApplyAutoSettings(after, s);
        const int              old_sel = g_sel;
        g_sel = (old_sel >= 0 && old_sel < static_cast<int>(map.size())) ? map[static_cast<size_t>(old_sel)] : -1;
        if (g_sel < 0) g_sel = FirstRuleIndex(after);
        Later([s]() { TaggingDetectAuto(s); });
    }
}

// One button per preset, each loading it on the current item (a shortcut: rules can also be
// built by hand with + Rule).
void DrawPresetButtons()
{
    const std::vector<PresetInfo>& presets = CachedPresets();
    if (presets.empty()) ui::SubText("No preset found.");
    for (const PresetInfo& p : presets) {
        ImGui::PushID(p.id.c_str());
        const std::string label = p.name + (p.factory ? "  (factory)" : "");
        if (ui::SolidButton(label.c_str(), ImVec2(-1.0f, 0.0f))) {
            const std::string id = p.id;
            Later([id]() { TaggingLoadPreset(id); });
        }
        ImGui::PopID();
    }
}

void DrawInspector(const ItemRules& rules)
{
    const int nb = static_cast<int>(rules.blocks.size());
    if (std::none_of(rules.blocks.begin(), rules.blocks.end(), [](const Block& x) { return !IsAutoBlock(x); })) {
        ui::SubText("No rule. Add one (+ Rule) and pick its bone and signal, or start from a preset:");
        ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
        DrawPresetButtons();
        return;
    }
    // Story 10-4: the inspector shows the selected event of a rule, when there is one (10-10f: an event of a
    // Smart Detection type shows in that tab's strip).
    {
        const TaggingModel& m = GetTaggingModel();
        const ShownEvent* ev = SelectedEvent(m);
        if (ev && ev->block >= 0 && ev->block < nb && !IsAutoBlock(rules.blocks[static_cast<size_t>(ev->block)])) {
            DrawEventInspector(m, rules, *ev);
            return;
        }
    }
    if (g_sel < 0 || g_sel >= nb) {
        ui::SubText("Click a rule to see its settings.");
        return;
    }
    const int b = g_sel;
    const Block& blk = rules.blocks[static_cast<size_t>(b)];
    const std::string rule = RuleTitle(blk);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fh = ImGui::GetFrameHeight();

    // Colour dot + marker name.
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##swatch", ImVec2(fh, fh))) ImGui::OpenPopup("##palette");
        dl->AddCircleFilled(ImVec2(p.x + fh * 0.5f, p.y + fh * 0.5f), fh * 0.32f, FromRecordColor(blk.color), 16);
        if (ImGui::IsItemHovered()) dl->AddCircle(ImVec2(p.x + fh * 0.5f, p.y + fh * 0.5f), fh * 0.40f, ui::kStrokeStrong, 16, 1.5f);
        ui::ItemTip("Marker colour");
        // 13-14: the theme's colour dots (G-12) in a menu popup.
        if (ui::BeginMenuPopup("##palette")) {
            int picked = -1;
            if (ui::SwatchPalette("##rulecols", ui::kCurvePalette, 8, FromRecordColor(blk.color), &picked) && picked >= 0) {
                const uint32_t rc = ToRecordColor(ui::kCurvePalette[picked]);
                if (rc != blk.color)
                    Edit("RAV: Rule colour (" + rule + ")", [b, rc](ItemRules& r) {
                        Block* x = BlockAt(r, b);
                        if (!x) return false;
                        x->color = rc;
                        return true;
                    });
            }
            ui::EndMenuPopup();
        }
        ImGui::SameLine();
        // The field shows the saved name whenever it is not being typed into. While it is,
        // the buffer stays the typed text of the rule it was opened on (g_name_block), even if
        // another rule gets selected meanwhile: the name is written to that rule.
        if (!g_name_active) {
            std::snprintf(g_name_buf, sizeof(g_name_buf), "%s", blk.marker.c_str());
            g_name_block = b;
            g_name_item = GetTaggingModel().item;
        }
        ui::TextField("##markername", nullptr, g_name_buf, sizeof(g_name_buf));  // the room left
        g_name_active = ImGui::IsItemActive();
        ui::ItemTip("The marker's name on the timeline");
        if (ImGui::IsItemDeactivatedAfterEdit() && !ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            const std::string name = g_name_buf;
            const int nb = g_name_block;
            const Block* target = (nb >= 0 && nb < static_cast<int>(rules.blocks.size()) && g_name_item == GetTaggingModel().item)
                                      ? &rules.blocks[static_cast<size_t>(nb)]
                                      : nullptr;
            if (target && name != target->marker)
                Edit("RAV: Rename rule (" + RuleTitle(*target) + ")",
                     [nb, name](ItemRules& r) {
                         Block* x = BlockAt(r, nb);
                         if (!x) return false;
                         x->marker = name;
                         return true;
                     },
                     g_name_item);
        }
    }

    // Story 10-8b: an auto block (its row clicked on the strip) has no condition to edit: its marker name and
    // colour above, its sound below (10-10f: its type's settings are in the Smart Detection tab).
    if (IsAutoBlock(blk)) {
        ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
        ui::SubText("A Smart Detection row: its type's settings are in the Smart Detection tab.");
        if constexpr (kWithSounds) DrawRuleSoundSection(SoundContextOf(GetTaggingModel(), rules, b));  // release: with the sounds only
        return;
    }

    // When all of these hold.
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));
    ui::Caption("When all of these hold");
    for (int c = 0; c < static_cast<int>(blk.conditions.size()); ++c) ConditionEditor(blk, b, c);
    if (ui::AddButton("+ AND condition")) {
        Edit("RAV: Add condition (" + rule + ")", [b](ItemRules& r) {
            Block* x = BlockAt(r, b);
            if (!x) return false;
            x->conditions.push_back(DefaultCondition());
            return true;
        });
    }

    // Place the marker at [the start | the highest point | the lowest point] of [signal].
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(6.0f)));
    ui::Caption("Place the marker");
    // 10-3 fb-2: the same label column and chip edge as the condition cards (decision A).
    const float sx0 = ImGui::GetCursorScreenPos().x + kCardPad;
    const float sx1 = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - kCardPad;
    {
        const Placement pl = PlacementOf(blk);
        Sentence sen = InspectorSentence(sx0, sx1);
        SentenceRow(sen, "at");
        ui::SentenceChip(sen, ChipWidth(PlacementLabel(pl), 80.0f));
        if (BeginSentenceChip(sen, "##place", PlacementLabel(pl), 80.0f)) {
            for (Placement q : kPlacementChoices)
                if (ImGui::Selectable(PlacementLabel(q), q == pl) && q != pl) {
                    const int of = blk.peak_condition;
                    Edit("RAV: Marker placement (" + rule + ")", [b, q, of](ItemRules& r) {
                        Block* x = BlockAt(r, b);
                        if (!x) return false;
                        SetPlacement(*x, q, of);
                        return true;
                    });
                }
            ui::EndChipCombo();
        }
        SentenceRow(sen, "of");
        if (pl == Placement::Start) {
            ui::SentenceChip(sen, ImGui::CalcTextSize("the match").x);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("the match");
        } else {
            const int of = std::min(std::max(0, blk.peak_condition), static_cast<int>(blk.conditions.size()) - 1);
            const std::string cur =
                of >= 0 ? SignalName(blk.conditions[static_cast<size_t>(of)].signal,
                                     SignalBoneLabel(blk.conditions[static_cast<size_t>(of)].signal))
                        : std::string("?");
            ui::SentenceChip(sen, ChipWidth(cur.c_str(), 80.0f));
            if (BeginSentenceChip(sen, "##placeof", cur.c_str(), 80.0f)) {
                for (int c = 0; c < static_cast<int>(blk.conditions.size()); ++c) {
                    const SignalSpec& s = blk.conditions[static_cast<size_t>(c)].signal;
                    ImGui::PushID(c);
                    if (ImGui::Selectable(SignalName(s, SignalBoneLabel(s)).c_str(), c == of) && c != of)
                        Edit("RAV: Marker placement (" + rule + ")", [b, c, pl](ItemRules& r) {
                            Block* x = BlockAt(r, b);
                            if (!x) return false;
                            SetPlacement(*x, pl, c);
                            return true;
                        });
                    ImGui::PopID();
                }
                ui::EndChipCombo();
            }
        }
        ui::SubText("The match is the stretch where all the conditions hold. A footstep: the highest point of the "
                    "knee bend speed.");
    }
    // Offset, Min length, Cooldown (ms).
    {
        struct Timing {
            const char* label;
            const char* id;
            const char* tip;
            double value;
            int which;
        };
        const Timing rows[3] = {
            {"Offset", "##offs", "Moves every marker of this rule, e.g. +30 ms if the sound lands after the contact",
             blk.offset_ms, 0},
            {"Min length", "##hold", "The match must last at least this long to count", blk.min_hold_ms, 1},
            {"Cooldown", "##cool", "No new marker from this rule until this time has passed", blk.cooldown_ms, 2},
        };
        Sentence sen = InspectorSentence(sx0, sx1);
        for (const Timing& t : rows) {
            SentenceRow(sen, t.label);
            ui::ItemTipText(t.tip);
            ui::SentenceChip(sen, NumberFieldWidth(ui::Dp(70.0f), "ms"));
            const int which = t.which;
            NumberField(t.id, t.value, 1.0, 0, "ms", ui::Dp(70.0f), std::string("RAV: Set ") + (which == 0 ? "offset" : which == 1 ? "min length" : "cooldown") + " (" + rule + ")",
                        [b, which](ItemRules& r, double v) {
                            Block* x = BlockAt(r, b);
                            if (!x) return false;
                            if (which == 0) x->offset_ms = v;
                            else if (which == 1) x->min_hold_ms = std::max(0.0, v);
                            else x->cooldown_ms = std::max(0.0, v);
                            return true;
                        });
            ui::ItemTipText(t.tip);
        }
    }
    // Epic 13 (D20): the rule's sound library (13-8).
    if constexpr (kWithSounds) DrawRuleSoundSection(SoundContextOf(GetTaggingModel(), rules, b));  // release: with the sounds only
}

// ---- Story 13-26: Clear item data ------------------------------------------------------------------

// The confirm band (open on one item, with the counts read when it opened) and the last outcome.
struct ClearItemUi {
    bool            open = false;
    MediaItem*      item = nullptr;
    ItemClearCounts counts;
    MediaItem*      note_item = nullptr;
    std::string     note;  // "Cleared: 1 item + 2 copies · 37 sounds removed"
    // Whether there is something to clear (the button's state): read again when the item or the
    // project's state changes, at most every 500 ms (a scan of the project's items).
    MediaItem*                            info_item = nullptr;
    int                                   info_count = -1;
    bool                                  info_valid = false;
    bool                                  anything = false;
    std::chrono::steady_clock::time_point info_at;
};
ClearItemUi g_clear;

void CloseClearItem()
{
    g_clear.open = false;
    g_clear.item = nullptr;
    g_clear.note.clear();
    g_clear.note_item = nullptr;
    g_clear.info_valid = false;
}

bool ClearItemHasData(MediaItem* item)
{
    const int  count = GetProjectStateChangeCount(nullptr);
    const auto now = std::chrono::steady_clock::now();
    const bool changed = !g_clear.info_valid || item != g_clear.info_item || count != g_clear.info_count;
    if (changed && (!g_clear.info_valid || item != g_clear.info_item ||
                    now - g_clear.info_at >= std::chrono::milliseconds(500))) {
        g_clear.info_item = item;
        g_clear.info_count = count;
        g_clear.anything = item && ReadItemClear(item).anything;
        g_clear.info_valid = true;
        g_clear.info_at = now;
    }
    return g_clear.anything;
}

// "Clear item data", right-aligned on its own row; confirmed in place by the amber band. Story 10-10f: only for
// a record RAV cannot read (the editor's footer has it in its ⋯ menu, confirmed in a bubble).
void DrawClearItemRow(const TaggingModel& m)
{
    if (!m.item) return;
    if (g_clear.open && g_clear.item != m.item) g_clear.open = false;  // the shown item changed
    if (g_clear.open) {
        ui::ConfirmBand band;
        ui::BeginConfirmBand(band, ImGui::GetContentRegionAvail().x, /*warn=*/true);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(ClearConfirmTitle(g_clear.counts.copies).c_str());
        ImGui::PopTextWrapPos();
        ui::ToneText(ClearConfirmText(g_clear.counts), ui::kMuted, /*wrap=*/true);
        MediaItem* item = g_clear.item;
        const bool busy = PopulateHasPending();  // a queued or running Populate: Clear waits
        if (busy) ImGui::BeginDisabled();
        const bool clear_clicked = ui::ConfirmButton("Clear##clearitem");
        if (busy) ImGui::EndDisabled();
        if (busy) ui::ItemTipText("Populate is running.");
        if (clear_clicked) {
            g_clear.open = false;
            Later([item]() {
                const ItemClearResult res = TaggingClearItem(item);
                if (!res.ran) return;
                // The view shows the item as freshly imported.
                ClearEventSelection();
                g_sel = FirstRuleIndex(TaggingShownRules().blocks);
                g_drag = StripDrag::None;
                ClearLastApplyResult();
                DropSoundFooterCaches();
                g_clear.info_valid = false;
                g_clear.note_item = item;
                g_clear.note = res.error.empty() ? ClearDoneText(res.counts) : std::string();
            });
        }
        ImGui::SameLine();
        const bool cancel = ui::SolidButton("Cancel##clearitemno") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (cancel) g_clear.open = false;
        ui::EndConfirmBand(band);
    } else {
        const char* label = "Clear item data##clearitem";
        const bool  busy = PopulateHasPending();
        const bool  nothing = !ClearItemHasData(m.item);
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ui::ButtonWidth(label)));
        if (busy || nothing) ImGui::BeginDisabled();
        if (ui::SolidButton(label)) {
            const ItemClearInfo info = ReadItemClear(m.item);  // the counts as they are now
            if (info.anything) {
                g_clear.open = true;
                g_clear.item = m.item;
                g_clear.counts = info.counts;
                g_clear.note.clear();
            }
        }
        if (busy || nothing) ImGui::EndDisabled();
        ui::ItemTipText(busy      ? "Populate is running."
                        : nothing ? (kWithSounds ? "Nothing to clear: this item and its linked copies have no rules, events, markers,\n"
                                                   "sound settings or sounds from RAV."
                                                 : "Nothing to clear: this item and its linked copies have no rules, events or markers\n"
                                                   "from RAV.")
                        : kWithSounds ? "Removes this item's rules, events, markers, sound settings and sounds, and its "
                                        "linked copies'.\nOne undo step."
                                      : "Removes this item's rules, events and markers, and its linked copies'.\nOne undo step.");
    }
    if (!g_clear.note.empty() && g_clear.note_item == m.item) ui::ToneText(g_clear.note, ui::kMuted, /*wrap=*/true);
}

// ---- Story 10-10f: the Rules tab -----------------------------------------------------------------

// "RULES" and + Rule, then the rule list (switch, colour, events, name, Duplicate, Delete; as high as its rows,
// at most 6, then it scrolls).
void DrawRuleList(const TaggingModel& m, const ItemRules& rules)
{
    ImDrawList* dl = nullptr;
    const float fh = ImGui::GetFrameHeight();
    // The head.
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + (fh - ImGui::GetTextLineHeight()) * 0.5f));
        ui::GroupCaption("Rules", ui::kMuted);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ImGui::CalcTextSize("+ Rule").x - ui::Dp(20.0f)));
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, p.y));
        // 13-14: the theme's dashed add button (its natural width: the label and 10 px each side).
        if (ui::AddButton("+ Rule##addrule")) {
            const ImU32 col = NextRuleColor(rules.blocks);
            Edit("RAV: Add rule", [col](ItemRules& r) {
                char name[32];
                // Story 10-8b: numbered among the rules only (auto blocks are not rules).
                const auto rules_n = std::count_if(r.blocks.begin(), r.blocks.end(), [](const Block& x) { return !IsAutoBlock(x); });
                std::snprintf(name, sizeof(name), "Rule %d", static_cast<int>(rules_n) + 1);
                r.blocks.push_back(DefaultBlock(name, ToRecordColor(col)));
                return true;
            });
            g_sel = static_cast<int>(rules.blocks.size());  // the new rule (written at the end of the frame)
            ClearEventSelection();
        }
    }
    const int nb = static_cast<int>(rules.blocks.size());
    int       n_rules = 0;
    for (const Block& b : rules.blocks) n_rules += IsAutoBlock(b) ? 0 : 1;
    if (n_rules == 0) return;
    const float rh = fh + ui::Dp(6.0f);
    const float gap = ui::Dp(2.0f);
    const float pad = ui::Dp(3.0f);
    const float list_h = std::floor(2.0f * pad + static_cast<float>(std::min(n_rules, 6)) * (rh + gap) - gap);
    int do_toggle = -1, do_dup = -1, do_del = -1;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::kBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ui::kStroke);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::Dp(7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, gap));
    if (ImGui::BeginChild("##rulelist", ImVec2(0.0f, list_h), ImGuiChildFlags_Borders)) {
        dl = ImGui::GetWindowDrawList();
        for (int b = 0; b < nb; ++b) {
            const Block& blk = rules.blocks[static_cast<size_t>(b)];
            if (IsAutoBlock(blk)) continue;  // story 10-8b: the Smart Detection tab's
            ImGui::PushID(b);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float  w = ImGui::GetContentRegionAvail().x;
            const bool   sel = b == g_sel;
            // The row: the whole row selects; the switch and the buttons sit on it.
            ImGui::SetNextItemAllowOverlap();
            if (ImGui::InvisibleButton("##card", ImVec2(w, rh))) {
                g_sel = b;
                ClearEventSelection();  // the inspector shows the rule
            }
            const bool hov = ImGui::IsItemHovered();
            ui::RowBackground(dl, p, ImVec2(p.x + w, p.y + rh), (sel ? ui::kRowSelected : 0u) | (hov ? ui::kRowHovered : 0u),
                              ui::kRadiusSm);
            ImGui::SetCursorScreenPos(ImVec2(p.x + ui::Dp(6.0f), p.y + (rh - fh) * 0.5f));
            if (ui::Switch("##on", blk.enabled)) do_toggle = b;
            ui::ItemTipText(blk.enabled ? "Switch this rule off" : "Switch this rule on");
            const float ty = p.y + (rh - ImGui::GetTextLineHeight()) * 0.5f;
            const ImU32 col = blk.enabled ? RuleColor(blk) : WithAlpha(RuleColor(blk), 0x66);
            const float dot_x = p.x + ui::Dp(44.0f);
            dl->AddCircleFilled(ImVec2(dot_x, p.y + rh * 0.5f), ui::Dp(4.5f), col, 12);
            // The events Commit writes for this rule (an off rule: 0, faint), right-aligned in its column.
            char count[16];
            if (!blk.enabled) {
                std::snprintf(count, sizeof(count), "0");
            } else if (m.detected) {
                int k = 0;  // story 10-4: detections kept + the user's own
                for (const PlannedMarker& pm : m.planned)
                    if (pm.block == b && pm.in_item) ++k;
                std::snprintf(count, sizeof(count), "%d", k);
            } else {
                std::snprintf(count, sizeof(count), "-");
            }
            const float cnt_r = dot_x + ui::Dp(8.0f) + ui::Dp(26.0f);
            const float cw = ImGui::CalcTextSize(count).x;
            dl->AddText(ImVec2(cnt_r - cw, ty), blk.enabled ? ui::kMuted : ui::kFaint, count);
            const float bx = p.x + w - 2.0f * (fh + ui::Dp(2.0f)) - ui::Dp(2.0f);
            EllipsisText(dl, ImVec2(cnt_r + ui::Dp(8.0f), ty), bx - ui::Dp(6.0f), blk.enabled ? ui::kText : ui::kFaint, RuleTitle(blk));
            ImGui::SetCursorScreenPos(ImVec2(bx, p.y + (rh - fh) * 0.5f));
            if (ui::IconOnlyButton("##dup", ToolIcon(kToolDuplicate), "Duplicate", fh)) do_dup = b;
            ImGui::SameLine(0.0f, ui::Dp(2.0f));
            if (ui::IconOnlyButton("##del", ToolIcon(kToolCross), "Delete", fh)) do_del = b;
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    if (do_toggle >= 0) {
        const Block& blk = rules.blocks[static_cast<size_t>(do_toggle)];
        const std::string desc = std::string(blk.enabled ? "RAV: Switch rule off (" : "RAV: Switch rule on (") +
                                 RuleTitle(blk) + ")";
        const int b = do_toggle;
        Edit(desc, [b](ItemRules& r) {
            Block* x = BlockAt(r, b);
            if (!x) return false;
            x->enabled = !x->enabled;
            return true;
        });
    } else if (do_dup >= 0) {
        const int b = do_dup;
        const ImU32 col = NextRuleColor(rules.blocks);
        Edit("RAV: Duplicate rule (" + RuleTitle(rules.blocks[static_cast<size_t>(b)]) + ")", [b, col](ItemRules& r) {
            Block* x = BlockAt(r, b);
            if (!x) return false;
            Block copy = *x;
            copy.color = ToRecordColor(col);
            // Story 10-4: the rules after it move down one; their events follow.
            RemapEventBlocks(r.events, BlockMapForInsert(r.blocks.size(), b + 1));
            r.blocks.insert(r.blocks.begin() + b + 1, copy);
            return true;
        });
        ClearEventSelection();
        g_sel = b + 1;
    } else if (do_del >= 0) {
        const int b = do_del;
        Edit("RAV: Delete rule (" + RuleTitle(rules.blocks[static_cast<size_t>(b)]) + ")", [b](ItemRules& r) {
            if (!BlockAt(r, b)) return false;
            // Story 10-4: its user events and suppressions go with it; the next rules' move up.
            RemapEventBlocks(r.events, BlockMapForDelete(r.blocks.size(), b));
            r.blocks.erase(r.blocks.begin() + b);
            return true;
        });
        ClearEventSelection();
        if (g_sel > b)
            --g_sel;
        else if (g_sel == b) {
            // The rule before it, else the next one (indices after the deletion), else nothing.
            g_sel = -1;
            for (int i = 0; i < nb; ++i)
                if (i != b && !IsAutoBlock(rules.blocks[static_cast<size_t>(i)]) && (g_sel < 0 || i < b))
                    g_sel = i > b ? i - 1 : i;
        }
    }
}

// The roles this skeleton misses (story 10-8b fb-1): at the top of the inspector (the Rules tab's scrolling
// part). True when there is something to say (the tab's amber dot).
bool RulesMessage(const TaggingModel& m, bool draw)
{
    if (m.missing_count <= 0) return false;
    if (!draw) return true;
    // 10-8b fb-1: only the rules reading them are skipped, unless nothing else can run.
    char line[320];
    if (m.nothing_runs)
        std::snprintf(line, sizeof(line),
                      "This skeleton is missing %d role%s (%s). The rules come back as soon as they are mapped.",
                      m.missing_count, m.missing_count == 1 ? "" : "s", m.missing.c_str());
    else
        std::snprintf(line, sizeof(line),
                      "This skeleton is missing %d role%s (%s). Only the %d rule%s reading them %s skipped "
                      "(their markers stay as last committed) until they are mapped.",
                      m.missing_count, m.missing_count == 1 ? "" : "s", m.missing.c_str(), m.skipped_count,
                      m.skipped_count == 1 ? "" : "s", m.skipped_count == 1 ? "is" : "are");
    ui::SubText(line);
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));
    return true;
}

// Story 10-10f: the Rules tab, the whole height of its body: the rule list, then the inspector (the rest; it
// scrolls): the selected rule, or the selected event of a rule.
void DrawRulesTab(const TaggingModel& m, const ItemRules& rules)
{
    ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
    DrawRuleList(m, rules);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0x1C, 0x1E, 0x23, 0xFF));  // the mockup's .insp
    ImGui::PushStyleColor(ImGuiCol_Border, ui::kStroke);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::Dp(7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::Dp(8.0f), ui::Dp(8.0f)));
    const bool open = ImGui::BeginChild("##taginspector", ImVec2(0.0f, std::max(ui::Dp(60.0f), ImGui::GetContentRegionAvail().y)),
                                        ImGuiChildFlags_Borders);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (open) {
        RulesMessage(m, /*draw=*/true);
        DrawInspector(rules);
    }
    ImGui::EndChild();
}

// ---- Story 10-10f: the tabs -----------------------------------------------------------------------

// Two halves of fixed width (a count changing never moves the other tab): "Smart Detection · 3 on" and
// "Rules · 2", the open one raised with its accent line; an amber dot on the other one while it has
// something to say.
void DrawTabs(const TaggingModel& m, const ItemRules& rules)
{
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const float  h = ui::Dp(30.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = ImGui::GetContentRegionAvail().x;
    const float  gap = ui::Dp(4.0f);
    const float  half = std::floor((w - gap) * 0.5f);
    int n_on = 0;
    for (const AutoTypeSettings& t : g_auto_ui.type) n_on += t.on ? 1 : 0;
    int n_rules = 0;
    for (const Block& b : rules.blocks) n_rules += IsAutoBlock(b) ? 0 : 1;
    char sd_n[32], ru_n[32];
    std::snprintf(sd_n, sizeof(sd_n), RAV_DOT " %d on", n_on);
    std::snprintf(ru_n, sizeof(ru_n), RAV_DOT " %d", n_rules);
    const bool sd_flag = AutoTabFlag(m, rules);
    const bool ru_flag = RulesMessage(m, /*draw=*/false);
    struct TabDef {
        TagTab      tab;
        const char* name;
        const char* count;
        bool        flag;
        const char* flag_tip;
    };
    const TabDef tabs[2] = {
        {TagTab::Smart, "Smart Detection", sd_n, sd_flag, "Smart Detection has a note: Detect raised a sensitivity, found nothing, or a bone is missing."},
        {TagTab::Rules, "Rules", ru_n, ru_flag, "This skeleton is missing roles some rules read."},
    };
    // The line under both (the panel's full width).
    const float wx0 = ImGui::GetWindowPos().x, wx1 = wx0 + ImGui::GetWindowSize().x;
    dl->AddLine(ImVec2(wx0, std::floor(p.y + h) - 0.5f), ImVec2(wx1, std::floor(p.y + h) - 0.5f), ui::kStrokeStrong);
    for (int i = 0; i < 2; ++i) {
        const TabDef& d = tabs[i];
        const float   x0 = p.x + static_cast<float>(i) * (half + gap);
        const float   x1 = i == 0 ? x0 + half : p.x + w;
        ImGui::SetCursorScreenPos(ImVec2(x0, p.y));
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("##tab", ImVec2(std::max(1.0f, x1 - x0), h));
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool on = g_tab == d.tab;
        if (clicked) g_tab = d.tab;
        if (on) {
            const ImU32 fill = IM_COL32(0x1C, 0x1E, 0x23, 0xFF);
            const float r = ui::Dp(7.0f);
            dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x1, p.y + h), fill, r, ImDrawFlags_RoundCornersTop);
            dl->AddRect(ImVec2(x0 + 0.5f, p.y + 0.5f), ImVec2(x1 - 0.5f, p.y + h + r), ui::kStrokeStrong, r, ImDrawFlags_RoundCornersTop);
            dl->AddRectFilled(ImVec2(x0 + 1.0f, p.y + h - 1.0f), ImVec2(x1 - 1.0f, p.y + h + r + 1.0f), fill);  // open at the bottom
            dl->AddRectFilled(ImVec2(x0 + ui::Dp(10.0f), p.y), ImVec2(x1 - ui::Dp(10.0f), p.y + ui::Dp(2.0f)), ui::kAccent,
                              ui::Dp(2.0f), ImDrawFlags_RoundCornersBottom);
        }
        // The label, then its count (ellipsized first), then the dot; centred in the half.
        ImFont*     fb = ui::FontSemibold();
        ImFont*     fs = ui::FontSmall();
        const float dot_w = d.flag && !on ? ui::Dp(12.0f) : 0.0f;
        const float room = std::max(1.0f, x1 - x0 - ui::Dp(16.0f) - dot_w);
        std::string name = d.name, count = d.count;
        float       nw = ui::TextSizeIn(fb, name.c_str()).x;
        const float cgap = ui::Dp(6.0f);
        if (nw + cgap + ui::TextSizeIn(fs, count.c_str()).x > room) count = ui::EllipsizeToWidth(fs, count, std::max(0.0f, room - nw - cgap));
        if (nw > room) {
            name = ui::EllipsizeToWidth(fb, name, room);
            nw = ui::TextSizeIn(fb, name.c_str()).x;
            count.clear();
        }
        const float cw = count.empty() ? 0.0f : cgap + ui::TextSizeIn(fs, count.c_str()).x;
        float       x = std::floor(x0 + (x1 - x0 - (nw + cw + dot_w)) * 0.5f);
        const float cy = p.y + h * 0.5f;
        ui::AddTextIn(dl, fb, ImVec2(x, std::floor(cy - fb->FontSize * 0.5f)), on || hov ? ui::kText : ui::kMuted, name.c_str());
        x += nw + cgap;
        if (!count.empty()) {
            ui::AddTextIn(dl, fs, ImVec2(x, std::floor(cy - fs->FontSize * 0.5f)), on ? ui::kMuted : ui::kFaint, count.c_str());
            x += cw - cgap;
        }
        if (dot_w > 0.0f) dl->AddCircleFilled(ImVec2(x + ui::Dp(8.0f), cy), ui::Dp(3.0f), ui::kWarn, 12);
        if (hov && dot_w > 0.0f) ui::ShowTip(d.flag_tip);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + ui::Dp(4.0f)));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

// ---- Panel: footer (story 10-10f, the mockup's variant A) ------------------------------------------
// Pinned at the bottom, three fixed lines: Detect · Commit · Cancel; Populate · Reshuffle · Repopulate ·
// Attach (while the sound footer shows); the status line, the sounds' (?) and ⋯ (marker destination, Clear
// item data). The status line never wraps: what does not fit drops whole and stays in its tooltip.

// The ⋯ glyph (three dots; the default font has no symbol), a ui::IconFn.
void DrawDotsGlyph(ImDrawList* dl, ImVec2 p, float s, int, ImU32 col)
{
    const float r = std::max(1.0f, s * 0.1f);
    const float cy = std::floor(p.y + s * 0.5f) + 0.5f;
    for (int i = -1; i <= 1; ++i) dl->AddCircleFilled(ImVec2(p.x + s * 0.5f + static_cast<float>(i) * s * 0.3f, cy), r, col, 8);
}

// The status line's segments, then its (?) and ⋯ at the right edge.
void DrawStatusLine(const std::vector<FooterSegment>& segs, float right_w)
{
    const float           avail = std::max(ui::Dp(20.0f), ImGui::GetContentRegionAvail().x - right_w);
    const char*           sep = " " RAV_DOT " ";
    const float           sep_w = ImGui::CalcTextSize(sep).x;
    std::vector<float>    widths;
    std::vector<int>      prio;
    std::string           full;
    for (const FooterSegment& s : segs) {
        widths.push_back(ImGui::CalcTextSize(s.text.c_str()).x);
        prio.push_back(s.priority);
        full += (full.empty() ? "" : "\n") + s.text;
    }
    const std::vector<bool> keep = flow::FitSegments(widths, prio, sep_w, avail);
    bool dropped = false;
    for (bool k : keep) dropped = dropped || !k;
    const flow::MeasureFn measure = [](const char* b, const char* e) { return ImGui::CalcTextSize(b, e).x; };
    const float           x_end = ImGui::GetCursorPosX() + avail;
    bool                  first = true;
    ImGui::AlignTextToFramePadding();
    for (size_t i = 0; i < segs.size(); ++i) {
        if (!keep[i]) continue;
        const FooterSegment& s = segs[i];
        if (!first) {
            ImGui::SameLine(0.0f, 0.0f);
            ui::ToneText(sep, ui::kFaint);
            ImGui::SameLine(0.0f, 0.0f);
        }
        first = false;
        // The one segment left may still be too long: ellipsized.
        const std::string shown = flow::Ellipsize(s.text, std::max(ui::Dp(10.0f), x_end - ImGui::GetCursorPosX()), "...", measure, nullptr);
        ImGui::PushID(static_cast<int>(i));
        bool clicked = false;
        if (s.click) clicked = ui::LinkButton((shown + "##seg").c_str(), s.col);
        else ui::ToneText(shown, s.col);
        ImGui::PopID();
        std::string tip = s.tip;
        if (dropped || shown != s.text) tip += (tip.empty() ? "" : "\n\n") + full;
        if (!tip.empty()) ui::ItemTipText(tip.c_str());
        if (clicked) s.click();  // outside the segment's id: a popup it opens is the footer's
    }
    if (first) ImGui::Dummy(ImVec2(1.0f, ImGui::GetFrameHeight()));
}

// The confirm of Clear item data, opened from ⋯ (13-26: the counts read when it opened), in a bubble over ⋯.
void DrawClearItemBubble(const TaggingModel& m, ImVec2 anchor)
{
    if (!ui::BeginConfirmBubble("##clearitemconfirm", anchor, ui::Dp(320.0f))) {
        g_clear.open = false;
        return;
    }
    if (g_clear.item != m.item) {  // the shown item changed
        ImGui::CloseCurrentPopup();
        g_clear.open = false;
        ui::EndConfirmBubble();
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(ClearConfirmTitle(g_clear.counts.copies).c_str());
    ImGui::PopTextWrapPos();
    ui::ToneText(ClearConfirmText(g_clear.counts), ui::kMuted, /*wrap=*/true);
    MediaItem*  item = g_clear.item;
    const bool  busy = PopulateHasPending();  // a queued or running Populate: Clear waits
    const float bw = ui::ButtonWidth("Clear##clearitem") + ui::ButtonWidth("Cancel##clearitemno") + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - bw));
    if (busy) ImGui::BeginDisabled();
    const bool clear_clicked = ui::ConfirmButton("Clear##clearitem");
    if (busy) ImGui::EndDisabled();
    if (busy) ui::ItemTipText("Populate is running.");
    if (clear_clicked) {
        ImGui::CloseCurrentPopup();
        g_clear.open = false;
        Later([item]() {
            const ItemClearResult res = TaggingClearItem(item);
            if (!res.ran) return;
            // The view shows the item as freshly imported.
            ClearEventSelection();
            g_sel = FirstRuleIndex(TaggingShownRules().blocks);
            g_drag = StripDrag::None;
            ClearLastApplyResult();
            DropSoundFooterCaches();
            g_clear.info_valid = false;
            g_clear.note_item = item;
            g_clear.note = res.error.empty() ? ClearDoneText(res.counts) : std::string();
        });
    }
    ImGui::SameLine();
    if (ui::SolidButton("Cancel##clearitemno") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
        g_clear.open = false;
    }
    ui::EndConfirmBubble();
}

// ⋯: where Commit writes (every project) and Clear item data... (its confirm in a bubble over ⋯).
void DrawMoreButton(const TaggingModel& m, float side)
{
    if (ui::IconOnlyButton("##tagmore", ui::Icon{DrawDotsGlyph, 0, ui::kText}, "More: markers, Clear item data", side))
        ImGui::OpenPopup("##tagmoremenu");
    const ImVec2 anchor(ImGui::GetItemRectMax().x, ImGui::GetItemRectMin().y);
    bool         ask_clear = false;
    ImGui::SetNextWindowPos(ImVec2(anchor.x, anchor.y - ui::Dp(4.0f)), ImGuiCond_Appearing, ImVec2(1.0f, 1.0f));
    if (ui::BeginMenuPopup("##tagmoremenu")) {
        ui::MenuCaption("Commit writes (every project)");
        const MarkerMode cur = GetTaggingMarkerMode();
        static const struct { MarkerMode mode; const char* label; } kModes[] = {
            {MarkerMode::Take, "Take markers"},
            {MarkerMode::Project, "Project markers"},
            {MarkerMode::Both, "Take + project markers"},
        };
        for (const auto& k : kModes)
            if (ui::MenuEntry(k.label, nullptr, k.mode == cur) && k.mode != cur) SetTaggingMarkerMode(k.mode);
        ui::ItemTipText("Take, project or both: applies to every project. Project markers take the rule's colour.");
        ui::MenuSeparator();
        const bool busy = PopulateHasPending();
        const bool nothing = !m.item || !ClearItemHasData(m.item);
        ImGui::PushStyleColor(ImGuiCol_Text, ui::Col(ui::kWarn));
        if (ui::MenuEntry("Clear item data...", "1 undo step", false, !busy && !nothing)) ask_clear = true;
        ImGui::PopStyleColor();
        ui::ItemTipText(busy      ? "Populate is running."
                        : nothing ? (kWithSounds ? "Nothing to clear: this item and its linked copies have no rules, events, markers,\n"
                                                   "sound settings or sounds from RAV."
                                                 : "Nothing to clear: this item and its linked copies have no rules, events or markers\n"
                                                   "from RAV.")
                        : kWithSounds ? "Removes this item's rules, events, markers, sound settings and sounds, and its "
                                        "linked copies'.\nOne undo step (it asks first)."
                                      : "Removes this item's rules, events and markers, and its linked copies'.\nOne undo step (it asks first).");
        ui::EndMenuPopup();
    }
    if (ask_clear && m.item) {
        const ItemClearInfo info = ReadItemClear(m.item);  // the counts as they are now
        if (info.anything) {
            g_clear.open = true;
            g_clear.item = m.item;
            g_clear.counts = info.counts;
            g_clear.note.clear();
            ImGui::OpenPopup("##clearitemconfirm");
        }
    }
    if (g_clear.open) DrawClearItemBubble(m, anchor);
}

void DrawFooter(const TaggingModel& m, const ItemRules& rules)
{
    ImGui::Separator();
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    const float fh = ImGui::GetFrameHeight();
    // Commit (Apply renamed, 10-4 fb-4): every selected item that has rules, one undo point.
    // Cancel beside it: the same items' previews deleted, their rules back to the last Commit.
    // 10-6: both also act on the other copies of the selected items' pools (sel_linked).
    const int run = std::max(0, m.sel_count + m.sel_linked - m.sel_without_rules - m.sel_roles_skipped);
    const int with_rules = m.sel_cancellable;
    // Epic 13 (D20, D9): while the sound footer shows, Populate is the one primary button and Commit a SolidButton.
    const TaggingSoundContext sound_ctx = SoundContextOf(m, rules, g_sel);
    const bool                sound_footer = kWithSounds && SoundFooterVisible(sound_ctx);  // release: with the sounds only
    // Line 1, the markers: Detect, Commit, Cancel.
    {
        const float w = ImGui::GetContentRegionAvail().x;
        const float detect_w = std::floor(w * 0.30f);
        DrawAutoDetect(m, rules, detect_w);
        ImGui::SameLine();
        const float cancel_w = ui::ButtonWidth("Cancel##tagcancel") + ui::Dp(8.0f);
        const float commit_w = std::max(ui::Dp(60.0f), w - detect_w - cancel_w - 2.0f * sp);
        char label[64];
        const bool nothing = run > 0 && m.sel_to_commit == 0;  // every item's markers are up to date
        if (nothing) std::snprintf(label, sizeof(label), "Nothing to commit##tagapply");
        else std::snprintf(label, sizeof(label), "Commit to %d item%s##tagapply", run, run == 1 ? "" : "s");
        if (run == 0 || nothing) ImGui::BeginDisabled();
        const bool commit_clicked = sound_footer ? ui::SolidButton(label, ImVec2(commit_w, 0.0f))
                                                 : ui::PrimaryButton(label, ImVec2(commit_w, 0.0f));
        if (commit_clicked) Later([]() { CommitTaggingMarkers(); });
        if (run == 0 || nothing) ImGui::EndDisabled();
        ui::ItemTipText(run == 0  ? "Select the items to tag (items with rules) in REAPER."
                        : nothing ? "The selected items' markers are up to date: no preview to commit."
                                  : "Writes the markers of every selected item that has rules, each with its own "
                                    "rules,\nand removes their previews. Replaces only RAV's markers. One undo point.\n"
                                    "Items linked to a selected one (same animation file) are committed too.\n"
                                    "Where they go (take, project or both): the ... menu at the end of the status line.");
        ImGui::SameLine();
        if (with_rules == 0) ImGui::BeginDisabled();
        if (ui::SolidButton("Cancel##tagcancel", ImVec2(-1.0f, 0.0f))) Later([]() { CancelTaggingChanges(); });
        if (with_rules == 0) ImGui::EndDisabled();
        ui::ItemTipText(with_rules == 0 ? "Select the items to tag (items with rules) in REAPER."
                                        : "Deletes the preview markers of every selected item that has rules and "
                                          "puts\ntheir rules, thresholds and events back as they were at the last "
                                          "Commit. One undo point.\nItems linked to a selected one get the same "
                                          "rules, thresholds and events back.");
    }
    // Line 2, the sounds: Populate, Reshuffle, Repopulate, Attach.
    if (sound_footer) {
        DrawPopulateRow(sound_ctx, AttachButtonWidth());
        DrawAttachButton(sound_ctx);
    }
    // Line 3, the status: the selection, the markers, the last outcomes, the sounds; then (?) and ⋯.
    {
        std::vector<FooterSegment> segs;
        auto add = [&segs](std::string text, ImU32 col, int priority, std::string tip = std::string()) {
            FooterSegment s;
            s.text = std::move(text);
            s.col = col;
            s.priority = priority;
            s.tip = std::move(tip);
            segs.push_back(std::move(s));
        };
        add(std::to_string(m.sel_count) + " selected", ui::kMuted, 9);
        // 10-6: the copies Commit and Cancel also act on (linked to a selected item).
        if (m.sel_linked > 0) add(std::to_string(m.sel_linked) + " linked", ui::kMuted, 2);
        if (m.sel_without_rules > 0) add(std::to_string(m.sel_without_rules) + " without rules skipped", ui::kMuted, 2);
        if (m.sel_roles_skipped > 0)
            add(std::to_string(m.sel_roles_skipped) + " skipped: roles", ui::kBadInk, 6,
                "Items where nothing can run: every rule that is on reads a role with no bone\n"  // 10-8b fb-1
                "and no Smart Detection type is ticked, or the animation file did not load or has no skeleton.\n"
                "Their markers stay as they are.");
        if (m.detected && !m.rules.blocks.empty())  // 10-3 fb-1: no rule = nothing to write, no warning
            add(m.markers_up_to_date ? "markers up to date" : m.has_previews ? "preview not committed" : "markers not written yet",
                m.markers_up_to_date ? ui::kMuted : ui::kWarn, 7);
        // The last Commit or Cancel outcome.
        const ApplyResult& ar = LastApplyResult();
        if (!ar.error.empty()) {
            add(ar.error, ui::kBadInk, 8);
        } else if (ar.ran) {
            std::string out = std::string(ar.cancel ? "Changes cancelled on " : "Markers committed on ") +
                              std::to_string(ar.items) + " item" + (ar.items == 1 ? "" : "s");
            if (ar.already_present > 0)
                out += " " RAV_DOT " " + std::to_string(ar.already_present) + " already present, left as is";
            if (ar.failed > 0) out += " " RAV_DOT " " + std::to_string(ar.failed) + " could not be written";
            add(out, ui::kMuted, 5);
        }
        // 13-26: Clear item data's outcome.
        if (!g_clear.note.empty() && g_clear.note_item == m.item) add(g_clear.note, ui::kMuted, 5);
        if constexpr (kWithSounds) SoundStatusSegments(sound_ctx, &segs);  // release
        const float help_w = sound_footer ? ui::Dp(18.0f) + sp : 0.0f;
        const float more_w = fh;
        DrawStatusLine(segs, help_w + more_w + sp);
        if constexpr (kWithSounds) DrawSoundReportPopup();
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - help_w - more_w));
        if (sound_footer) {
            DrawSoundHelpMark(sound_ctx);
            ImGui::SameLine();
        }
        DrawMoreButton(m, fh);
    }
}

}  // namespace

bool TaggingRolesWindowOpen()
{
    // Only while it is drawn (another view or the viewer closing drops it).
    if (!g_roles_open || !ImGui::GetCurrentContext()) return false;
    const int age = ImGui::GetFrameCount() - g_roles_drawn_frame;
    return age >= 0 && age <= 1;
}

void DrawTaggingPanel(float x, float y, float w, float h)
{
    RAV_QUIET_SCOPE("Tagging panel", nullptr);  // freeze audit
    const TaggingModel& m = GetTaggingModel();
    if (m.item != g_sel_item) OnItemChanged(m.item);
    const ItemRules& rules = TaggingShownRules();
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ui::PushPanelStyle();
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##tagpanel", nullptr, kFlags)) {
        // The left edge drags the panel's width (280-600 px), kept on release. 13-14: the theme's
        // splitter (8 px hit, its bar on the panel's edge: accent-line under the mouse, accent dragged).
        {
            const ImVec2 content = ImGui::GetCursorScreenPos();
            const ImVec2 wp = ImGui::GetWindowPos();
            const float  edge = ui::Dp(8.0f);
            ImGui::SetCursorScreenPos(ImVec2(wp.x + ui::Dp(1.0f) - ui::Dp(4.0f), wp.y + edge));
            const ui::SplitterState sp = ui::SplitterBar("##panelgrip", ImVec2(ui::Dp(8.0f), std::max(1.0f, h - 2.0f * edge)));
            const float mx = ImGui::GetIO().MousePos.x;
            if (ImGui::IsItemActivated()) {  // pressed: the anchor (the splitter's hit area is the last item)
                g_panel_drag = true;
                g_panel_press_x = mx;
                g_panel_start_w = PanelWidth();
            }
            if (sp.active && g_panel_drag)
                g_panel_w = std::floor(std::min(std::max(g_panel_start_w - (mx - g_panel_press_x), ui::Dp(kPanelMinW)),
                                                ui::Dp(kPanelMaxW)));
            if (sp.released && g_panel_drag) {
                g_panel_drag = false;
                SavePrefFloat(kPrefPanelWidth, PanelWidth() / ui::UiScale());  // in dp
            }
            ImGui::SetCursorScreenPos(content);
        }

        if (!m.item) {
            ui::SubText("No animation item under the playhead");
        } else if (m.unreadable) {
            // 10-3 fb-1: only a record RAV cannot read stays behind a preset load (a hand edit
            // would write over data RAV does not understand). No record = the editor, empty.
            ImGui::TextUnformatted(m.item_name.c_str());
            ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
            DrawPresetField(m);  // story 10-3b: the menu loads, imports, exports (Save needs rules)
            ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));
            ImGui::TextUnformatted("No rules");
            ui::SubText("This item's rules could not be read. They are kept as they are until you load a preset.");
            ImGui::Dummy(ImVec2(0.0f, ui::Dp(2.0f)));
            DrawPresetButtons();
            if (!TaggingLastError().empty()) ui::ToneText(TaggingLastError(), ui::kBadInk, /*wrap=*/true);
            // 13-26: an unreadable record can still be cleared (its keys go, its sounds by their tag).
            ImGui::Dummy(ImVec2(0.0f, ui::Dp(4.0f)));
            DrawClearItemRow(m);
        } else {
            if (g_sel >= static_cast<int>(rules.blocks.size()) || g_sel < -1) g_sel = FirstRuleIndex(rules.blocks);
            SyncAutoSettings(m);  // story 10-8b: the ticks (the tab's count, Detect)
            DrawHeader(m, rules);
            if (!TaggingLastError().empty()) {
                ui::ToneText(TaggingLastError(), ui::kBadInk, /*wrap=*/true);
                ImGui::SameLine();
                if (ui::SolidButton("OK##tagerr")) TaggingClearError();
            }
            // Story 10-10f: two tabs (Smart Detection | Rules), each taking the whole height between the header
            // and the footer, pinned at the bottom (its height from the last frame: three fixed lines, two
            // without the sound footer). Only the chip list or the inspector scrolls.
            DrawTabs(m, rules);
            // Review 10-10f: the footer's height is computed (the separator's spacing, then its lines: three
            // with the sound footer, two without), so the first frame or the sound footer appearing never
            // pushes it under the panel's edge; last frame's measure only adds to it (same lines).
            const float sound_rows = kWithSounds ? SoundFooterHeight(SoundContextOf(m, rules, g_sel)) : 0.0f;  // release
            const int   footer_lines = sound_rows > 0.0f ? 3 : 2;
            const float footer_calc = ImGui::GetStyle().ItemSpacing.y + 2.0f * ImGui::GetFrameHeightWithSpacing() + sound_rows;
            const float footer_h = std::max(footer_calc, g_footer_lines == footer_lines ? g_footer_h : 0.0f);
            const float body_h = std::max(ui::Dp(80.0f), ImGui::GetContentRegionAvail().y - footer_h);
            if (ImGui::BeginChild("##tagbody", ImVec2(0.0f, body_h), ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                if (g_tab == TagTab::Smart) DrawSmartTab(m, rules);
                else DrawRulesTab(m, rules);
            }
            ImGui::EndChild();
            const float fy = ImGui::GetCursorPosY();
            DrawFooter(m, rules);
            g_footer_h = ImGui::GetCursorPosY() - fy;
            g_footer_lines = footer_lines;
        }
        RolesWindow(m);  // story 10-3d (closes itself when the item changes)
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    RunLater();
    if constexpr (kWithSounds) {  // release: only with the sound library
        DrawAssignWindow(m);  // 13-15b: the Sound assignment window, over the panel
        DrawSyncDialogs();         // sounds edited by hand: Keep or Overwrite, before a Populate or a Reshuffle
        RunPickedSoundGestures();  // 13-8 fix: the sound menus' and the window's picks, after the widgets
    }
}

}  // namespace rav

#endif  // _WIN32
