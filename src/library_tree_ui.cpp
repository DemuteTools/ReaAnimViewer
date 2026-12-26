// SPDX-License-Identifier: MIT
//
// See library_tree_ui.h. Every gesture here is one ModifySoundStore undo point ("RAV: <gesture>")
// followed by a toast offering Undo; the edits themselves are library_tree_edit.h (pure,
// host-tested).

#include "library_tree_ui.h"

#include "library_icons.h"

#ifdef _WIN32

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include <imgui_internal.h>  // the toolbar well narrows the work rect; the empty-library box is a drop target

#include "library_tree_nav.h"  // 13-48: folds kept, Collapse / Expand all
#include "library_user_ui.h"
#include "missing_sounds_ui.h"  // spec missing-sounds-window: the red count and "Fix missing sounds..." open it
#include "library_view_ui.h"
#include "picked_gestures.h"
#include "reaper_api.h"
#include "level_curve.h"  // IntensityCuts
#include "item_rules.h"  // RulesResourceRoot, GetCustomRoles (13-23 role maps)
#include "sound_populate.h"  // ResetStaleRules
#include "sound_assign.h"
#include "sound_peaks.h"  // ItemGainDb
#include "sound_place.h"
#include "sound_project.h"
#include "sound_record.h"
#include "sound_entries.h"  // ToggleGroupRole (13-23 role maps)
#include "sound_switch.h"
#include "sync_file_ui.h"  // 13-77c
#include "tagging_assign_ui.h"  // 13-43: Assign... opens its Overview
#include "ui_flow.h"
#include "ui_flow_math.h"
#include "ui_fold_all.h"
#include "video_view.h"  // 13-48: ShowInLibrary switches to the Library view

namespace rav {
namespace {

// 13-7a (audit C3.3): the mockup's .trow: 4 px in, 18 px per level (ui::Dp of these).
constexpr float kIndent = 18.0f;
constexpr float kRowPad = 4.0f;
constexpr double kAutoOpenSeconds = 0.6;
constexpr const char kRowsPayload[] = "RAV_LIB_ROWS";

enum class RenameKind { None, Library, Group, Value, Row };

struct TreeState {
    std::string              lib;
    std::vector<LibraryRow>  sel;
    LibraryRow               anchor;
    // 13-17d: the row an arrow key moved to, scrolled into view when drawn.
    LibraryRow               scroll_to;
    bool                     has_scroll_to = false;
    bool                     scroll_centre = false;  // 13-53: a reveal centres its row (the arrow keys scroll just enough)
    // 13-17b: the tree's height on the last full frame (kept on a gesture's frame, so the scroll is
    // not clamped), and the shown library's node uids last frame (a node not in it is new).
    float                    rows_h = 0.0f;
    std::string              known_lib;
    std::set<std::string>    known_nodes;
    // 13-21: this frame's library gaps (node uid -> its reasons), each row's amber "!".
    std::map<std::string, std::string> gaps;
    std::vector<LibraryGap>            hidden_gaps;  // 13-21: gaps whose node no row shows (folded / searched out)
    bool                     has_anchor = false;
    std::set<std::string>    closed;  // the containers the user folded (every container starts open)
    std::vector<TreeRow>     rows;  // last frame's visible rows
    // Inline rename.
    RenameKind               rename = RenameKind::None;
    std::string              r_a, r_b;  // library / group (+ value) uids
    LibraryRow               r_row;
    char                     buf[256] = {};
    bool                     r_focus = false;
    // Cut / Copy / paste (13-70: `clip_copy` = the rows were copied, the paste keeps them).
    std::string              clip_lib;
    std::vector<LibraryRow>  clip;
    bool                     clip_copy = false;
    std::vector<std::string> clip_nodes;  // 13-70 review: a copy keeps its nodes, wherever they move
    // Drag.
    std::string              drag_lib;
    std::vector<LibraryRow>  drag_rows;
    DropTarget               drop_to;          // the allowed target under the drag (the bubble's)
    int                      drop_frame = -1;  // the frame it was noted on
    std::string              hover_uid;
    double                   hover_since = 0.0;
    // Menus.
    bool                     open_row_menu = false;
    LibraryRow               menu_row;
    std::vector<LibraryRow>  menu_rows;
    LibraryTreeHooks         hooks;
    // Column 2 (toolbar + tree) had the keyboard focus last frame: the tree keys act only then.
    bool                     tree_focused = false;
    // Antho 2026-10-12: the Switch Groups row clicked last (a value when sg_vid is set): F2 and its right-click
    // menu rename it.
    std::string              sg_gid, sg_vid;
    bool                     sg_menu = false;
    // 13-18: the group default awaiting the confirm band (Switches on the group have their own default).
    std::string              sgd_gid, sgd_vid;
    // 13-7a (audit C2.3): each open group's dashed "+ value" field (by group uid); the group whose
    // field takes the keyboard again after a value was added (to type the next one).
    std::map<std::string, std::array<char, 128>> add_value;
    std::string              add_value_focus;
    // 13-7a (audit C3.1): the tree header's library name field (the name being typed).
    std::string              title_lib;
    char                     title[256] = {};
    // 13-17c: the tree's search field (session; kept across libraries, Esc clears it).
    char                     search[128] = {};
    // The row menu was open last frame (its row keeps its tools shown).
    bool                     row_menu_open = false;
    // SoundStoreGeneration when the part being drawn began (StoreReplaced).
    uint64_t                 gen = 0;
};
TreeState g;

// The store was replaced since the part being drawn began (a write, a project load): every
// SoundLibrary / SoundNode reference taken before is stale, so the drawing loops stop at once (the
// next frame redraws). Picking a gesture does not stop them: it runs once the part is drawn
// (Antho 2026-10-14: the rows below a change flickered).
bool StoreReplaced() { return SoundStoreGeneration() != g.gen; }

// The 13-8 rule (picked_gestures.h), here too: a button, menu item, drop, rename field or key only
// picks its gesture, a closure holding copies of what it needs (uids, rows, names, the drop's
// data); the picks run once the part being drawn (Libraries, Switch Groups, the tree, the batch
// panel) is drawn, so no row, menu or loop still reads the store a gesture replaces
// (ModifySoundStore swaps it whole). Still one undo point per gesture.
PickedGestures g_picks;

void Later(std::function<void()> f) { g_picks.Pick(std::move(f)); }

// Spec missing-sounds-window: the one rule (library_user_ui.h SoundNodeMissing): a File Sound whose file is not
// found, an item Sound whose item is gone and whose remembered file is not found (or unknown).
bool SoundMissing(const SoundNode& n)
{
    return n.type == SoundNodeType::Sound && SoundNodeMissing(n);
}

// The library's missing Sounds with their reason: the row's count and tooltip, and the Missing sounds window.
std::vector<MissingSound> MissingOf(const SoundLibrary& lib) { return ListMissingSounds(lib); }

// 13-72: a node as menus and toasts name it (its name, else its type).
std::string NodeName(const SoundNode& n) { return n.name.empty() ? std::string(TypeWord(n.type)) : n.name; }

// 13-7 (audit A5): one ink for every container's icon (the mockup's #a8c2ff, .trow.sw .ti),
// muted for a Sound -- as TypeIconInk (library_icons.h).
ImU32 TypeColor(SoundNodeType t)
{
    return t == SoundNodeType::Sound ? ui::kMuted : ui::kAccentInk;
}

// One gesture = one undo point + a toast offering Undo.
bool Gesture(const std::string& name, const std::function<bool(SoundStore&)>& edit, const std::string& toast = {})
{
    const std::string desc = "RAV: " + name;
    if (!ModifySoundStore(nullptr, desc.c_str(), edit)) return false;
    ShowLibraryToast(toast.empty() ? name : toast, true, desc);
    return true;
}

const SoundLibrary* CurrentLib()
{
    const SoundStore& store = GetSoundStore(nullptr);
    const SoundLibrary* lib = FindLibrary(store, g.lib);
    if (!lib && !store.libraries.empty()) {
        g.lib = store.libraries.front().uid;
        g.sel.clear();
        lib = &store.libraries.front();
    }
    if (!lib) g.lib.clear();
    return lib;
}

bool IsSel(const LibraryRow& r) { return std::find(g.sel.begin(), g.sel.end(), r) != g.sel.end(); }

void SelectOnly(const LibraryRow& r)
{
    g.sel = {r};
    g.anchor = r;
    g.has_anchor = true;
}

// Opens every container above a node (so its row is visible).
void RevealNode(const SoundLibrary& lib, const std::string& uid)
{
    const SoundNode* n = FindNode(lib, uid);
    for (size_t guard = 0; n && !n->parent.empty() && guard < lib.nodes.size(); ++guard) {
        g.closed.erase(n->parent);
        n = FindNode(lib, n->parent);
    }
}

// ---- 13-32: the folds kept per library ----------------------------------------------------------
//
// View state, not a project change: REAPER ExtState (section ReaAnimViewer, key
// "libtree_folds.<library uid>", persisted), never the project's ext state (that marks the project
// modified) and never an undo point. Read the first time a library is shown in the session; written
// whenever its folded set changes (the chevrons, the arrow keys, a drag's auto-open, Expand / Collapse
// all, a reveal), pruned to its containers. A User Library keeps its folds in every project that uses it.

constexpr char kFoldsSection[] = "ReaAnimViewer";
std::set<std::string>              g_folds_read;   // the libraries read this session
std::map<std::string, std::string> g_folds_saved;  // library uid -> the text last read / written

std::string FoldsKey(const std::string& lib_uid) { return "libtree_folds." + lib_uid; }

void ReadTreeFolds(const SoundLibrary& lib)
{
    if (!g_folds_read.insert(lib.uid).second) return;
    if (GetExtState) {
        const char* t = GetExtState(kFoldsSection, FoldsKey(lib.uid).c_str());
        for (const std::string& uid : DecodeTreeFolds(t ? t : "")) g.closed.insert(uid);
    }
    g_folds_saved[lib.uid] = EncodeTreeFolds(lib, g.closed);
}

void SyncTreeFolds(const SoundLibrary& lib)
{
    ReadTreeFolds(lib);
    const std::string now = EncodeTreeFolds(lib, g.closed);
    std::string&      saved = g_folds_saved[lib.uid];
    if (now == saved) return;
    saved = now;
    if (now.empty() && DeleteExtState) DeleteExtState(kFoldsSection, FoldsKey(lib.uid).c_str(), true);
    else if (SetExtState) SetExtState(kFoldsSection, FoldsKey(lib.uid).c_str(), now.c_str(), true);
}

// 13-33: Expand all / Collapse all under the search field, right-aligned (always there; each button off
// while it has nothing to do). Collapse all leaves the root open: its children show, folded.
void TreeFoldAllRow(const SoundLibrary& lib, bool searching)
{
    const float  w = ui::FoldAllButtonsWidth();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x + std::max(0.0f, ImGui::GetContentRegionAvail().x - w), p.y));
    // A typed search opens every container that holds a match: folding would show nothing, so both are off.
    const int r = ui::FoldAllButtons("##treefoldall", !searching && TreeCanExpandAll(lib, g.closed), !searching && TreeCanCollapseAll(lib, g.closed),
                                     searching ? "Off while a search is typed: the search opens every container (clear it to fold)" : nullptr);
    if (r != 0) SetTreeFoldsAll(lib, r < 0, &g.closed);
}

// 13-33: the Switch Groups list's Expand / Collapse all (its groups fold in ImGui storage, session only):
// last frame's open / folded groups (what the buttons offer), and a click applied as the rows draw.
struct GroupFoldAll {
    bool any_open = false, any_closed = false;  // last frame
    bool now_open = false, now_closed = false;  // this frame
    int  pending = 0;                           // +1 expand / -1 collapse, clicked this frame
};
GroupFoldAll g_group_folds;

// A group row's open state, after a pending Expand / Collapse all; counted for the buttons.
bool GroupRowOpen(ImGuiID open_id)
{
    ImGuiStorage* st = ImGui::GetStateStorage();
    if (g_group_folds.pending != 0) st->SetBool(open_id, g_group_folds.pending > 0);
    const bool open = st->GetBool(open_id, true);
    if (open) g_group_folds.now_open = true;
    else g_group_folds.now_closed = true;
    return open;
}

void StartRowRename(const SoundLibrary& lib, const LibraryRow& row)
{
    // A value row shows (and renames) its value's name; any other row its node's.
    std::string name;
    bool found = false;
    if (RowIsValue(lib, row)) {
        if (const SoundNode* sw = FindNode(lib, row.parent))
            if (const SwitchGroup* gr = FindGroup(GetSoundStore(nullptr), sw->group_uid))
                for (const SwitchValue& v : gr->values)
                    if (v.uid == row.key) {
                        if (gr->rav_owned) return;  // 13-68 v3: a RAV group's value is not renamed by hand
                        name = v.name;
                        found = true;
                    }
    }
    if (!found) {
        const SoundNode* n = FindNode(lib, RowNode(lib, row));
        if (!n) return;
        name = n->name;
    }
    g.rename = RenameKind::Row;
    g.r_a = lib.uid;
    g.r_row = row;
    std::snprintf(g.buf, sizeof(g.buf), "%s", name.c_str());
    g.r_focus = true;
}

// The new nodes of an add: the first one is selected, its parent opened, its name ready to type.
void FocusNew(const std::string& lib_uid, const std::vector<std::string>& made, bool rename)
{
    const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid);
    if (!lib || made.empty()) return;
    RevealNode(*lib, made.front());
    const LibraryRow r = RowOfNode(*lib, made.front());
    SelectOnly(r);
    if (rename) StartRowRename(*lib, r);
}

// 13-72: several new nodes all selected (Wrap each in, Put back), their parents opened.
void SelectMade(const std::string& lib_uid, const std::vector<std::string>& made)
{
    const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid);
    if (!lib || made.empty()) return;
    FocusNew(lib_uid, made, false);
    g.sel.clear();
    for (const std::string& u : made) {
        RevealNode(*lib, u);
        g.sel.push_back(RowOfNode(*lib, u));
    }
}

// ---- Small drawing helpers ----------------------------------------------------------------------

// 13-7a (audit C3.3): a type icon, 16 px, centred in the square at p of side `box` (20 px: a
// container's .tib button face, framed -- raised fill, stroke-strong edge, r5 -- while hovered or
// selected; 16 px: a Sound's .ti). Containers in kAccentInk, a Sound muted (TypeColor).
void DrawTypeIcon(ImDrawList* dl, ImVec2 p, float box, SoundNodeType t, bool framed, ImU32 ink)
{
    if (framed) {
        dl->AddRectFilled(p, ImVec2(p.x + box, p.y + box), ui::kRaised, ui::kRadiusSm);
        dl->AddRect(p, ImVec2(p.x + box, p.y + box), ui::kStrokeStrong, ui::kRadiusSm);
    }
    const float is = std::min(box, ui::Dp(16.0f)), o = std::floor((box - is) * 0.5f);
    DrawNodeTypeGlyph(dl, ImVec2(p.x + o, p.y + o), is, t, ink);
}

// A small ghost button drawn over a row (the mockup's .more / .playb / .star): w x h at p, hover
// kHover r5; `on` keeps the hover look (playing). Returns true when clicked; *hovered as it is.
bool RowToolButton(const char* id, ImVec2 p, float w, float h, bool on, bool* hovered)
{
    ImGui::SetCursorScreenPos(p);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    if (hov || on)
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ui::kHover, ui::kRadiusSm);
    if (hovered) *hovered = hov;
    return clicked;
}

// `glyph` in `font` centred in [a, b].
void CentredGlyph(ImDrawList* dl, ImFont* font, ImVec2 a, ImVec2 b, ImU32 col, const char* glyph)
{
    const ImVec2 ts = ui::TextSizeIn(font, glyph);
    ui::AddTextIn(dl, font, ImVec2(std::floor((a.x + b.x - ts.x) * 0.5f), std::floor((a.y + b.y - ts.y) * 0.5f)), col, glyph);
}

// A library's colour (colour 0 = the accent): the theme's (13-15b moved it there, the assignment window draws it too).
using ui::LibDot;

// 13-7a: the layout helpers are the shared ones (ui_flow.h): rows of buttons wrap, labels and
// buttons shrink with an ellipsis, nothing is cut off by a narrow column.
using ui::ButtonWidth;
using ui::MenuButton;
using ui::MenuButtonWidth;
using ui::SameLineIfFits;

// An inline name field (13-7a: the mockup's .redit / .gedit, ui::RenameField, 22 px): 1 = commit,
// -1 = cancel, 0 = still typing.
int InlineName(float width)
{
    if (g.r_focus) {
        ImGui::SetKeyboardFocusHere();
        g.r_focus = false;
    }
    const bool enter = ui::RenameField("##rename", g.buf, sizeof(g.buf), std::max(ui::Dp(40.0f), width),
                                       ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (enter) return 1;
    if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) return -1;
    if (ImGui::IsItemDeactivated()) return ImGui::IsKeyPressed(ImGuiKey_Escape) ? -1 : 1;
    return 0;
}

void EndRename() { g.rename = RenameKind::None; }

// ---- Gestures on rows ---------------------------------------------------------------------------

// The REAPER items selected now as new Sounds (folder items skipped).
std::vector<NewNodeSpec> SelectedItemSounds()
{
    std::vector<NewNodeSpec> out;
    const int n = CountSelectedMediaItems(nullptr);
    for (int i = 0; i < n; ++i) {
        MediaItem* item = GetSelectedMediaItem(nullptr, i);
        if (!item || IsFolderItem(item)) continue;
        NewNodeSpec sp;
        sp.type = SoundNodeType::Sound;
        char buf[64] = {};
        if (GetSetMediaItemInfo_String(item, "GUID", buf, false)) sp.sound.source.item_guid = buf;
        sp.sound.source.kind = SoundSourceKind::Item;
        sp.sound.source.asset = ItemFileAsset(item);  // spec missing-sounds-window: it plays that file once the item is gone
        sp.sound.mode = DetectMode::Whole;
        sp.sound.source.item_db = ItemGainDb(item);  // kept with the source (it outlives a conversion to a file)
        if (MediaItem_Take* take = GetActiveTake(item)) {
            if (const char* nm = GetTakeName(take)) sp.name = nm;
            // 13-49 review: a take that plays mono (its channel mode) makes a Sound heard mono in RAV too.
            sp.sound.mono = MonoForChanMode(static_cast<int>(GetMediaItemTakeInfo_Value(take, "I_CHANMODE")));
        }
        if (sp.name.empty()) sp.name = "Sound";
        out.push_back(sp);
    }
    if (out.empty()) {
        NewNodeSpec sp;
        sp.type = SoundNodeType::Sound;
        sp.name = "New Sound";
        out.push_back(sp);
    }
    return out;
}

// The rows a toolbar / menu add acts on (none = the root).
std::vector<LibraryRow> AddTargets()
{
    return g.sel;
}

// How many targets can take a "+ type", and the reason when some cannot.
int AddReadiness(const SoundLibrary& lib, SoundNodeType type, std::string* why)
{
    const SoundStore& store = GetSoundStore(nullptr);
    std::vector<LibraryRow> t = AddTargets();
    if (t.empty()) return CanAddAt(store, lib, nullptr, type, why) ? 1 : 0;
    int ok = 0;
    std::string first_why;
    for (const LibraryRow& r : t) {
        std::string w;
        if (CanAddAt(store, lib, &r, type, &w)) ++ok;
        else if (first_why.empty()) first_why = w;
    }
    if (why) {
        if (ok == 0) *why = first_why;
        else if (t.size() > 1)
            *why = "Adds one to each of the " + std::to_string(t.size()) + " selected rows" +
                   (ok < static_cast<int>(t.size()) ? " (" + std::to_string(t.size() - ok) + " cannot take it)" : "");
        else why->clear();
    }
    return ok;
}

void DoAdd(SoundNodeType type, const std::string& group_uid, bool new_group = false,
           const std::vector<LibraryRow>* rows_in = nullptr)
{
    const std::string lib_uid = g.lib;
    std::vector<LibraryRow> rows = rows_in ? *rows_in : AddTargets();
    std::vector<NewNodeSpec> specs;
    if (type == SoundNodeType::Sound) {
        specs = SelectedItemSounds();
    } else {
        NewNodeSpec sp;
        sp.type = type;
        sp.group_uid = group_uid;
        specs.push_back(sp);
    }
    std::vector<std::string> made;
    int done = 0;
    const std::string what = std::string("Add ") + TypeWord(type);
    const bool ok = Gesture(
        what,
        [&](SoundStore& s) {
            if (new_group) {
                std::string gid;
                AddGroup(s, "Group", &gid);
                for (NewNodeSpec& sp : specs) sp.group_uid = gid;
            }
            bool any = false;
            if (rows.empty()) {
                any = AddNodes(s, lib_uid, nullptr, specs, &made, nullptr);
                done = any ? 1 : 0;
            } else {
                for (const LibraryRow& r : rows) {
                    std::vector<std::string> m;
                    if (AddNodes(s, lib_uid, &r, specs, &m, nullptr)) {
                        any = true;
                        ++done;
                        made.insert(made.end(), m.begin(), m.end());
                    }
                }
            }
            return any;
        },
        what + (rows.size() > 1 ? " \xC2\xBB " + std::to_string(done) : std::string()));
    if (!ok) return;
    if (rows.size() <= 1) FocusNew(lib_uid, made, true);  // several rows: the selection stays
}

void DoRemove(const std::vector<LibraryRow>& rows)
{
    const std::string lib_uid = g.lib;
    if (Gesture("Remove", [&](SoundStore& s) { return RemoveRows(s, lib_uid, rows); })) g.sel.clear();
}

void DoDuplicate(const std::vector<LibraryRow>& rows)
{
    const std::string lib_uid = g.lib;
    std::vector<std::string> made;
    if (Gesture("Duplicate", [&](SoundStore& s) { return DuplicateRows(s, lib_uid, rows, &made); }) && made.size() == 1)
        FocusNew(lib_uid, made, false);
}

// Where a paste / Put into lands for a target row (none = the root).
DropTarget PasteTarget(const SoundLibrary& lib, const LibraryRow* row)
{
    DropTarget t;
    t.lib = lib.uid;
    if (!row) {
        t.row = {"", lib.root};
        t.mode = DropMode::Into;
        return t;
    }
    t.row = *row;
    if (RowIsValue(lib, *row)) {
        t.mode = DropMode::OntoValue;
        return t;
    }
    const SoundNode* n = FindNode(lib, RowNode(lib, *row));
    t.mode = (n && n->type != SoundNodeType::Sound) ? DropMode::Into : DropMode::After;
    return t;
}

void DoCut(const std::string& lib_uid, const std::vector<LibraryRow>& rows)
{
    g.clip_lib = lib_uid;
    g.clip = rows;
    g.clip_copy = false;
    ShowLibraryToast(std::to_string(rows.size()) + (rows.size() > 1 ? " rows cut" : " row cut") +
                         ": select where they go and press Ctrl+V", false);
}

// 13-70: Copy (Ctrl+C): the rows stay; each Paste puts a full copy of them (any library).
// The clip holds the nodes, not the rows: a row later playing something else, or a node moved
// elsewhere, still pastes what was copied (13-70 review).
void DoCopy(const std::string& lib_uid, const std::vector<LibraryRow>& rows)
{
    const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid);
    if (!lib) return;
    std::vector<std::string> nodes;
    for (const LibraryRow& r : rows) {
        const std::string n = RowNode(*lib, r);
        if (!n.empty() && n != lib->root && std::find(nodes.begin(), nodes.end(), n) == nodes.end()) nodes.push_back(n);
    }
    if (nodes.empty()) {
        ShowLibraryToast("The root cannot be copied", false);
        return;
    }
    g.clip_lib = lib_uid;
    g.clip = rows;
    g.clip_copy = true;
    g.clip_nodes = nodes;
    ShowLibraryToast(std::to_string(nodes.size()) + (nodes.size() > 1 ? " rows copied" : " row copied") +
                         ": select where the copy goes and press Ctrl+V", false);
}

void DoPaste(const std::string& lib_uid, const LibraryRow* row)
{
    if (g.clip.empty()) return;
    const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid);
    if (!lib) return;
    const DropTarget to = PasteTarget(*lib, row);  // `lib` is stale once the gesture rewrote the store
    const std::string src = g.clip_lib;
    const bool copy = g.clip_copy;
    std::vector<LibraryRow> rows = g.clip;
    if (copy) {  // 13-70 review: the copied nodes' rows as they are now
        rows.clear();
        if (const SoundLibrary* sl = FindLibrary(GetSoundStore(nullptr), src))
            for (const std::string& n : g.clip_nodes)
                if (FindNode(*sl, n)) rows.push_back(RowOfNode(*sl, n));
        if (rows.empty()) {
            g.clip.clear();
            ShowLibraryToast("The copied rows no longer exist", false);
            return;
        }
    }
    if (!CanDrop(GetSoundStore(nullptr), src, rows, to, copy)) {
        ShowLibraryToast("Cannot paste there", false);
        return;
    }
    if (copy) {  // 13-70: the clip stays, so the same rows can be pasted again elsewhere
        std::vector<std::string> made;
        if (Gesture("Paste", [&](SoundStore& s) { return CopyRows(s, src, rows, to, &made); }))
            FocusNew(lib_uid, made, false);
        return;
    }
    std::vector<std::string> moved;
    if (Gesture("Paste", [&](SoundStore& s) { return MoveRows(s, src, rows, to, &moved); })) {
        g.clip.clear();
        FocusNew(lib_uid, moved, false);
    }
}

void DoSetType(const std::vector<LibraryRow>& rows, SoundNodeType type, const std::string& group_uid)
{
    const std::string lib_uid = g.lib;
    Gesture(std::string("Make it ") + TypeWord(type),
            [&](SoundStore& s) { return SetRowsType(s, lib_uid, rows, type, group_uid); });
}

void DoWrap(const std::vector<LibraryRow>& rows, SoundNodeType type, const std::string& group_uid)
{
    const std::string lib_uid = g.lib;
    if (rows.size() > 1) {
        std::string made;
        if (Gesture(std::string("Group into ") + TypeWord(type),
                    [&](SoundStore& s) { return GroupRows(s, lib_uid, rows, type, group_uid, &made); }))
            FocusNew(lib_uid, {made}, false);
        return;
    }
    std::vector<std::string> made;
    if (Gesture(std::string("Wrap in ") + TypeWord(type),
                [&](SoundStore& s) { return WrapRows(s, lib_uid, rows, type, group_uid, &made); }))
        FocusNew(lib_uid, made, false);
}

// Unwrap (Antho 2026-10-13): each selected container holding one node gives its place to that node,
// which is then selected.
void DoUnwrap(const std::vector<LibraryRow>& rows)
{
    const std::string        lib_uid = g.lib;
    std::vector<std::string> kept;
    if (const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid))
        for (const LibraryRow& r : rows) {
            const std::string cu = RowNode(*lib, r);
            if (CanUnwrap(*lib, cu)) kept.push_back(ChildrenOf(*lib, cu).front()->uid);
        }
    if (Gesture("Unwrap", [&](SoundStore& s) { return UnwrapRows(s, lib_uid, rows); })) FocusNew(lib_uid, kept, false);
}

// 13-72: Wrap each in: one new container around each picked row, each staying in its place.
void DoWrapEach(const std::vector<LibraryRow>& rows, SoundNodeType type, const std::string& group_uid)
{
    const std::string        lib_uid = g.lib;
    std::vector<std::string> made;
    const std::string        word = TypeWord(type);
    std::set<std::string>    nodes;  // the toast counts nodes, each once (as WrapRows wraps them)
    if (const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid))
        for (const LibraryRow& r : rows)
            if (!RowNode(*lib, r).empty()) nodes.insert(RowNode(*lib, r));
    if (Gesture("Wrap each in " + word, [&](SoundStore& s) { return WrapRows(s, lib_uid, rows, type, group_uid, &made); },
                std::to_string(nodes.size()) + " rows wrapped, each in its own " + word))
        SelectMade(lib_uid, made);
}

// 13-72: Wrap value contents in: inside each value of a Switch (or each picked value), a new
// container around what it plays; the Switch stays.
void DoWrapValueContents(const std::vector<LibraryRow>& rows, SoundNodeType type, const std::string& group_uid)
{
    const std::string lib_uid = g.lib;
    size_t            count = 0;
    if (const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid)) count = ValueContentRows(*lib, rows).size();
    std::vector<std::string> made;
    const std::string        word = TypeWord(type);
    if (Gesture("Wrap value contents in " + word,
                [&](SoundStore& s) { return WrapValueContents(s, lib_uid, rows, type, group_uid, &made); },
                std::to_string(count) + (count > 1 ? " values" : " value") + ": what each plays wrapped in a new " + word))
        SelectMade(lib_uid, made);
}

// 13-72: Put back where it was: Unassigned rows go back onto their former value.
void DoPutBack(const std::vector<LibraryRow>& rows)
{
    const std::string        lib_uid = g.lib;
    std::vector<std::string> placed;
    if (Gesture("Put back where it was", [&](SoundStore& s) { return PutBackRows(s, lib_uid, rows, &placed); }))
        SelectMade(lib_uid, placed);
}

// 13-72: the clipboard's one node for Paste onto (a copy's node, or a cut row's); false + why otherwise.
bool ClipSource(std::string* lib_uid, std::string* node, std::string* why)
{
    if (g.clip.empty()) {
        *why = "Copy (Ctrl+C) a container or a Switch first";
        return false;
    }
    const SoundLibrary* sl = FindLibrary(GetSoundStore(nullptr), g.clip_lib);
    std::vector<std::string> nodes;
    if (sl) {
        if (g.clip_copy) {
            for (const std::string& n : g.clip_nodes)
                if (FindNode(*sl, n)) nodes.push_back(n);
        } else {
            for (const LibraryRow& r : g.clip) {
                const std::string n = RowNode(*sl, r);
                if (!n.empty() && std::find(nodes.begin(), nodes.end(), n) == nodes.end()) nodes.push_back(n);
            }
        }
    }
    if (nodes.empty()) {
        *why = "The copied row no longer exists";
        return false;
    }
    if (nodes.size() != 1) {
        *why = "Copy one row to paste onto another";
        return false;
    }
    *lib_uid = g.clip_lib;
    *node = nodes.front();
    return true;
}

void DoPasteOnto(const std::string& src_lib, const std::string& src, const std::string& dst_lib, const std::string& dst,
                 PasteOntoWhat what, const std::string& src_name, const std::string& dst_name)
{
    const bool contents = what == PasteOntoWhat::Contents;
    if (Gesture(contents ? "Paste onto (replace contents)" : "Paste onto (replace settings)",
                [&](SoundStore& s) { return PasteOnto(s, src_lib, src, dst_lib, dst, what); },
                contents ? dst_name + ": contents replaced by a copy of " + src_name + "'s"
                         : dst_name + ": settings taken from " + src_name))
        return;
    ShowLibraryToast(contents ? "Cannot replace its contents" : "Same settings already: nothing changed", false);
}

// The batch "Switch on <group>": a toast says why when nothing changed (bug 3: never silent).
void BatchSwitchOn(const std::vector<LibraryRow>& rows, const std::string& group_uid)
{
    const std::string lib_uid = g.lib;
    if (Gesture("Make it Switch",
                [&](SoundStore& s) { return SetRowsType(s, lib_uid, rows, SoundNodeType::Switch, group_uid); }))
        return;
    const SoundStore& store = GetSoundStore(nullptr);
    const SoundLibrary* lib = FindLibrary(store, lib_uid);
    const SwitchGroup* gr = FindGroup(store, group_uid);
    bool any_container = false;
    for (const LibraryRow& r : rows)
        if (lib && !RowTypeNode(*lib, r).empty()) any_container = true;
    ShowLibraryToast(!gr ? std::string("That Switch Group no longer exists")
                     : any_container ? "Already Switch on " + gr->name
                                     : std::string("Select containers (Random, Blend, Switch): sounds have no type to change"),
                     false);
}

void DoMakeDefault(const std::vector<LibraryRow>& rows)
{
    const std::string lib_uid = g.lib;
    Gesture("Make default", [&](SoundStore& s) { return MakeDefault(s, lib_uid, rows); });
}

void PlayRow(const SoundLibrary& lib, const LibraryRow& row)
{
    if (!g.hooks.play) return;
    const std::string n = RowNode(lib, row);
    if (!n.empty()) g.hooks.play(lib.uid, n);
}

// "Switch on ▸" items: one per group. Returns the picked group's uid ("" = none).
std::string GroupMenuItems(bool with_new_group, bool* new_group)
{
    std::string picked;
    const SoundStore& store = GetSoundStore(nullptr);
    bool              any = false;  // 13-68 v3
    for (const SwitchGroup* gp : GroupsInListOrder(store)) {
        const SwitchGroup& gr = *gp;
        if (gr.rav_owned) continue;  // 13-68 v3 review: RAV's groups are RAV's to use, never a user's pick
        any = true;                  // 13-68 v3
        ImGui::PushID(gr.uid.c_str());
        if (ImGui::MenuItem(GroupDisplayName(gr).c_str())) picked = gr.uid;
        ImGui::PopID();
    }
    if (!any && !with_new_group) ImGui::TextDisabled("No Switch Group yet");  // 13-68 v3: any
    if (with_new_group) {
        ImGui::Separator();
        if (ImGui::MenuItem("New group") && new_group) *new_group = true;
    }
    return picked;
}

// The type menu of a container: Random / Blend / Switch on ▸ group.
void TypeMenu(const std::vector<LibraryRow>& rows)
{
    if (ui::IconMenuItem(TypeIcon(SoundNodeType::Random), "Random")) Later([rows] { DoSetType(rows, SoundNodeType::Random, {}); });
    if (ui::IconMenuItem(TypeIcon(SoundNodeType::Blend), "Blend")) Later([rows] { DoSetType(rows, SoundNodeType::Blend, {}); });
    if (ui::IconBeginMenu(TypeIcon(SoundNodeType::Switch), "Switch on")) {
        const std::string gid = GroupMenuItems(false, nullptr);
        if (!gid.empty()) Later([rows, gid] { BatchSwitchOn(rows, gid); });
        ImGui::EndMenu();
    }
}

// Random / Blend / Switch on ▸ group, for a wrap gesture (Wrap in / Group into, 13-72 Wrap each in,
// Wrap value contents in).
using WrapFn = void (*)(const std::vector<LibraryRow>&, SoundNodeType, const std::string&);
void WrapMenu(const std::vector<LibraryRow>& rows, WrapFn fn = DoWrap)
{
    if (ui::IconMenuItem(TypeIcon(SoundNodeType::Random), "Random")) Later([rows, fn] { fn(rows, SoundNodeType::Random, {}); });
    if (ui::IconMenuItem(TypeIcon(SoundNodeType::Blend), "Blend")) Later([rows, fn] { fn(rows, SoundNodeType::Blend, {}); });
    if (ui::IconBeginMenu(TypeIcon(SoundNodeType::Switch), "Switch on")) {
        const std::string gid = GroupMenuItems(false, nullptr);
        if (!gid.empty()) Later([rows, gid, fn] { fn(rows, SoundNodeType::Switch, gid); });
        ImGui::EndMenu();
    }
}

// ---- The row menu (right-click / ⋯) -------------------------------------------------------------

void RowMenu(const SoundLibrary& lib)
{
    if (!ui::BeginMenuPopup("##rowmenu")) return;
    const std::vector<LibraryRow> rows = g.menu_rows;
    const LibraryRow row = g.menu_row;
    const std::string node_uid = RowNode(lib, row);
    const SoundNode* n = FindNode(lib, node_uid);
    const bool is_value = RowIsValue(lib, row);
    const bool container = n && n->type != SoundNodeType::Sound;
    const bool is_switch = n && n->type == SoundNodeType::Switch;
    const bool has_node = n != nullptr;
    std::string value_group;  // the value row's group
    if (is_value)
        if (const SoundNode* sw = FindNode(lib, row.parent)) value_group = sw->group_uid;
    bool group_known = false;  // the value row names a value its group still has
    bool group_rav = false;    // 13-68 v3: of a RAV-owned group (its values are RAV's)
    if (const SwitchGroup* vg = value_group.empty() ? nullptr : FindGroup(GetSoundStore(nullptr), value_group)) {
        group_rav = vg->rav_owned;
        for (const SwitchValue& v : vg->values)
            if (v.uid == row.key) group_known = true;
    }
    const std::string lib_uid = lib.uid, root_uid = lib.root;

    // Greyed when none of the rows can take that type (the tooltip says why).
    auto can_add = [&](SoundNodeType t, std::string* why) {
        bool any = false;
        for (const LibraryRow& r : rows) {
            std::string w;
            if (CanAddAt(GetSoundStore(nullptr), lib, &r, t, &w)) any = true;
            else if (why && why->empty()) *why = w;
        }
        if (any && why) why->clear();
        return any;
    };
    if (ImGui::BeginMenu("Add child")) {
        std::string why;
        if (ui::IconMenuItem(TypeIcon(SoundNodeType::Sound), "Sound", nullptr, false, can_add(SoundNodeType::Sound, &why)))
            Later([rows] { DoAdd(SoundNodeType::Sound, {}, false, &rows); });
        ui::ItemTipText(why.c_str());
        why.clear();
        if (ui::IconMenuItem(TypeIcon(SoundNodeType::Random), "Random", nullptr, false, can_add(SoundNodeType::Random, &why)))
            Later([rows] { DoAdd(SoundNodeType::Random, {}, false, &rows); });
        ui::ItemTipText(why.c_str());
        why.clear();
        if (ui::IconMenuItem(TypeIcon(SoundNodeType::Blend), "Blend", nullptr, false, can_add(SoundNodeType::Blend, &why)))
            Later([rows] { DoAdd(SoundNodeType::Blend, {}, false, &rows); });
        ui::ItemTipText(why.c_str());
        if (can_add(SoundNodeType::Switch, nullptr) && ui::IconBeginMenu(TypeIcon(SoundNodeType::Switch), "Switch on")) {
            bool ng = false;
            const std::string gid = GroupMenuItems(true, &ng);
            if (!gid.empty() || ng) Later([rows, gid, ng] { DoAdd(SoundNodeType::Switch, gid, ng, &rows); });
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (container && ImGui::BeginMenu("Make it / Convert to")) {
        TypeMenu(rows);
        ImGui::EndMenu();
    }
    if (has_node) {
        const bool many = rows.size() > 1;
        const bool open = ImGui::BeginMenu(many ? "Group into" : "Wrap in");
        ui::ItemTipText(many ? "All the selected rows into ONE new container, at the first one's place"
                             : "A new container around this row, at its place");
        if (open) {
            WrapMenu(rows);
            ImGui::EndMenu();
        }
    }
    // 13-72: Wrap each in (several rows with a node): one new container around EACH, each in its place.
    size_t node_rows = 0;
    for (const LibraryRow& r : rows)
        if (!RowNode(lib, r).empty()) ++node_rows;
    if (has_node && node_rows > 1) {
        const bool open = ImGui::BeginMenu("Wrap each in");
        ui::ItemTip("One new container around EACH of the %d selected rows; each stays where it is", static_cast<int>(node_rows));
        if (open) {
            WrapMenu(rows, DoWrapEach);
            ImGui::EndMenu();
        }
    }
    // 13-72: Wrap value contents in, on a Switch's own row or several value rows (on one value it
    // would be Wrap in).
    size_t value_rows = 0;
    for (const LibraryRow& r : rows)
        if (RowIsValue(lib, r)) ++value_rows;
    if ((is_switch && !is_value) || (is_value && value_rows > 1)) {
        const size_t vct = ValueContentRows(lib, rows).size();
        const bool   open = ImGui::BeginMenu("Wrap value contents in", vct > 0);
        if (vct > 0)
            ui::ItemTip("Inside each value (%d), a new container around what it plays; the Switch stays", static_cast<int>(vct));
        else
            ui::ItemTipText("No value plays anything yet");
        if (open) {
            WrapMenu(rows, DoWrapValueContents);
            ImGui::EndMenu();
        }
    }
    if (has_node) {
        bool can = false;
        for (const LibraryRow& r : rows) can = can || CanUnwrap(lib, RowNode(lib, r));
        if (ImGui::MenuItem("Unwrap", nullptr, false, can && !StoreReplaced())) Later([rows] { DoUnwrap(rows); });
        ui::ItemTipText(can ? "Removes this container: the one node inside takes its place (its dB and Lands in kept)"
                            : "Only a container holding exactly one node can be unwrapped");
    }
    if (is_switch && ImGui::BeginMenu("Change switch group")) {
        const std::string gid = GroupMenuItems(false, nullptr);
        if (!gid.empty()) Later([rows, gid] { BatchSwitchOn(rows, gid); });
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Rename", "F2", false, (has_node || is_value) && !(is_value && group_rav) && !StoreReplaced())) StartRowRename(lib, row);
    const bool movable = has_node && node_uid != root_uid;
    if (ImGui::MenuItem("Cut", "Ctrl+X", false, movable)) DoCut(lib_uid, rows);
    if (ImGui::MenuItem("Copy", "Ctrl+C", false, movable)) DoCopy(lib_uid, rows);
    if (ImGui::MenuItem("Paste", "Ctrl+V", false, !g.clip.empty() && !StoreReplaced())) Later([lib_uid, row] { DoPaste(lib_uid, &row); });
    {  // 13-72: Paste onto: the target keeps its place, name and assignments.
        std::string src_lib, src, why;
        const bool  clip_ok = ClipSource(&src_lib, &src, &why);
        if (clip_ok && !has_node) why = "Right-click the container to replace";
        const bool ok = clip_ok && has_node && !StoreReplaced();
        const bool open = ImGui::BeginMenu("Paste onto", ok);
        if (ok) {
            ui::ItemTip("Keeps %s's place, name and assignments", NodeName(*n).c_str());
        } else {
            ui::ItemTipText(why.c_str());
        }
        if (open) {
            const SoundStore&   store = GetSoundStore(nullptr);
            const SoundLibrary* sl = FindLibrary(store, src_lib);
            const SoundNode*    sn = sl ? FindNode(*sl, src) : nullptr;
            const std::string   sname = sn ? NodeName(*sn) : std::string(), tname = NodeName(*n);
            ui::MenuCaption((sname + " \xE2\x86\x92 " + tname).c_str());
            std::string wc, ws;
            const bool  can_c = CanPasteOnto(store, src_lib, src, lib_uid, node_uid, PasteOntoWhat::Contents, &wc);
            const bool  can_s = CanPasteOnto(store, src_lib, src, lib_uid, node_uid, PasteOntoWhat::Settings, &ws);
            const std::string dst = node_uid;
            if (ImGui::MenuItem("Replace contents", nullptr, false, can_c))
                Later([src_lib, src, lib_uid, dst, sname, tname] {
                    DoPasteOnto(src_lib, src, lib_uid, dst, PasteOntoWhat::Contents, sname, tname);
                });
            ui::ItemTipText(can_c ? "Its children are replaced by a copy of the copied row's children (its type too)" : wc.c_str());
            if (ImGui::MenuItem("Replace settings", nullptr, false, can_s))
                Later([src_lib, src, lib_uid, dst, sname, tname] {
                    DoPasteOnto(src_lib, src, lib_uid, dst, PasteOntoWhat::Settings, sname, tname);
                });
            ui::ItemTipText(can_s ? "Only dB and Avoid repeat (and the default value between two Switches on one group)"
                                  : ws.c_str());
            ImGui::EndMenu();
        }
    }
    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, movable)) Later([rows] { DoDuplicate(rows); });
    if (n && n->parent.size() && !is_value) {  // 13-72: an Unassigned row
        const SoundNode* p = FindNode(lib, n->parent);
        if (p && p->type == SoundNodeType::Switch &&
            std::find(p->unassigned.begin(), p->unassigned.end(), n->uid) != p->unassigned.end()) {
            std::string why;
            const bool  can = CanPutBack(GetSoundStore(nullptr), lib, n->uid, &why);
            ImGui::Separator();
            if (ImGui::MenuItem("Put back where it was", nullptr, false, can && !StoreReplaced())) Later([rows] { DoPutBack(rows); });
            ui::ItemTipText(can ? ("Back on " + n->was_path).c_str() : why.c_str());
        }
    }
    if (is_value) {
        ImGui::Separator();
        if (ImGui::MenuItem("Make default", nullptr, false, !group_rav)) Later([rows] { DoMakeDefault(rows); });  // 13-68 v3: not RAV's
        if (!node_uid.empty() && ImGui::MenuItem("Clear (plays the default)"))
            Later([lib_uid, row] { Gesture("Clear value", [&](SoundStore& s) { return ClearValue(s, lib_uid, row); }); });
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Remove", "Del", false, movable)) Later([rows] { DoRemove(rows); });
    if (is_value && group_known) {
        if (ImGui::MenuItem("Remove value from group", nullptr, false, !group_rav)) {
            const std::string gid = value_group, vid = row.key;
            Later([gid, vid] { Gesture("Remove value", [&](SoundStore& s) { return DeleteValue(s, gid, vid); }); });
        }
    }
    ui::EndMenuPopup();
}

// ---- Drag and drop ------------------------------------------------------------------------------

// The drag's bubble (spec library-drag-move-not-swap, the 13-69 pattern): what the drop on the
// target the mouse was over (recorded by RootDropOn / RowDropTarget this frame or last) does, with
// Alt read live; elsewhere or on a refused target, the dragged name(s) only.
void RowDragSource(const SoundLibrary& lib, const TreeRow& r)
{
    if (r.node.empty() || r.node == lib.root) return;
    if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) return;
    if (ImGui::GetDragDropPayload() == nullptr || !ImGui::GetDragDropPayload()->IsDataType(kRowsPayload)) {
        g.drag_lib = lib.uid;
        g.drag_rows = IsSel(r.row) ? g.sel : std::vector<LibraryRow>{r.row};
        g.drop_frame = -1;
    }
    const int dummy = 1;
    ImGui::SetDragDropPayload(kRowsPayload, &dummy, sizeof(dummy));
    const SoundLibrary* src = FindLibrary(GetSoundStore(nullptr), g.drag_lib);
    if (g.drop_frame >= ImGui::GetFrameCount() - 1) {
        const DropHintText h = DropHint(GetSoundStore(nullptr), g.drag_lib, g.drag_rows, g.drop_to, ImGui::GetIO().KeyAlt);
        ImGui::TextUnformatted(h.text.c_str());
        if (!h.swap_hint.empty()) ui::ToneText(h.swap_hint);
    } else {
        ImGui::TextUnformatted(DragLabel(src ? *src : lib, g.drag_rows).c_str());
    }
    ImGui::EndDragDropSource();
}

// An allowed rows drag is over `to` this frame: the bubble's target.
void NoteDropTarget(const DropTarget& to)
{
    g.drop_to = to;
    g.drop_frame = ImGui::GetFrameCount();
}

// Alt held at the drop swaps with a taken value's content (when a swap can be).
TakenValue DropTakenValue() { return ImGui::GetIO().KeyAlt ? TakenValue::Swap : TakenValue::Default; }

// Bug 6: a Media Explorer drag (LibraryTreeHooks::media_payload_type, set by the media panel) onto
// a row or the empty space (the root): highlighted while over it, handed to media_drop on release.
// Called inside BeginDragDropTarget. The hooks are read now, so their set-up order does not matter.
void MediaDropOn(const std::string& lib_uid, const LibraryRow& row, ImVec2 p0, ImVec2 p1)
{
    const LibraryTreeHooks& h = g.hooks;
    if (h.media_payload_type.empty() || !h.media_drop) return;
    const ImGuiPayload* pl = ImGui::GetDragDropPayload();
    if (!pl || !pl->IsDataType(h.media_payload_type.c_str())) return;
    // 13-7a (audit C3.7): the mockup's .drop-in, accent-soft with a 2 px accent outline inside.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ui::kAccentSoft, ui::kRadiusSm);
    dl->AddRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), ui::kAccent, ui::kRadiusSm, 0, 2.0f);
    const ImGuiPayload* mp = ImGui::AcceptDragDropPayload(
        h.media_payload_type.c_str(), ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    if (mp && h.media_hover) h.media_hover(lib_uid, row);  // 13-69: the drag's tooltip
    if (mp && mp->IsDelivery()) {
        const auto        drop = h.media_drop;  // the hook may replace the hooks
        const char*       d = static_cast<const char*>(mp->Data);
        std::vector<char> data(d, d ? d + mp->DataSize : d);  // the payload lives only this frame
        Later([drop, lib_uid, row, data] {
            drop(lib_uid, row, data.data(), static_cast<int>(data.size()));
        });
    }
}

// Inside a drag-drop target over [p0, p1]: rows or a Media Explorer drag go into the root (a Switch
// root has no "into"), the area lit as the mockup's .drop-in while an acceptable drag is over it.
void RootDropOn(const SoundLibrary& lib, ImVec2 p0, ImVec2 p1)
{
    const LibraryRow root_row{"", lib.root};
    const ImGuiPayload* pl = ImGui::GetDragDropPayload();
    if (pl && pl->IsDataType(kRowsPayload)) {
        DropTarget to;
        to.lib = lib.uid;
        to.row = root_row;
        to.mode = DropMode::Into;
        if (!CanDrop(GetSoundStore(nullptr), g.drag_lib, g.drag_rows, to)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
        } else {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, p1, ui::kAccentSoft, ui::kRadiusMd);
            dl->AddRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), ui::kAccent, ui::kRadiusMd, 0, 2.0f);
            NoteDropTarget(to);
            if (ImGui::AcceptDragDropPayload(kRowsPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                Later([src = g.drag_lib, rows = g.drag_rows, lib_uid = lib.uid, to, taken = DropTakenValue()] {
                    std::vector<std::string> moved;
                    if (Gesture("Move", [&](SoundStore& s) { return MoveRows(s, src, rows, to, &moved, taken); }))
                        FocusNew(lib_uid, moved, false);
                });
                g.drag_rows.clear();
            }
        }
    } else {
        MediaDropOn(lib.uid, root_row, p0, p1);
    }
}

// Rows dragged onto the empty space below the rows: into the root.
void EmptySpaceDropTarget(const SoundLibrary& lib)
{
    const float avail = ImGui::GetContentRegionAvail().y;
    const float h = std::max(ui::RowH() * 2.0f, avail);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x), h));
    if (!ImGui::BeginDragDropTarget()) return;
    RootDropOn(lib, p0, ImGui::GetItemRectMax());
    ImGui::EndDragDropTarget();
}

void RowDropTarget(const SoundLibrary& lib, const TreeRow& r, ImVec2 p0, ImVec2 p1)
{
    if (!ImGui::BeginDragDropTarget()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float my = ImGui::GetIO().MousePos.y, h = p1.y - p0.y;
    const float f = h > 0.0f ? (my - p0.y) / h : 0.5f;
    DropTarget to;
    to.lib = lib.uid;
    to.row = r.row;
    const SoundNode* n = r.node.empty() ? nullptr : FindNode(lib, r.node);
    const bool rnd_blend = n && (n->type == SoundNodeType::Random || n->type == SoundNodeType::Blend);
    if (r.kind == TreeRowKind::Value) to.mode = DropMode::OntoValue;
    else if (r.kind == TreeRowKind::Hint) to.mode = DropMode::Into;
    else if (r.row.parent.empty()) to.mode = DropMode::Into;  // the root row
    else if (rnd_blend && f > 0.25f && f < 0.75f) to.mode = DropMode::Into;
    else to.mode = f < 0.5f ? DropMode::Before : DropMode::After;

    // A closed folder opens after ~0.6 s of hover.
    if (n && n->type != SoundNodeType::Sound && !r.open) {
        if (g.hover_uid != n->uid) {
            g.hover_uid = n->uid;
            g.hover_since = ImGui::GetTime();
        } else if (ImGui::GetTime() - g.hover_since > kAutoOpenSeconds) {
            g.closed.erase(n->uid);
        }
    }

    const ImGuiPayload* pl = ImGui::GetDragDropPayload();
    if (pl && pl->IsDataType(kRowsPayload)) {
        const bool ok = CanDrop(GetSoundStore(nullptr), g.drag_lib, g.drag_rows, to);
        if (ok) {
            // 13-7a (audit C3.7): before / after = a 2 px accent line inside the row's edge; into =
            // accent-soft with a 2 px accent outline inside.
            if (to.mode == DropMode::Before || to.mode == DropMode::After) {
                const float y = to.mode == DropMode::Before ? p0.y + 1.0f : p1.y - 1.0f;
                dl->AddLine(ImVec2(p0.x + ui::Dp(kRowPad + r.depth * kIndent), y), ImVec2(p1.x, y), ui::kAccent, 2.0f);
            } else {
                dl->AddRectFilled(p0, p1, ui::kAccentSoft, ui::kRadiusSm);
                dl->AddRect(ImVec2(p0.x + 1.0f, p0.y + 1.0f), ImVec2(p1.x - 1.0f, p1.y - 1.0f), ui::kAccent, ui::kRadiusSm, 0, 2.0f);
            }
            NoteDropTarget(to);
            if (ImGui::AcceptDragDropPayload(kRowsPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                Later([src = g.drag_lib, rows = g.drag_rows, lib_uid = lib.uid, to, taken = DropTakenValue()] {
                    std::vector<std::string> moved;
                    if (!Gesture("Move", [&](SoundStore& s) { return MoveRows(s, src, rows, to, &moved, taken); })) return;
                    if (const SoundLibrary* dl2 = FindLibrary(GetSoundStore(nullptr), lib_uid)) {
                        g.sel.clear();
                        for (const std::string& m : moved) {
                            RevealNode(*dl2, m);
                            g.sel.push_back(RowOfNode(*dl2, m));
                        }
                    }
                });
                g.drag_rows.clear();
            }
        } else {
            ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);  // the mockup's .drop-no
        }
    } else {
        MediaDropOn(lib.uid, r.row, p0, p1);
    }
    ImGui::EndDragDropTarget();
}

// ---- Toolbar ------------------------------------------------------------------------------------

void ToolbarAdd(const SoundLibrary& lib, SoundNodeType type, const char* label)
{
    std::string why;
    const int ok = AddReadiness(lib, type, &why);
    const ui::Icon icon = TypeIcon(type);  // the mock-up's .tbb: the type icon before the label
    if (type == SoundNodeType::Switch) {
        if (MenuButton(label, ok > 0, nullptr, &icon)) ImGui::OpenPopup("##tbswitch");
        ui::ItemTipText(why.c_str());
        if (ui::BeginMenuPopup("##tbswitch")) {
            ui::MenuCaption("Switch on");
            bool ng = false;
            const std::string gid = GroupMenuItems(true, &ng);
            if (!gid.empty() || ng) Later([gid, ng, rows = AddTargets()] { DoAdd(SoundNodeType::Switch, gid, ng, &rows); });
            ui::EndMenuPopup();
        }
        return;
    }
    if (ok == 0) ImGui::BeginDisabled();
    if (ui::IconButton(icon, label)) Later([type, rows = AddTargets()] { DoAdd(type, {}, false, &rows); });
    if (ok == 0) ImGui::EndDisabled();
    ui::ItemTipText(why.c_str());
}

// 13-7a (audit B17 / C3.2): the "?" circle at the toolbar's right end; a click opens the mockup's
// help (each type's icon, its name and what it does); the shortcuts on hover.
void ToolbarHelp()
{
    if (ui::HelpMark("##tbhelpmark", "What do Switch, Random, Blend and Sound do?\n\n"
                                     "Shortcuts: F2 rename, Delete remove, Ctrl+D duplicate, Ctrl+X / Ctrl+V move,\n"
                                     "Ctrl+C / Ctrl+V copy, "
                                     "Ctrl+Z undo, Space play. Ctrl / Shift-click selects several rows."))
        ImGui::OpenPopup("##tbhelp");
    if (!ui::BeginMenuPopup("##tbhelp")) return;
    struct Line {
        SoundNodeType type;
        const char*   name;
        const char*   text;
    };
    static const Line kLines[4] = {
        {SoundNodeType::Switch, "Switch", "plays one child, chosen by a Switch Group value (Material = Grass...)."},
        {SoundNodeType::Random, "Random", "plays one of its children, picked at random at each event."},
        {SoundNodeType::Blend, "Blend", "plays all its children together, layered."},
        {SoundNodeType::Sound, "Sound", "one file or item (its Takes / take markers are its variations)."},
    };
    const float wrap = ui::Dp(336.0f);
    for (const Line& l : kLines) {
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float  is = ui::Dp(14.0f), lh = ImGui::GetTextLineHeight();
        DrawNodeTypeGlyph(dl, ImVec2(p.x, p.y + std::floor((lh - is) * 0.5f)), is, l.type, TypeColor(l.type));
        ImGui::SetCursorScreenPos(ImVec2(p.x + is + ui::Dp(6.0f), p.y));
        {
            ui::FontScope f(ui::FontSemibold());
            ImGui::TextUnformatted(l.name);
        }
        ImGui::SameLine(0.0f, ui::Dp(5.0f));
        ui::ToneText(l.text, ui::kMuted, true, std::max(ui::Dp(80.0f), wrap - (ImGui::GetCursorScreenPos().x - p.x)));
    }
    ui::EndMenuPopup();
}

void Toolbar(const SoundLibrary& lib)
{
    // The mockup's .tb well of .tbb buttons (24 px, pad 0 6, 3 px apart, wrapping inside it); a
    // disabled one takes .tbb.dis (transparent, faint label and icon).
    ui::Well well;
    ui::BeginToolbar(well);
    [&] {
        ToolbarAdd(lib, SoundNodeType::Sound, "+ Sound");
        if (StoreReplaced()) return;
        SameLineIfFits(ui::IconButtonWidth("+ Random"));
        ToolbarAdd(lib, SoundNodeType::Random, "+ Random");
        if (StoreReplaced()) return;
        SameLineIfFits(ui::IconButtonWidth("+ Blend"));
        ToolbarAdd(lib, SoundNodeType::Blend, "+ Blend");
        if (StoreReplaced()) return;
        SameLineIfFits(ui::IconMenuButtonWidth("+ Switch"));
        ToolbarAdd(lib, SoundNodeType::Switch, "+ Switch");
        if (StoreReplaced()) return;
        if (g.sel.size() > 1) {
            // The mockup's .tbto chip: "→ N".
            const std::string cnt = "\xE2\x86\x92 " + std::to_string(g.sel.size());
            SameLineIfFits(ui::CountChipWidth(cnt.c_str()));
            ui::CountChip(cnt.c_str());
            ui::ItemTipText("The + buttons add one to each selected row");
        }
        int with_node = 0;
        for (const LibraryRow& r : g.sel)
            if (!RowNode(lib, r).empty()) ++with_node;
        const std::string wl = with_node > 1 ? "Group (" + std::to_string(with_node) + ")" : std::string("Wrap");
        // The .tbsep before Wrap (a 1 x 18 stroke line, 2 px each side), only beside the buttons:
        // when Wrap goes onto a line of its own, no separator leads it.
        const float sep_w = ui::Dp(5.0f);
        if (SameLineIfFits(sep_w + ImGui::GetStyle().ItemSpacing.x + MenuButtonWidth(wl.c_str()))) {
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            const float  fh = ImGui::GetFrameHeight();
            ImGui::Dummy(ImVec2(sep_w, fh));
            const float x = std::floor(sp.x + sep_w * 0.5f) + 0.5f, half = ui::Dp(9.0f);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(x, sp.y + fh * 0.5f - half), ImVec2(x, sp.y + fh * 0.5f + half),
                                                ui::kStroke, 1.0f);
            ImGui::SameLine();
        }
        if (MenuButton(wl.c_str(), with_node > 0)) ImGui::OpenPopup("##tbwrap");
        ui::ItemTipText(with_node > 1 ? "Groups the selected rows into a new Random or Blend"
                                      : with_node ? "Wraps the selected row in a new Random or Blend"
                                                  : "Select rows first (Ctrl / Shift-click for several)");
        if (ui::BeginMenuPopup("##tbwrap")) {
            std::vector<LibraryRow> rows;
            for (const LibraryRow& r : g.sel)
                if (!RowNode(lib, r).empty()) rows.push_back(r);
            WrapMenu(rows);
            ui::EndMenuPopup();
        }
        if (StoreReplaced()) return;
        // The "?" at the far right of the last line (a flex spacer before it in the mockup).
        const float qs = ui::Dp(18.0f);
        if (SameLineIfFits(qs)) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - qs));
        ToolbarHelp();
    }();
    ui::EndToolbar(well);
}

// ---- Rows ---------------------------------------------------------------------------------------

void ClickRow(const TreeRow& r)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl) {
        auto it = std::find(g.sel.begin(), g.sel.end(), r.row);
        if (it != g.sel.end()) g.sel.erase(it);
        else g.sel.push_back(r.row);
        g.anchor = r.row;
        g.has_anchor = true;
    } else if (io.KeyShift && g.has_anchor) {
        g.sel = RangeSelectByLevel(g.rows, g.anchor, r.row);
        if (g.sel.empty()) SelectOnly(r.row);
    } else {
        SelectOnly(r.row);
    }
}

void DrawRowBody(const SoundLibrary& lib, const TreeRow& r);

void DrawRow(const SoundLibrary& lib, const TreeRow& r, size_t index)
{
    ImGui::PushID(static_cast<int>(index));
    ImGui::PushID(r.row.key.c_str());
    const float y0 = ImGui::GetCursorScreenPos().y;
    DrawRowBody(lib, r);
    if (g.has_scroll_to && r.row == g.scroll_to && !StoreReplaced()) {  // 13-17d: the arrow keys' row in view
        g.has_scroll_to = false;
        const float  y1 = std::max(y0 + 1.0f, ImGui::GetCursorScreenPos().y);
        const ImVec2 wp = ImGui::GetWindowPos();
        const float  wh = ImGui::GetWindowHeight();
        if (g.scroll_centre) {  // 13-53: a reveal (Tagging's arrow, Populate's Open...) puts its row mid-list
            g.scroll_centre = false;
            ImGui::SetScrollFromPosY((y0 + y1) * 0.5f - wp.y, 0.5f);
        } else if (y0 < wp.y) {
            ImGui::SetScrollFromPosY(y0 - wp.y, 0.0f);
        } else if (y1 > wp.y + wh) {
            ImGui::SetScrollFromPosY(y1 - wp.y, 1.0f);
        }
    }
    ImGui::PopID();
    ImGui::PopID();
}

// `c` at .45 opacity (the mockup's cut rows, .trow.cutting).
ImU32 Faded(ImU32 c, bool fade)
{
    if (!fade) return c;
    const unsigned a = (c >> IM_COL32_A_SHIFT) & 0xFFu;
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a * 45u / 100u) << IM_COL32_A_SHIFT);
}

// 13-7a (audit C3.5): the Unassigned header (.trow.uhead): 24 px after a 4 px margin, its caption
// UPPERCASE letter-spaced in warn 11 px, then its hint in faint.
void DrawUnassignedHeader(const TreeRow& r)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float  top = ui::Dp(4.0f), h = ui::Dp(24.0f);
    const float  x = p.x + ui::Dp(kRowPad + r.depth * kIndent) + ui::Dp(18.0f + 6.0f);
    std::string  caps = r.label, rest;
    const size_t dot = caps.find(" \xC2\xB7 ");
    if (dot != std::string::npos) {
        rest = caps.substr(dot);
        caps.resize(dot);
    }
    ImFont*     f = ui::FontSmall();
    const float ty = std::floor(p.y + top + (h - f->FontSize) * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(x, ty));
    ui::GroupCaption(caps.c_str(), kLibUnassigned);
    const float cx = ImGui::GetItemRectMax().x;
    if (!rest.empty()) {
        ui::FontScope fs(f);
        ui::EllipsisTextTip(ImGui::GetWindowDrawList(), ImVec2(cx, ty), p.x + w - ui::Dp(4.0f), ui::kFaint, rest);
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, top + h));
}

// 13-72 (mockup .ocol): an Unassigned row's name, its Switch Group as a chip (accent; a non-Switch:
// its type, muted), then a second 11 px line "was: <path before> · used by: <assignments>".
void DrawOrphanLines(ImDrawList* dl, const SoundLibrary& lib, const SoundNode& n, const std::string& label, float x,
                     float max_x, float cy, float y2, ImU32 name_col, bool cut)
{
    const SoundStore& store = GetSoundStore(nullptr);
    std::string       chip = TypeWord(n.type);
    const bool        sw = n.type == SoundNodeType::Switch;
    if (sw) {
        const SwitchGroup* gr = FindGroup(store, n.group_uid);
        chip = gr ? gr->name : std::string("?");
    }
    ImFont*     fs = ui::FontSmall();
    const float pad = ui::Dp(7.0f), gap = ui::Dp(6.0f);
    const float chip_w = std::min(ui::TextSizeIn(fs, chip.c_str()).x + pad * 2.0f, std::max(0.0f, (max_x - x) * 0.5f));
    {
        ui::FontScope f(ui::FontTitle());
        const float name_w = std::min(ImGui::CalcTextSize(label.c_str()).x, std::max(0.0f, max_x - x - chip_w - gap));
        ui::EllipsisTextTip(dl, ImVec2(x, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f)), x + name_w + 1.0f, name_col, label);
        const float cx = x + name_w + gap, ch = std::floor(fs->FontSize + ui::Dp(4.0f)), top = std::floor(cy - ch * 0.5f);
        if (chip_w > pad * 2.0f && cx + chip_w <= max_x) {
            dl->AddRect(ImVec2(cx, top), ImVec2(cx + chip_w, top + ch), Faded(sw ? ui::kAccentLine : ui::kStrokeStrong, cut), ch * 0.5f);
            ui::FontScope f2(fs);
            ui::EllipsisTextTip(dl, ImVec2(cx + pad, std::floor(top + (ch - fs->FontSize) * 0.5f)), cx + chip_w - pad + 1.0f,
                                Faded(sw ? ui::kAccentInk : ui::kMuted, cut), chip, sw ? "Switch Group" : nullptr);
        }
    }
    // Line 2: muted keys, the facts in the text colour (the mockup's <b>).
    std::vector<std::pair<std::string, bool>> segs;  // text, is a fact
    if (!n.was_path.empty()) {
        segs.push_back({"was: ", false});
        segs.push_back({n.was_path, true});
        segs.push_back({" \xC2\xB7 ", false});
    }
    std::string used;
    for (const auto& u : OrphanUsedBy(store, lib.uid, n))
        used += (used.empty() ? "" : ", ") + (u.first.empty() ? std::string("Project") : u.first) + " \xC2\xB7 " + AssignKeyLabel(u.second);
    segs.push_back({"used by: ", false});
    segs.push_back({used.empty() ? std::string("nothing") : used, !used.empty()});
    std::string all;
    for (const auto& sg : segs) all += sg.first;
    ui::FontScope f(fs);
    if (ImGui::CalcTextSize(all.c_str()).x > max_x - x) {
        ui::EllipsisTextTip(dl, ImVec2(x, y2), max_x, Faded(ui::kMuted, cut), all);
        return;
    }
    float cx = x;
    for (const auto& sg : segs) {
        dl->AddText(ImVec2(cx, y2), Faded(sg.second ? ui::kText : ui::kMuted, cut), sg.first.c_str());
        cx += ImGui::CalcTextSize(sg.first.c_str()).x;
    }
}

// One row; returns at once after a gesture (`lib` is then stale).
// 13-7a (audit C3.3 - C3.5, B10): the mockup's .trow, 28 px: from the left 4 px + 18 px a level,
// the 18 px chevron (or its empty room), the type icon (a container's a 20 px button in the
// accent ink, framed while hovered or selected; a Sound's 16 px muted; an empty value's dot),
// the name in 13 px; from the right: the ↻ marks' column (always reserved, 13-35), then, each shown only while the row
// is hovered / selected and taking no room otherwise: ▶ / ■, the "default" tag or ☆, then "missing". The menu: right-click.
void DrawRowBody(const SoundLibrary& lib, const TreeRow& r)
{
    if (r.kind == TreeRowKind::UnassignedHeader) {
        DrawUnassignedHeader(r);
        return;
    }
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    // 13-72: an Unassigned row says what it was on a second line (.trow.orph): the icons and the
    // name stay on the first.
    const SoundNode* orphan = r.unassigned && !r.node.empty() ? FindNode(lib, r.node) : nullptr;
    const float  line_h = ui::RowH();
    const float  rh = orphan ? line_h + ui::FontSmall()->FontSize + ui::Dp(6.0f) : line_h;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float  x0 = p.x + ui::Dp(kRowPad + r.depth * kIndent);
    const float  cy = p.y + line_h * 0.5f;
    const float  gap = ui::Dp(6.0f);

    if (r.kind == TreeRowKind::Hint) {
        // .trow.hintrow: a dashed box at the row's depth, its text faint 12 px.
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##row", ImVec2(w, rh));
        const ImVec2 a(p.x + ui::Dp(r.depth * kIndent), p.y + ui::Dp(2.0f)), b(p.x + w, p.y + rh - ui::Dp(2.0f));
        RowDropTarget(lib, r, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        if (StoreReplaced()) return;
        const bool drag = ImGui::GetDragDropPayload() != nullptr;
        ui::DashedRect(dl, a, b, drag ? ui::kAccentLine : ui::kStrokeStrong, ui::kRadiusSm);
        ui::EllipsisTextTip(dl, ImVec2(a.x + ui::Dp(4.0f) + ui::Dp(18.0f) + gap, cy - ImGui::GetTextLineHeight() * 0.5f),
                            b.x - ui::Dp(4.0f), drag ? ui::kMuted : ui::kFaint, r.label);
        return;
    }

    const bool       selected = IsSel(r.row);
    const bool       is_cut = !g.clip_copy && g.clip_lib == lib.uid && std::find(g.clip.begin(), g.clip.end(), r.row) != g.clip.end();
    const SoundNode* n = r.node.empty() ? nullptr : FindNode(lib, r.node);
    const bool       lit = g.hooks.is_lit && n && g.hooks.is_lit(n->uid);
    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ui::SelectRow("##row", selected, lit ? ui::kRowLit : 0u, rh,
                                       ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap);
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    // Hover of the whole row (its overlaid buttons included), so they do not flicker.
    const bool hovered = ui::SelectRowHovered();
    if (r.unassigned && !selected && !lit) dl->AddRectFilled(r0, r1, ui::kUnassignedSoft, ui::kRadiusSm);
    if (clicked) ClickRow(r);
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && (!r.node.empty() || r.kind == TreeRowKind::Value))
        StartRowRename(lib, r.row);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        if (!selected) SelectOnly(r.row);
        g.menu_row = r.row;
        g.menu_rows = IsSel(r.row) ? g.sel : std::vector<LibraryRow>{r.row};
        g.open_row_menu = true;
    }
    RowDragSource(lib, r);
    RowDropTarget(lib, r, r0, r1);
    if (StoreReplaced()) return;

    // Chevron (an 18 px button) or its empty room.
    const float cs = ui::Dp(18.0f);
    if (r.container) {
        ImGui::SetCursorScreenPos(ImVec2(x0, std::floor(cy - cs * 0.5f)));
        if (ui::Chevron("##chev", r.open, cs)) {
            if (r.open) g.closed.insert(r.node);
            else g.closed.erase(r.node);
        }
    }
    // Type icon (a container's is a button: its type menu).
    const float ix = x0 + cs + gap;
    float       icon_w = ui::Dp(16.0f);
    if (n && r.container) {
        const float  box = ui::Dp(20.0f);
        const ImVec2 ip(ix, std::floor(cy - box * 0.5f));
        ImGui::SetCursorScreenPos(ip);
        if (ImGui::InvisibleButton("##type", ImVec2(box, box))) ImGui::OpenPopup("##typemenu");
        const bool hot = ImGui::IsItemHovered();
        if (hot) {
            std::string tip = TypeWord(n->type);
            if (n->type == SoundNodeType::Switch)
                if (const SwitchGroup* gr = FindGroup(GetSoundStore(nullptr), n->group_uid)) tip += " on " + GroupDisplayName(*gr);
            ui::ItemTip("%s \xC2\xB7 click to change the type", tip.c_str());
        }
        DrawTypeIcon(dl, ip, box, n->type, hot || selected || ImGui::IsPopupOpen("##typemenu"), Faded(TypeColor(n->type), is_cut));
        icon_w = box;
    } else if (n) {
        const float is = ui::Dp(16.0f);
        DrawTypeIcon(dl, ImVec2(ix, std::floor(cy - is * 0.5f)), is, n->type, false, Faded(TypeColor(n->type), is_cut));
    } else {
        // A value with no sound of its own: the mockup's value dot (ICON.value).
        const float is = ui::Dp(16.0f);
        DrawLibraryGlyph(dl, ImVec2(ix, std::floor(cy - is * 0.5f)), is, kGlyphValue, Faded(ui::kMuted, is_cut));
    }
    if (ui::BeginMenuPopup("##typemenu")) {
        TypeMenu(IsSel(r.row) ? g.sel : std::vector<LibraryRow>{r.row});
        ui::EndMenuPopup();
    }
    if (StoreReplaced()) return;

    // Right side, from the right edge.
    float      rx = p.x + w - ui::Dp(4.0f);
    const bool more_on = (g.open_row_menu || g.row_menu_open) && g.menu_row == r.row;
    const bool show_tools = hovered || selected || more_on || ImGui::IsPopupOpen("##typemenu");
    // 13-35 (Antho 2026-10-19): the marks' column at the right edge of every row, its width the same on every row, so a
    // ↻ mark never moves when the row's play button shows; empty, it reads as padding. No ⋯ button: the right-click
    // opens the row's menu.
    if (g.hooks.sync_col) {
        const float cw = g.hooks.sync_col(lib.uid);
        if (n && (r.kind == TreeRowKind::Node || r.kind == TreeRowKind::Value) && g.hooks.sync_mark)  // a value row: its content
            g.hooks.sync_mark(lib.uid, n->uid, rx, cy);
        if (StoreReplaced()) return;
        rx -= cw + gap;
    }
    // 13-77b: a linked library's container that differs from its file: "edited" (here) / "in file" / "both", " . N" when
    // several; a click selects the row (its File section lists the changes). Review L4: right after the marks' column,
    // before the hover tools, so a play button that shows on hover never moves it, and it never moves a clickable mark.
    // Antho 2026-10-20 (calm sync): drawn only while the Sync with global window is open on this library.
    if (n && r.kind == TreeRowKind::Node && LibraryLinked(lib) && SyncWithFileIsOpenFor(lib.uid)) {
        if (const SyncDiff* sd = LibrarySyncDiff(lib.uid)) {
            const LibSyncCounts  sc = CountsOf(*sd, n->uid);
            const std::string st = SyncTagText(sc);
            if (!st.empty()) {
                const float tw = ui::SmallTagWidth(st.c_str());
                rx -= tw;
                const bool  mixed = sc.both > 0 || (sc.here > 0 && sc.file > 0);
                const ImU32 ink = mixed ? ui::kBoth : sc.here > 0 ? ui::kAccentInk : ui::kWarn;
                const ImU32 line = mixed ? ui::kBothLine : sc.here > 0 ? ui::kAccentLine : ui::kWarnLine;
                const ImU32 fill = mixed ? ui::kBothSoft : sc.here > 0 ? ui::kAccentSoft : ui::kWarnSoft;
                ImGui::SetCursorScreenPos(ImVec2(rx, std::floor(cy - ui::SmallTagHeight() * 0.5f)));
                ImGui::PushID("##synctag");
                ImGui::SetNextItemAllowOverlap();
                const bool clicked = ImGui::InvisibleButton("##st", ImVec2(tw, ui::SmallTagHeight()));
                ui::DrawSmallTagTone(dl, ImVec2(rx, std::floor(cy - ui::SmallTagHeight() * 0.5f)), st.c_str(), ink, line, fill);
                ui::ItemTipText(SyncTagTip(sc).c_str());
                ImGui::PopID();
                if (clicked) SelectOnly(r.row);
                rx -= gap;
            }
        }
    }
    if ((show_tools || lit) && n && g.hooks.play) {
        const float bs = ui::Dp(20.0f);
        rx -= bs;
        bool hov = false;
        if (RowToolButton("##play", ImVec2(rx, std::floor(cy - bs * 0.5f)), bs, bs, lit, &hov)) {
            if (lit && g.hooks.stop) g.hooks.stop();
            else g.hooks.play(lib.uid, n->uid);
        }
        ui::ItemTipText(lit ? "Stop" : "Play");
        const ImU32 pc = hov || lit ? ui::kAccent : ui::kMuted;
        const float c = rx + bs * 0.5f, s = ui::Dp(4.0f);
        if (lit) dl->AddRectFilled(ImVec2(c - s, cy - s), ImVec2(c + s, cy + s), pc);
        else dl->AddTriangleFilled(ImVec2(c - s, cy - s - 1.0f), ImVec2(c - s, cy + s + 1.0f), ImVec2(c + s + 1.0f, cy), pc);
        rx -= gap;
    }
    if (r.kind == TreeRowKind::Value) {
        if (r.is_default) {
            // 13-7 (audit B3): the mockup's .dtag box (10 px muted, stroke-strong edge).
            const char* t = "default";
            const float tw = ui::SmallTagWidth(t);
            rx -= tw;
            ui::DrawSmallTag(dl, ImVec2(rx, std::floor(cy - ui::SmallTagHeight() * 0.5f)), t);
            ImGui::SetCursorScreenPos(ImVec2(rx, p.y));
            ImGui::Dummy(ImVec2(tw, rh));
            ui::ItemTipText("Default value: plays when the event's value is not set, or when a value has no sound of its own");
            rx -= gap;
        } else if (const SoundNode* vsw = FindNode(lib, r.row.parent);
                   hovered && !(vsw && IsRavGroup(GetSoundStore(nullptr), vsw->group_uid))) {  // 13-68 v3: not RAV's
            // .star: 18 px, faint, warn on its hover background.
            const float bs = ui::Dp(18.0f);
            rx -= bs;
            bool hov = false;
            if (RowToolButton("##star", ImVec2(rx, std::floor(cy - bs * 0.5f)), bs, bs, false, &hov))
                Later([row = r.row] { DoMakeDefault({row}); });
            CentredGlyph(dl, ui::FontSmall(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), hov ? ui::kWarn : ui::kFaint,
                         "\xE2\x98\x86");
            ui::ItemTipText("Make it the default value");
            rx -= gap;
        }
    }
    if (StoreReplaced()) return;
    // 13-21: a library gap on this node, or hidden under it (folded, searched out): an amber "!",
    // the reasons on hover.
    if (n && r.kind != TreeRowKind::UnassignedHeader) {
        std::string tip;
        const auto  own = g.gaps.find(n->uid);
        if (own != g.gaps.end()) tip = own->second + "\nNothing plays from it.";
        if (r.container) {
            std::string inside;
            for (const LibraryGap& h : g.hidden_gaps)
                if (h.node != n->uid && IsInSubtree(lib, h.node, n->uid)) inside += "\n" + h.reason;
            if (!inside.empty()) tip += (tip.empty() ? "" : "\n") + std::string("Gaps inside:") + inside;
        }
        if (!tip.empty()) {
            ImFont*     f = ui::FontSemibold();
            const float tw = ui::TextSizeIn(f, "!").x + ui::Dp(2.0f);
            rx -= tw;
            ui::AddTextIn(dl, f, ImVec2(rx + ui::Dp(1.0f), std::floor(cy - f->FontSize * 0.5f)), Faded(ui::kWarn, is_cut), "!");
            ImGui::SetCursorScreenPos(ImVec2(rx, p.y));
            ImGui::Dummy(ImVec2(tw, rh));
            ui::ItemTipText(tip.c_str());
            rx -= gap;
        }
    }
    const bool missing = n && SoundMissing(*n);
    if (missing) {
        // .rt.miss: 12 px #ff9a9a.
        const char* t = "missing";
        rx -= ImGui::CalcTextSize(t).x;
        dl->AddText(ImVec2(rx, cy - ImGui::GetTextLineHeight() * 0.5f), Faded(ui::kMissText, is_cut), t);
        rx -= gap;
    } else if (LibraryLinked(lib) && n && n->type == SoundNodeType::Sound && n->sound.source.kind == SoundSourceKind::Item &&
               r.kind == TreeRowKind::Node) {
        // 13-24 (C6): an item Sound in a library saved to a file plays only in this project.
        const char* t = "project";
        const float tw = ui::SmallTagWidth(t);
        rx -= tw;
        ui::DrawSmallTag(dl, ImVec2(rx, std::floor(cy - ui::SmallTagHeight() * 0.5f)), t);
        ImGui::SetCursorScreenPos(ImVec2(rx, p.y));
        ImGui::Dummy(ImVec2(tw, rh));
        ui::ItemTipText("Project only: an item of this project, missing in other projects");
        rx -= gap;
    }

    // The name (or its inline rename field), 13 px.
    const float nx = ix + icon_w + gap;
    if (g.rename == RenameKind::Row && g.r_a == lib.uid && g.r_row == r.row) {
        ImGui::SetCursorScreenPos(ImVec2(nx, std::floor(cy - ui::ControlH() * 0.5f)));
        const int res = InlineName(rx - nx);
        if (res != 0) {
            const std::string name = g.buf;
            const LibraryRow row = r.row;
            const std::string lib_uid = lib.uid;
            EndRename();
            if (res > 0) Later([lib_uid, row, name] { Gesture("Rename", [&](SoundStore& s) { return RenameRow(s, lib_uid, row, name); }); });
        }
    } else {
        ImU32 col = ui::kText;
        if (r.kind == TreeRowKind::Value && r.node.empty()) col = ui::kMuted;  // an empty value (.nm.emptyv)
        if (r.unassigned) col = ui::kUnassignedName;
        if (missing && r.kind == TreeRowKind::Node) col = ui::kMissName;
        if (orphan) {
            DrawOrphanLines(dl, lib, *orphan, r.label, nx, rx, cy, p.y + line_h - ui::Dp(2.0f), Faded(col, is_cut), is_cut);
        } else {
            ui::FontScope f(ui::FontTitle());
            ui::EllipsisTextTip(dl, ImVec2(nx, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f)), rx, Faded(col, is_cut), r.label);
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

// 13-17d (Antho 2026-10-13): the arrow keys walk the tree's rows (last frame's g.rows). Up / Down:
// the row above / below (none selected: the first). Right opens the selected container, Left
// folds it; on anything else they do nothing (Antho: Left / Right only open and close).
void ArrowKeys()
{
    const bool up = ImGui::IsKeyPressed(ImGuiKey_UpArrow), down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
    const bool left = ImGui::IsKeyPressed(ImGuiKey_LeftArrow), right = ImGui::IsKeyPressed(ImGuiKey_RightArrow);
    if (!up && !down && !left && !right) return;
    auto pickable = [](const TreeRow& r) { return r.kind == TreeRowKind::Node || r.kind == TreeRowKind::Value; };
    int cur = -1;
    if (!g.sel.empty())
        for (size_t i = 0; i < g.rows.size(); ++i)
            if (g.rows[i].row == g.sel.back()) cur = static_cast<int>(i);
    const int n = static_cast<int>(g.rows.size());
    auto go = [&](int i) {
        if (i < 0 || i >= n) return;
        SelectOnly(g.rows[static_cast<size_t>(i)].row);
        g.scroll_to = g.rows[static_cast<size_t>(i)].row;
        g.has_scroll_to = true;
        g.scroll_centre = false;
    };
    if (cur < 0) {
        for (int i = 0; i < n; ++i)
            if (pickable(g.rows[static_cast<size_t>(i)])) return go(i);
        return;
    }
    const TreeRow& r = g.rows[static_cast<size_t>(cur)];
    if (up || down) {
        const int step = down ? 1 : -1;
        for (int i = cur + step; i >= 0 && i < n; i += step)
            if (pickable(g.rows[static_cast<size_t>(i)])) return go(i);
    } else if (r.container && right && !r.open) {
        g.closed.erase(r.node);
    } else if (r.container && left && r.open) {
        g.closed.insert(r.node);
    }
}

// The keys of decision 7, while the Library view has the focus and no field takes them.
void TreeKeys(const SoundLibrary& lib)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (!LibraryViewFocused() || !g.tree_focused || io.WantTextInput || g.rename != RenameKind::None) return;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;
    const LibraryRow* first = g.sel.empty() ? nullptr : &g.sel.front();
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !g.sel.empty()) Later([rows = g.sel] { DoRemove(rows); });
    else if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && first) StartRowRename(lib, *first);
    else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && !g.sel.empty()) Later([rows = g.sel] { DoDuplicate(rows); });
    else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false) && !g.sel.empty()) {
        DoCut(lib.uid, g.sel);
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && !g.sel.empty()) {
        DoCopy(lib.uid, g.sel);
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        Later([lib_uid = lib.uid, has = first != nullptr, row = first ? *first : LibraryRow{}] {
            DoPaste(lib_uid, has ? &row : nullptr);
        });
    } else if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Space, false) && first) {
        const bool lit = g.hooks.is_lit && g.hooks.is_lit(RowNode(lib, *first));
        if (lit && g.hooks.stop) g.hooks.stop();
        else PlayRow(lib, *first);
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (g.hooks.stop) g.hooks.stop();
        g.clip.clear();
    } else if (!io.KeyCtrl && !io.KeyShift) {
        ArrowKeys();
    }
}

// A line of text centred in [x, x + w] (wrapped within it, from its left, when it does not fit).
void CentredText(const char* text, ImU32 col, float x, float w)
{
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::SetCursorScreenPos(ImVec2(tw <= w ? std::floor(x + (w - tw) * 0.5f) : x, ImGui::GetCursorScreenPos().y));
    ui::ToneText(text, col, true, std::max(1.0f, tw <= w ? tw + 1.0f : w));
}

// 13-7a (audit C3.6): the mockup's .empty-big -- a dashed box (stroke-strong, r7, 18 px above and
// below, 8 px each side, 18 px inside), centred muted text, the four add buttons with their icons,
// then the drop sentence; the box takes rows and Media Explorer files (accent edge + accent-soft
// while an acceptable drag is over it).
void EmptyLibraryHint(const SoundLibrary& lib)
{
    const ImVec2 c0 = ImGui::GetCursorScreenPos();
    const float  avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float  mx = std::min(ui::Dp(8.0f), avail * 0.1f), my = ui::Dp(18.0f);
    const float  pad = std::min(ui::Dp(18.0f), std::max(ui::Dp(4.0f), (avail - 2.0f * mx) * 0.1f));
    const ImVec2 b0(c0.x + mx, c0.y + my);
    const float  bw = std::max(1.0f, avail - 2.0f * mx);
    const float  ix = b0.x + pad, iw = std::max(1.0f, bw - 2.0f * pad);
    const float  vgap = ui::Dp(10.0f);

    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const float  saved_work = win->WorkRect.Max.x, saved_content = win->ContentRegionRect.Max.x;
    win->WorkRect.Max.x = std::min(saved_work, ix + iw);
    win->ContentRegionRect.Max.x = std::min(saved_content, ix + iw);
    ImGui::SetCursorScreenPos(ImVec2(ix, b0.y + pad));
    ImGui::BeginGroup();
    CentredText("This library is empty.", ui::kMuted, ix, iw);
    CentredText("Add its first sound, or a container:", ui::kMuted, ix, iw);
    ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, vgap - ImGui::GetStyle().ItemSpacing.y)));
    const char* const   kLabels[4] = {"+ Sound##hint", "+ Random##hint", "+ Blend##hint", "+ Switch##hint"};
    const SoundNodeType kHintTypes[4] = {SoundNodeType::Sound, SoundNodeType::Random, SoundNodeType::Blend,
                                         SoundNodeType::Switch};
    float row_w = 3.0f * ImGui::GetStyle().ItemSpacing.x;
    for (const char* l : kLabels) row_w += ui::IconButtonWidth(l);
    ImGui::SetCursorScreenPos(ImVec2(row_w <= iw ? std::floor(ix + (iw - row_w) * 0.5f) : ix, ImGui::GetCursorScreenPos().y));
    for (int i = 0; i < 4 && !StoreReplaced(); ++i) {
        if (i > 0) SameLineIfFits(ui::IconButtonWidth(kLabels[i]));
        if (!ui::IconButton(TypeIcon(kHintTypes[i]), kLabels[i])) continue;
        if (kHintTypes[i] == SoundNodeType::Switch) ImGui::OpenPopup("##hintswitch");
        else Later([type = kHintTypes[i], rows = AddTargets()] { DoAdd(type, {}, false, &rows); });
    }
    if (!StoreReplaced() && ui::BeginMenuPopup("##hintswitch")) {
        ui::MenuCaption("Switch on");
        bool ng = false;
        const std::string gid = GroupMenuItems(true, &ng);
        if (!gid.empty() || ng) Later([gid, ng, rows = AddTargets()] { DoAdd(SoundNodeType::Switch, gid, ng, &rows); });
        ui::EndMenuPopup();
    }
    ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, vgap - ImGui::GetStyle().ItemSpacing.y)));
    CentredText("or drop files from the Media Explorer here.", ui::kMuted, ix, iw);
    ImGui::EndGroup();
    win->WorkRect.Max.x = saved_work;
    win->ContentRegionRect.Max.x = saved_content;
    const float  bottom = ImGui::GetItemRectMax().y + pad;
    const ImVec2 b1(b0.x + bw, bottom);
    if (StoreReplaced()) return;  // `lib` is stale
    ui::DashedRect(ImGui::GetWindowDrawList(), b0, b1, ui::kStrokeStrong, ui::kRadiusMd);
    // The box is a drop target: the root.
    ImGui::SetCursorScreenPos(b0);
    ImGui::Dummy(ImVec2(bw, bottom - b0.y));
    if (ImGui::BeginDragDropTarget()) {
        RootDropOn(lib, b0, b1);
        ImGui::EndDragDropTarget();
    }
    ImGui::SetCursorScreenPos(ImVec2(c0.x, bottom + my));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

}  // namespace

// ---- Column 1 -----------------------------------------------------------------------------------

namespace {

void StartLibraryRename(const SoundLibrary& lib)
{
    g.rename = RenameKind::Library;
    g.r_a = lib.uid;
    std::snprintf(g.buf, sizeof(g.buf), "%s", lib.name.c_str());
    g.r_focus = true;
}

void PickLibrary(const std::string& uid)
{
    g.sg_gid.clear();  // column 3 shows the library again
    g.sg_vid.clear();
    if (g.lib == uid) return;
    g.lib = uid;
    g.sel.clear();
    g.has_anchor = false;
}

// A list caption (.lgrp: 11 px faint UPPERCASE, letter-spaced, margin 6 2 2).
void ListCaption(const char* text, const char* tip = nullptr)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x + ui::Dp(2.0f), p.y + ui::Dp(6.0f) - ImGui::GetStyle().ItemSpacing.y));
    ui::GroupCaption(text);
    if (tip) ui::ItemTipText(tip);
    ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, ui::Dp(2.0f) - ImGui::GetStyle().ItemSpacing.y)));
}

// A mark colour pushed toward white (the ↑N ↓N hover).
ImU32 BrightMarkInk(ImU32 c)
{
    auto up = [](ImU32 v) { return static_cast<ImU32>(v + (255 - v) * 45 / 100); };
    return IM_COL32(up(c & 0xFF), up((c >> 8) & 0xFF), up((c >> 16) & 0xFF), 0xFF);
}

// The library's menu (the row's right-click, the tree header's ⋯), in three groups (Antho 2026-10-20): Rename, Kit,
// Assign; "Global library" (Sync with global, Locate, Show in Explorer, Unlink / Make it global); "Files" (Fix missing
// sounds, Export, Refresh); then Delete. Sets *to_delete for the caller to delete after its loop.
void LibraryMenuItems(const SoundLibrary& lib, std::string* to_delete, bool rename_item)
{
    if (rename_item && ImGui::MenuItem("Rename")) StartLibraryRename(lib);
    // 13-15c: the body parts this library suggests itself for (its kit, stored in the library): a tick per part,
    // each toggle one undo point.
    if (ui::BeginSubMenu("Kit...")) {
        ui::MenuCaption("SERVES THESE BODY PARTS");
        for (const BodyPart& bp : BodyParts()) {
            if (bp.id == "other") continue;
            const bool on = KitServes(lib, bp.id);
            if (ImGui::MenuItem(bp.label.c_str(), nullptr, on)) ToggleLibraryKitPart(lib.uid, bp.id);
        }
        ui::ItemTipText("A kit is a suggestion: Assign sounds > Project can use it as the project default");
        ImGui::EndMenu();
    }
    // 13-43: the Overview of Assign sounds (who plays what), this library's cells lit.
    if (ImGui::MenuItem("Assign...")) OpenAssignOverview(lib.uid);
    ui::ItemTipText("Open Assign sounds on its Overview (Project): the body parts and characters this library plays are lit");
    if (LibraryLinked(lib)) {
        ImGui::Separator();
        ui::MenuCaption("Global library");
        if (ImGui::MenuItem("Sync with global...")) {
            const std::string uid = lib.uid;
            Later([uid] { OpenSyncWithFile(uid); });
        }
        ui::ItemTipText("Choose, change by change, what goes into the global library and what is taken from it");
        const LinkedFileState lfs = LinkedFileOf(lib);
        if (lfs == LinkedFileState::Missing || lfs == LinkedFileState::OtherLibrary || lfs == LinkedFileState::Unreadable) {
            if (ImGui::MenuItem("Locate...")) {
                const std::string uid = lib.uid;
                Later([uid] { RequestRelinkLibrary(uid); });
            }
            ui::ItemTipText("Pick the .ravlib of this library: it is linked again (copied into the folder when elsewhere)");
        }
        // 13-36: the file itself, selected in File Explorer (to copy, send or back it up).
        if (ImGui::MenuItem("Show in Explorer")) RequestUserLibraryReveal(lib.uid);
        ui::ItemTipText("Open the global libraries folder in File Explorer, this library's .ravlib selected");
        if (ImGui::MenuItem("Unlink from global")) {
            const std::string uid = lib.uid;
            Later([uid] { UnlinkLibrary(uid); });
        }
        ui::ItemTipText("This project keeps its copy with all its sounds; the global library is not touched");
    } else if (!lib.attached) {
        // 13-77a: write it as a .ravlib of the global libraries folder (its Item Sounds that play a plain media file
        // become File Sounds, the others stay project-only).
        ImGui::Separator();
        ui::MenuCaption("Global library");
        if (ImGui::MenuItem("Make it global...")) {
            const std::string uid = lib.uid;
            Later([uid] { SaveLibraryToFile(uid); });
        }
        ui::ItemTipText("Save it as a global library: other projects can add a copy of it. Sounds whose "
                        "item plays a media file use that file; the others (MIDI, piles, ...) stay project-only");
    }
    ImGui::Separator();
    ui::MenuCaption("Files");
    // Spec missing-sounds-window: every missing sound of every library is fixed in one window (it replaces the
    // Locate items), opened on this library. Counted from the list the row's missing count reads.
    int miss_all = 0;
    for (const SoundLibrary& l : GetSoundStore(nullptr).libraries) miss_all += static_cast<int>(MissingOf(l).size());
    if (ImGui::MenuItem("Fix missing sounds...")) OpenMissingSounds(lib.uid);
    ui::ItemTipText(miss_all > 0 ? (std::to_string(miss_all) + (miss_all == 1 ? " missing sound" : " missing sounds") +
                                    " in this project: search a folder, locate a file or use a REAPER item")
                                       .c_str()
                                 : "No missing sound in any library");
    if (ImGui::MenuItem("Export .ravlib...")) RequestUserLibraryExport(lib.uid);
    ui::ItemTipText("Save a backup copy of this library anywhere, without a link");
    if (ImGui::MenuItem("Refresh global libraries")) RefreshUserLibraries();
    ui::ItemTipText("Read the global libraries folder again");
    ImGui::Separator();
    if (ImGui::MenuItem("Delete library")) *to_delete = lib.uid;
}

// 13-7a (audit C1.3): a library row (.lrow): 28 px, r7, the 8 px dot in the library's colour,
// the name in 13 px, then the blocked "!" (12 px bold warn) and the missing count (11 px semibold
// bad). The trail stays beside the name while the name keeps ~4 em, else it goes under it.
void LibraryListRow(const SoundStore& store, const SoundLibrary& lib, std::string* to_delete)
{
    ImGui::PushID(lib.uid.c_str());
    const float  rh = ui::RowH();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const float  nx = p.x + ui::Dp(6.0f + 8.0f + 7.0f);
    if (g.rename == RenameKind::Library && g.r_a == lib.uid) {
        ImGui::SetCursorScreenPos(ImVec2(nx, std::floor(p.y + (rh - ui::ControlH()) * 0.5f)));
        const int res = InlineName(p.x + w - nx);
        if (res != 0) {
            const std::string name = g.buf, uid = lib.uid;
            EndRename();
            if (res > 0) Later([uid, name] { Gesture("Rename library", [&](SoundStore& s) { return RenameLibrary(s, uid, name); }); });
        }
        dl->AddCircleFilled(ImVec2(p.x + ui::Dp(10.0f), p.y + rh * 0.5f), ui::Dp(4.0f), LibDot(lib.color));
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::PopID();
        return;
    }
    const LibraryCheck chk = CheckLibrary(store, lib);
    const std::vector<MissingSound> missing = MissingOf(lib);
    const int          miss = static_cast<int>(missing.size());
    const std::string  miss_t = miss > 0 ? std::to_string(miss) : std::string();
    ImFont*            blk_f = ui::FontSemibold();
    ImFont*            miss_f = ui::FontCaptionBold();
    float              tw[4];
    int                tk[4];
    int                nt = 0;
    // 13-77a: the link glyph after the name (red and with its own tip when the file is not found).
    const LinkedFileState lfs = LinkedFileOf(lib);
    const bool            linked = lfs != LinkedFileState::Unlinked;
    const bool            file_bad = linked && lfs != LinkedFileState::Ok;
    if (linked) { tk[nt] = 2; tw[nt++] = ui::Dp(14.0f); }
    // 13-77 feedback (Antho 2026-10-20, calm sync): local edits are normal and not signalled; only a small ↓ shows when
    // the global library has changes this project does not have (file side and both).
    LibSyncCounts sync_c;
    if (linked && !file_bad)
        if (const SyncDiff* sd = LibrarySyncDiff(lib.uid)) sync_c = TotalCounts(*sd);
    const int         incoming = sync_c.file + sync_c.both;
    const std::string down_t = incoming > 0 ? "\xE2\x86\x93" : std::string();
    ImFont*           mark_f = ui::FontSemibold();
    float             down_w = 0.0f;
    if (!down_t.empty()) down_w = ui::TextSizeIn(mark_f, down_t.c_str()).x;
    // Review 13-77b L4: a linked library keeps the marks' slot at a fixed width whether they show or not, so their
    // coming and going never moves the "!" or the missing count (both clickable) nor wraps them onto another line.
    if (linked && !file_bad) {
        tk[nt] = 3;
        tw[nt++] = ui::TextSizeIn(mark_f, "\xE2\x86\x93").x + ui::Dp(10.0f);
    }
    // 13-21: a red "!" when blocked, an amber one for gaps; the tooltip lists every reason.
    std::string chk_tip;
    if (chk.blocked) chk_tip = "Blocked: " + chk.reason;
    if (!chk.warnings.empty()) {
        if (!chk_tip.empty()) chk_tip += "\n";
        chk_tip += "Gaps (events on them place nothing):";
        for (const LibraryGap& gp : chk.warnings) chk_tip += "\n- " + gp.reason;
    }
    if (!chk_tip.empty()) { tk[nt] = 0; tw[nt++] = ui::TextSizeIn(blk_f, "!").x + ui::Dp(2.0f); }
    if (miss > 0) { tk[nt] = 1; tw[nt++] = ui::TextSizeIn(miss_f, miss_t.c_str()).x; }
    flow::TrailPlace tp[4];
    float            name_w = 0.0f;
    {
        ui::FontScope f(ui::FontTitle());
        name_w = ui::TextWidth(lib.name.c_str());
    }
    const float lead_min = std::min(name_w, 4.0f * ImGui::GetFontSize());
    const int   lines = nt > 0 ? flow::PlaceTrail(tw, nt, nx, p.x + w - ui::Dp(6.0f), lead_min, ui::Dp(7.0f), tp) : 1;
    ImGui::SetNextItemAllowOverlap();
    if (ui::SelectRow("##lib", g.lib == lib.uid, 0, rh * static_cast<float>(lines),
                      ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap, ui::kRadiusMd))
        PickLibrary(lib.uid);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) StartLibraryRename(lib);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##libmenu");
    dl->AddCircleFilled(ImVec2(p.x + ui::Dp(10.0f), p.y + rh * 0.5f), ui::Dp(4.0f), LibDot(lib.color));
    for (int i = 0; i < nt; ++i) {
        const float y = p.y + static_cast<float>(tp[i].line) * rh;
        ImFont*     f = tk[i] == 0 ? blk_f : miss_f;
        const char* t = tk[i] == 0 ? "!" : miss_t.c_str();
        ImGui::SetCursorScreenPos(ImVec2(tp[i].x, y));
        if (tk[i] == 3) {  // 13-77b: ↑N (accent) ↓N (warn): a click opens the library's root (its File section)
            if (down_w <= 0.0f) {  // nothing to show: the slot stays empty
                ImGui::Dummy(ImVec2(tp[i].w, rh));
                continue;
            }
            const bool clicked = ImGui::InvisibleButton("##sync", ImVec2(tp[i].w, rh));
            const bool hov = ImGui::IsItemHovered();
            // Antho 2026-10-20: no hover frame; the numbers alone get brighter and bolder (drawn twice, a pixel apart).
            // The mark keeps its fixed slot, so nothing moves.
            float mx = tp[i].x + ui::Dp(4.0f);
            const float my = std::floor(y + (rh - mark_f->FontSize) * 0.5f);
            auto        mark = [&](float x, ImU32 col, const std::string& t) {
                if (hov) {
                    ui::AddTextIn(dl, mark_f, ImVec2(x + 1.0f, my), BrightMarkInk(col), t.c_str());
                    ui::AddTextIn(dl, mark_f, ImVec2(x, my), BrightMarkInk(col), t.c_str());
                } else {
                    ui::AddTextIn(dl, mark_f, ImVec2(x, my), col, t.c_str());
                }
            };
            if (down_w > 0.0f) mark(mx, ui::kWarn, down_t);
            if (hov)
                ui::ItemTipText(("The global library changed: " + std::to_string(incoming) + (incoming == 1 ? " update" : " updates") +
                                 ". Click to review.")
                                    .c_str());
            if (clicked) {
                const std::string uid = lib.uid;
                Later([uid] { OpenSyncWithFile(uid); });
            }
            continue;
        }
        if (tk[i] == 2) {
            const float gs = ui::Dp(14.0f);
            DrawLinkGlyph(dl, ImVec2(tp[i].x, std::floor(y + (rh - gs) * 0.5f)), gs, file_bad ? ui::kBad : ui::kMuted);
            ImGui::Dummy(ImVec2(tp[i].w, rh));
            ui::ItemTipText(file_bad ? LinkedFileWordsOf(lfs, lib.ravlib_path).row_tip.c_str()
                                     : ("Copy of the global library " + lib.ravlib_path +
                                        ". Your edits stay here until you send them.")
                                           .c_str());
            continue;
        }
        // The missing count is a button over the row (the row allows the overlap), so its click is its
        // own: a Dummy never saw it, the row took the press first (Antho 2026-10-20). No rename there.
        bool shown = false;
        if (tk[i] == 1) shown = ImGui::InvisibleButton("##miss", ImVec2(tp[i].w, rh));
        else ImGui::Dummy(ImVec2(tp[i].w, rh));
        ui::AddTextIn(dl, f, ImVec2(tp[i].x + (tk[i] == 0 ? ui::Dp(1.0f) : 0.0f), std::floor(y + (rh - f->FontSize) * 0.5f)),
                      tk[i] == 0 && !chk.blocked ? ui::kWarn : ui::kBad, t);
        if (tk[i] == 0) {
            ui::ItemTipText(chk_tip.c_str());
        } else {
            // Which sounds and why; a click opens the Missing sounds window on this library (spec missing-sounds-window).
            if (ImGui::IsItemHovered()) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ui::ItemTipText((MissingTip(missing) + "\nClick to fix them").c_str());
            }
            if (shown) OpenMissingSounds(lib.uid);
        }
    }
    {
        ui::FontScope f(ui::FontTitle());
        ui::EllipsisTextTip(dl, ImVec2(nx, std::floor(p.y + (rh - ImGui::GetTextLineHeight()) * 0.5f)),
                            (lines == 1 && nt > 0 ? tp[0].x - ui::Dp(7.0f) : p.x + w - ui::Dp(6.0f)), ui::kText, lib.name);
    }
    if (ui::BeginMenuPopup("##libmenu")) {
        LibraryMenuItems(lib, to_delete, true);
        ui::EndMenuPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh * static_cast<float>(lines)));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
}

// A .ravlib of the global libraries folder that is NOT in this project (Antho 2026-10-20: no duplicates with IN THIS
// PROJECT): dimmed, its dot, an "Add to project" button (or "unreadable").
void UserFileRow(const UserLibraryFile& f, std::string* add_file)
{
    ImGui::PushID(f.file.c_str());
    const float  rh = ui::RowH();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const float  nx = p.x + ui::Dp(6.0f + 8.0f + 7.0f);
    const char*  trail = f.readable ? "Add to project" : "unreadable";
    const bool   add_btn = f.readable;
    const float  tw = add_btn ? ui::ButtonWidth(trail) : ui::TextWidth(trail);
    ImGui::SetNextItemAllowOverlap();
    ui::SelectRow("##ufile", false, 0, rh, ImGuiSelectableFlags_AllowOverlap, ui::kRadiusMd);
    if (f.readable) ui::ItemTip("%s\nNot in this project: Add to project puts a copy in", f.file.c_str());
    else ui::ItemTip("%s\nThis file cannot be read", f.file.c_str());
    if (f.readable) dl->AddCircleFilled(ImVec2(p.x + ui::Dp(10.0f), p.y + rh * 0.5f), ui::Dp(4.0f), Faded(LibDot(f.color), true));
    const float tx = std::max(nx, p.x + w - ui::Dp(6.0f) - tw);
    if (add_btn) {
        ImGui::SetCursorScreenPos(ImVec2(tx, std::floor(p.y + (rh - ui::ControlH()) * 0.5f)));
        if (ui::SolidButton(trail, ImVec2(std::min(tw, p.x + w - ui::Dp(6.0f) - tx), 0.0f))) *add_file = f.file;
    } else {
        dl->AddText(ImVec2(tx, std::floor(p.y + (rh - ImGui::GetTextLineHeight()) * 0.5f)), ui::kFaint, trail);
    }
    {
        ui::FontScope fs(ui::FontTitle());
        ui::EllipsisTextTip(dl, ImVec2(nx, std::floor(p.y + (rh - ImGui::GetTextLineHeight()) * 0.5f)), tx - ui::Dp(7.0f),
                            f.readable ? ui::kMuted : ui::kFaint, f.name, f.file.c_str());
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
}

// The header of the "Global libraries" list: the caption (its tip: the total and the folder) and, at the right, a small
// folder button that opens the global folder in Explorer.
void GlobalLibrariesCaption(int total)
{
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const std::string tip = std::to_string(total) + (total == 1 ? " global library" : " global libraries") +
                            " in all\nFolder: " + UserLibraryFolderText();
    ListCaption("Global libraries \xC2\xB7 not in this project", tip.c_str());
    const ImVec2 after = ImGui::GetCursorScreenPos();
    const float  side = ui::Dp(20.0f);
    ImGui::SetCursorScreenPos(ImVec2(p0.x + w - side, p0.y + ui::Dp(1.0f)));
    if (ui::IconOnlyButton("##globfolder", LibraryIcon(kGlyphGroup), "Open the global libraries folder in Explorer", side))
        RequestUserFolderReveal();
    ImGui::SetCursorScreenPos(after);
}

// 13-7a (audit C1.1 - C1.4): a fixed "Libraries" section, « at its header's right; the project's
// libraries under IN THIS PROJECT, every .ravlib of the global libraries folder under GLOBAL LIBRARIES; "+ Library"
// and "Import a library file..." side by side (13-77a: one kind of library).
void LibrariesSectionWidgets()
{
    g.gen = SoundStoreGeneration();
    PrepareUserLibraries();
    const SoundStore& store = GetSoundStore(nullptr);
    CurrentLib();
    ui::SectionOpts opts;
    opts.foldable = false;
    opts.right_w = ui::ControlH();
    ui::Section sec;
    const bool  open = ui::BeginSection(sec, "Libraries", opts);
    ui::BeginSectionHeaderRight(sec);
    // 13-7 (audit B2 / C1.1): the mockup's .colbtn, a ghost glyph button.
    if (ui::IconOnlyButton("##collapse1", "\xC2\xAB", "Collapse (Ctrl+B)")) SetLibraryColumn1Collapsed(true);
    ui::EndSectionHeaderRight(sec);
    if (open) {
        std::string                        to_delete, add_file;
        const std::vector<UserLibraryFile> files = UserLibraryFiles();
        // 13-68 v2: the Attached libraries (made from selected sounds by the Spread actions) between them.
        auto category = [](const SoundLibrary& lib) { return lib.attached ? 1 : 0; };  // 13-77a: every other library is the project's
        bool any[3] = {false, false, true};  // Global libraries: always shown
        for (const SoundLibrary& lib : store.libraries) any[category(lib)] = true;
        const bool any_project = any[0] || any[1];
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, ui::Dp(1.0f)));
        for (int cat = 0; cat < 3 && !StoreReplaced(); ++cat) {
            if (!any[cat]) continue;
            const bool        user = cat == 2;
            if (user) GlobalLibrariesCaption(static_cast<int>(files.size()));
            else ListCaption(cat == 1 ? "Attached" : "In this project", cat == 1 ? "Made from selected sounds, one per marker type" : nullptr);
            for (const SoundLibrary& lib : store.libraries) {
                if (user || category(lib) != cat) continue;
                LibraryListRow(store, lib, &to_delete);
                if (StoreReplaced()) break;
            }
            if (user && !StoreReplaced()) {
                int shown = 0;
                for (const UserLibraryFile& f : files) {
                    if (!f.project_uid.empty()) continue;  // already in this project: listed under IN THIS PROJECT
                    UserFileRow(f, &add_file);
                    ++shown;
                }
                if (files.empty()) ui::SubText("No global library yet: use Make it global... on a library");
                else if (shown == 0)
                    ui::SubText((std::string("All ") + std::to_string(files.size()) + " global librar" + (files.size() == 1 ? "y is" : "ies are") +
                                 " in this project.")
                                    .c_str());
            }
        }
        ImGui::PopStyleVar();
        if (!to_delete.empty())
            Later([to_delete] {
            // 2026-10-21: the item rules that played it go back to inherit too (they were left pointing to nothing).
            if (Gesture("Delete library", [&](SoundStore& s) { return DeleteLibrary(s, to_delete); })) ResetStaleRules(nullptr);
        });
        if (!add_file.empty()) Later([add_file] { AddUserLibraryFile(add_file); });
        if (!any_project) ui::SubText("No library in this project yet");
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        // .two: the two add buttons share the width (6 px apart); Import under them, full width.
        const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
        const float sp = ui::Dp(6.0f);
        const float half = std::max(1.0f, std::floor((avail - sp) * 0.5f));
        if (ui::SolidButton("+ Library", ImVec2(half, 0.0f)))
            Later([] {
                std::string uid;
                if (Gesture("Add library", [&](SoundStore& s) { return NewLibrary(s, &uid); })) PickLibrary(uid);
            });
        ui::ItemTipText("A library of this project. Make it global... (its menu) shares it with other projects");
        ImGui::SameLine(0.0f, sp);
        if (ui::SolidButton("Import a library file...", ImVec2(std::max(1.0f, avail - half - sp), 0.0f))) RequestUserLibraryImport();
        ui::ItemTipText("Pick a .ravlib file: it is copied into the global libraries folder and a copy is added to this project");
        DrawLibraryLocateStatus();  // 13-50 (13-11): a Locate scan in progress, with its Cancel
    }
    ui::EndSection(sec);
}

}  // namespace

void DrawLibrariesSection()
{
    LibrariesSectionWidgets();
    g_picks.Run();  // the gestures picked above, the list drawn
}

namespace {

// The rename field of a Switch Groups row, at x on a 28 px row; returns InlineName's result.
int GroupRowRename(float x)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    ImGui::SetCursorScreenPos(ImVec2(x, std::floor(p.y + (ui::RowH() - ui::ControlH()) * 0.5f)));
    const int res = InlineName(p.x + w - x - ui::Dp(4.0f));
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + ui::RowH()));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    return res;
}

// The × of a Switch Groups row (.more, 22 x 20) at the row's right end, shown while it is hovered.
bool RowCross(ImVec2 p, float w, const char* tip)
{
    const float bw = ui::Dp(22.0f), bh = ui::Dp(20.0f);
    bool        hov = false;
    const bool  clicked = RowToolButton("##x", ImVec2(p.x + w - ui::Dp(4.0f) - bw, std::floor(p.y + (ui::RowH() - bh) * 0.5f)),
                                        bw, bh, false, &hov);
    CentredGlyph(ImGui::GetWindowDrawList(), ui::FontTitle(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                 hov ? ui::kText : ui::kMuted, "\xC3\x97");
    ui::ItemTipText(tip);
    return clicked;
}

// 13-7a (audit C2): a fixed "Switch Groups" section, "+ Group" at its header's right; group rows
// (.trow.grp, 28 px: chevron, folder icon, name, value count in faint, × on hover), their value
// rows one level in (18 px; the value dot, name, × on hover), then a dashed "+ value" field.
void SwitchGroupsSectionWidgets()
{
    g.gen = SoundStoreGeneration();
    const SoundStore& store = GetSoundStore(nullptr);
    // A group / value rename whose target is gone (undo) ends, so it never blocks the tree keys.
    if (g.rename == RenameKind::Group || g.rename == RenameKind::Value) {
        const SwitchGroup* rg = FindGroup(store, g.r_a);
        bool alive = rg != nullptr;
        if (rg && g.rename == RenameKind::Value)
            alive = std::any_of(rg->values.begin(), rg->values.end(), [](const SwitchValue& v) { return v.uid == g.r_b; });
        if (!alive) EndRename();
    }
    ui::SectionOpts opts;
    opts.foldable = false;
    opts.right_w = ButtonWidth("+ Group");
    const bool fold_all = store.groups.size() >= 2;  // 13-33: Expand / Collapse all before "+ Group"
    if (fold_all) opts.right_w += ui::FoldAllButtonsWidth() + ImGui::GetStyle().ItemSpacing.x;
    // 13-14 (C2.4): the card fills the rest of the column (.secx.sg { flex:1; min-height:140px }), its
    // body scrolling (the theme's fill_h body, begun after the header's "+ Group").
    opts.fill_h = true;
    opts.fill_min_h = 96.0f;
    ui::Section sec;
    const bool  open_sec = ui::BeginSection(sec, "Switch Groups", opts);
    ui::BeginSectionHeaderRight(sec);
    int fold_click = 0;
    if (fold_all) {
        fold_click = ui::FoldAllButtons("##grpfoldall", g_group_folds.any_closed, g_group_folds.any_open);
        ImGui::SameLine();
    }
    if (ui::SolidButton("+ Group"))
        Later([] {
            std::string gid;
            if (!Gesture("Add group", [&](SoundStore& s) { return AddGroup(s, "Group", &gid); })) return;
            g.rename = RenameKind::Group;
            g.r_a = gid;
            std::snprintf(g.buf, sizeof(g.buf), "%s",
                          FindGroup(GetSoundStore(nullptr), gid) ? FindGroup(GetSoundStore(nullptr), gid)->name.c_str() : "Group");
            g.r_focus = true;
        });
    ui::EndSectionHeaderRight(sec);
    g_group_folds.pending = fold_click;  // 13-33: applied while the rows draw below
    if (open_sec && !StoreReplaced()) {
        std::string  del_group, del_value_group, del_value, add_group, add_name;
        // 13-18: a group default to set (follow: -1 none, 0 keep the Switches' own defaults, 1 clear them).
        std::string  def_group, def_value;
        int          def_follow = -1, def_count = 0;
        bool         sgd_drawn = false;  // the pending band's value row was drawn this frame
        ImDrawList*  dl = ImGui::GetWindowDrawList();
        const float  rh = ui::RowH(), gap = ui::Dp(6.0f), cs = ui::Dp(18.0f), is = ui::Dp(16.0f);
        const ImVec2 spacing0 = ImGui::GetStyle().ItemSpacing;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        g_group_folds.now_open = g_group_folds.now_closed = false;  // 13-33
        bool rav_caption = false;
        for (const SwitchGroup* gp : GroupsInListOrder(store)) {
            // 13-68 v3: RAV's groups after the user's, under their caption: shown "RAV - <name>", never renamed, deleted
            // nor given / stripped of / renamed values by hand (the store gestures refuse them too).
            const SwitchGroup& gr = *gp;
            const bool         rav = gr.rav_owned;
            if (rav && !rav_caption) {
                rav_caption = true;
                ui::SubText("Made and managed by RAV");
            }
            ImGui::PushID(gr.uid.c_str());
            const ImGuiID open_id = ImGui::GetID("##grp");
            const bool    open = GroupRowOpen(open_id);
            const ImVec2  p = ImGui::GetCursorScreenPos();
            const float   w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            const float   cy = p.y + rh * 0.5f;
            const float   x0 = p.x + ui::Dp(kRowPad);
            const float   nx = x0 + cs + gap + is + gap;
            if (g.rename == RenameKind::Group && g.r_a == gr.uid) {
                const int res = GroupRowRename(nx);
                if (res != 0) {
                    const std::string name = g.buf, uid = gr.uid;
                    EndRename();
                    if (res > 0) Later([uid, name] { Gesture("Rename group", [&](SoundStore& s) { return RenameGroup(s, uid, name); }); });
                }
                if (StoreReplaced()) {
                    ImGui::PopID();
                    break;
                }
            } else {
                ImGui::SetNextItemAllowOverlap();
                const bool cur = g.sg_gid == gr.uid && g.sg_vid.empty();
                if (ui::SelectRow("##grprow", cur, 0, rh, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap)) {
                    g.sg_gid = gr.uid;
                    g.sg_vid.clear();
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    g.sg_gid = gr.uid;
                    g.sg_vid.clear();
                    g.sg_menu = true;
                }
                const bool hovered = ui::SelectRowHovered();
                if (rav) ui::ItemTipText("Made and managed by RAV: not renamed, deleted or given values by hand");
                if (!rav && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    g.rename = RenameKind::Group;
                    g.r_a = gr.uid;
                    std::snprintf(g.buf, sizeof(g.buf), "%s", gr.name.c_str());
                    g.r_focus = true;
                }
                ImGui::SetCursorScreenPos(ImVec2(x0, std::floor(cy - cs * 0.5f)));
                if (ui::Chevron("##chev", open, cs)) ImGui::GetStateStorage()->SetBool(open_id, !open);
                // The mockup's group row: a folder icon (ICON.group) before the name.
                DrawLibraryGlyph(dl, ImVec2(x0 + cs + gap, std::floor(cy - is * 0.5f)), is, kGlyphGroup, ui::kMuted);
                float rx = p.x + w - ui::Dp(4.0f);
                if (hovered && !rav) {
                    if (RowCross(p, w, "Delete the group: every Switch on it becomes a Random, its sounds kept")) del_group = gr.uid;
                    rx -= ui::Dp(22.0f) + gap;
                }
                // .rt.dim: the value count, 12 px faint.
                const std::string cnt = std::to_string(gr.values.size());
                const float       cw = ImGui::CalcTextSize(cnt.c_str()).x;
                if (rx - cw > nx + ui::Dp(16.0f)) {
                    rx -= cw;
                    dl->AddText(ImVec2(rx, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f)), ui::kFaint, cnt.c_str());
                    rx -= gap;
                }
                if (gr.by_intensity) {
                    const float tw = ui::SmallTagWidth("Intensity");
                    if (rx - tw > nx + ui::Dp(16.0f)) {
                        rx -= tw;
                        ui::DrawSmallTag(dl, ImVec2(rx, std::floor(cy - ui::SmallTagHeight() * 0.5f)), "Intensity");
                        rx -= gap;
                    }
                }
                ui::FontScope f(ui::FontTitle());
                ui::EllipsisTextTip(dl, ImVec2(nx, std::floor(cy - ImGui::GetTextLineHeight() * 0.5f)), rx, ui::kText, GroupDisplayName(gr));
                ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
                ImGui::Dummy(ImVec2(0.0f, 0.0f));
            }
            if (open && !StoreReplaced()) {
                const float vx0 = p.x + ui::Dp(kRowPad + kIndent);
                const float vnx = vx0 + cs + gap + is + gap;
                // 13-18 D2: the value that plays for a Switch with no default of its own: the group's
                // default (its "default" tag), else the first value (the tag faint).
                const bool gdef_set = std::any_of(gr.values.begin(), gr.values.end(),
                                                  [&](const SwitchValue& x) { return x.uid == gr.default_value; });
                const std::string gdef = gdef_set ? gr.default_value : gr.values.empty() ? std::string() : gr.values.front().uid;
                // Values listed A to Z (case-insensitive); the group's stored order is unchanged.
                std::vector<const SwitchValue*> sorted;
                for (const SwitchValue& sv : gr.values) sorted.push_back(&sv);
                // A group that follows Intensity: its own order, the softest first.
                const std::vector<double> cuts = gr.by_intensity ? IntensityCuts(gr) : std::vector<double>();
                if (!gr.by_intensity) std::stable_sort(sorted.begin(), sorted.end(), [](const SwitchValue* a, const SwitchValue* b) {
                    return std::lexicographical_compare(a->name.begin(), a->name.end(), b->name.begin(), b->name.end(),
                                                        [](char x, char y) {
                                                            return std::tolower(static_cast<unsigned char>(x)) <
                                                                   std::tolower(static_cast<unsigned char>(y));
                                                        });
                });
                for (const SwitchValue* vp_ : sorted) {
                    const SwitchValue& v = *vp_;
                    ImGui::PushID(v.uid.c_str());
                    const ImVec2 vp = ImGui::GetCursorScreenPos();
                    const float  vcy = vp.y + rh * 0.5f;
                    if (g.rename == RenameKind::Value && g.r_a == gr.uid && g.r_b == v.uid) {
                        const int res = GroupRowRename(vnx);
                        if (res != 0) {
                            const std::string name = g.buf, gid = gr.uid, vid = v.uid;
                            EndRename();
                            if (res > 0)
                                Later([gid, vid, name] {
                                    Gesture("Rename value", [&](SoundStore& s) { return RenameValue(s, gid, vid, name); });
                                });
                        }
                        if (StoreReplaced()) {
                            ImGui::PopID();
                            break;
                        }
                    } else {
                        ImGui::SetNextItemAllowOverlap();
                        const bool cur = g.sg_gid == gr.uid && g.sg_vid == v.uid;
                        if (ui::SelectRow("##val", cur, 0, rh, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap)) {
                            g.sg_gid = gr.uid;
                            g.sg_vid = v.uid;
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                            g.sg_gid = gr.uid;
                            g.sg_vid = v.uid;
                            g.sg_menu = true;
                        }
                        const bool hovered = ui::SelectRowHovered();
                        if (!rav && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            g.rename = RenameKind::Value;
                            g.r_a = gr.uid;
                            g.r_b = v.uid;
                            std::snprintf(g.buf, sizeof(g.buf), "%s", v.name.c_str());
                            g.r_focus = true;
                        }
                        // The mockup's value row: the chevron's empty room, a dot (ICON.value), the name.
                        DrawLibraryGlyph(dl, ImVec2(vx0 + cs + gap, std::floor(vcy - is * 0.5f)), is, kGlyphValue, ui::kMuted);
                        float rx = vp.x + w - ui::Dp(4.0f);
                        if (hovered && !rav) {
                            if (RowCross(vp, w, "Remove the value: its sounds go to Unassigned in every Switch on this group")) {
                                del_value_group = gr.uid;
                                del_value = v.uid;
                            }
                            rx -= ui::Dp(22.0f) + gap;
                        }
                        if (v.uid == gdef) {
                            // The tree's "default" tag (.dtag); faint while no default is set.
                            const char* t = "default";
                            const float tw = ui::SmallTagWidth(t);
                            if (rx - tw > vnx + ui::Dp(16.0f)) {
                                rx -= tw;
                                if (!gdef_set) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
                                ui::DrawSmallTag(dl, ImVec2(rx, std::floor(vcy - ui::SmallTagHeight() * 0.5f)), t);
                                if (!gdef_set) ImGui::PopStyleVar();
                                ImGui::SetCursorScreenPos(ImVec2(rx, vp.y));
                                ImGui::Dummy(ImVec2(tw, rh));
                                ui::ItemTipText(gdef_set ? "The group's default value: plays for every Switch on this group that has no "
                                                           "default of its own"
                                                         : "No default set: the first value plays for every Switch on this group that "
                                                           "has no default of its own. Right-click a value to make it the default");
                                rx -= gap;
                            }
                        }
                        if (gr.by_intensity) {  // the Intensity it plays from and to
                            const size_t k = static_cast<size_t>(&v - gr.values.data());
                            char         t[32];
                            std::snprintf(t, sizeof t, "%.0f - %.0f", k ? cuts[k - 1] : 0.0, k < cuts.size() ? cuts[k] : 100.0);
                            const float tw = ImGui::CalcTextSize(t).x;
                            if (rx - tw > vnx + ui::Dp(16.0f)) {
                                dl->AddText(ImVec2(rx - tw, std::floor(vcy - ImGui::GetTextLineHeight() * 0.5f)), ui::kMuted, t);
                                rx -= tw + gap;
                            }
                        }
                        if (!v.roles.empty()) {
                            // 13-23 (D9): its roles, muted ("← toe, toe end"): their events get this value's part.
                            std::string rl = "\xE2\x86\x90 ";
                            for (size_t k = 0; k < v.roles.size(); ++k) rl += (k ? ", " : "") + RoleKeyLabel(v.roles[k]);
                            const float tw = std::min(ImGui::CalcTextSize(rl.c_str()).x + 1.0f, (rx - vnx) * 0.5f);
                            if (tw > ui::Dp(24.0f)) {
                                ui::EllipsisTextTip(dl, ImVec2(rx - tw, std::floor(vcy - ImGui::GetTextLineHeight() * 0.5f)), rx, ui::kMuted, rl,
                                                    "Events with these roles get this value's part, in every sound divided by the group "
                                                    "(right-click \xE2\x80\xBA Roles)");
                                rx -= tw + gap;
                            }
                        }
                        ui::FontScope f(ui::FontTitle());
                        ui::EllipsisTextTip(dl, ImVec2(vnx, std::floor(vcy - ImGui::GetTextLineHeight() * 0.5f)), rx, ui::kText, v.name);
                        ImGui::SetCursorScreenPos(ImVec2(vp.x, vp.y + rh));
                        ImGui::Dummy(ImVec2(0.0f, 0.0f));
                    }
                    if (!StoreReplaced() && g.sgd_gid == gr.uid && g.sgd_vid == v.uid) {
                        // 13-18 D3: the in-place confirm under the value row.
                        sgd_drawn = true;
                        const int n = CountDefaultOverrides(store, gr.uid, v.uid);
                        if (n == 0) {  // nothing left to ask (undo)
                            g.sgd_gid.clear();
                            g.sgd_vid.clear();
                        } else {
                            const ImVec2 bp = ImGui::GetCursorScreenPos();
                            ImGui::SetCursorScreenPos(ImVec2(vx0, bp.y + ui::Dp(2.0f)));
                            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, spacing0);
                            ui::ConfirmBand band;
                            ui::BeginConfirmBand(band, std::max(ui::Dp(40.0f), bp.x + w - vx0 - ui::Dp(4.0f)));
                            char msg[512];
                            if (n == 1)
                                std::snprintf(msg, sizeof(msg), "1 Switch has its own default. Make it follow %s?", v.name.c_str());
                            else
                                std::snprintf(msg, sizeof(msg), "%d Switches have their own default. Make them follow %s?", n,
                                              v.name.c_str());
                            ui::ToneText(msg, ui::kText, true);
                            if (ui::ConfirmButton("Follow##sgdef")) def_follow = 1;
                            ui::ItemTipText("Their own defaults are cleared: they play the group's default");
                            SameLineIfFits(ButtonWidth("Keep theirs"));
                            if (ui::SolidButton("Keep theirs##sgdef")) def_follow = 0;
                            ui::ItemTipText("Only the group's default changes");
                            SameLineIfFits(ButtonWidth("Cancel"));
                            if (ui::SolidButton("Cancel##sgdef")) {
                                g.sgd_gid.clear();
                                g.sgd_vid.clear();
                            }
                            ui::EndConfirmBand(band);
                            ImGui::PopStyleVar();
                            if (def_follow >= 0) {
                                def_count = n;
                                def_group = gr.uid;
                                def_value = v.uid;
                                g.sgd_gid.clear();
                                g.sgd_vid.clear();
                            }
                            const ImVec2 ep = ImGui::GetCursorScreenPos();
                            ImGui::SetCursorScreenPos(ImVec2(bp.x, ep.y + ui::Dp(4.0f)));
                            ImGui::Dummy(ImVec2(0.0f, 0.0f));
                        }
                    }
                    ImGui::PopID();
                }
                if (!StoreReplaced() && !rav) {
                    // .trow.add: the dashed "+ value" field one level in, 170 px; Enter adds the
                    // value (one undo point) and keeps the field for the next one.
                    std::array<char, 128>& buf = g.add_value[gr.uid];
                    const ImVec2           ap = ImGui::GetCursorScreenPos();
                    ImGui::SetCursorScreenPos(ImVec2(vx0, std::floor(ap.y + (rh - ui::ControlH()) * 0.5f)));
                    if (g.add_value_focus == gr.uid) {
                        ImGui::SetKeyboardFocusHere();
                        g.add_value_focus.clear();
                    }
                    const float aw = std::min(ui::Dp(170.0f), std::max(ui::Dp(40.0f), ap.x + w - vx0 - ui::Dp(4.0f)));
                    if (ui::AddField("##addval", "+ value", buf.data(), buf.size(), aw, ImGuiInputTextFlags_EnterReturnsTrue)) {
                        std::string name = buf.data();
                        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
                        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.erase(name.begin());
                        if (!name.empty()) {
                            add_group = gr.uid;
                            add_name = name;
                        }
                    }
                    ui::ItemTipText("Type a value's name, then Enter");
                    ImGui::SetCursorScreenPos(ImVec2(ap.x, ap.y + rh));
                    ImGui::Dummy(ImVec2(0.0f, 0.0f));
                }
            }
            ImGui::PopID();
            if (StoreReplaced() || !add_group.empty()) break;
        }
        ImGui::PopStyleVar();
        // 13-18: a pending band whose value row was not drawn (its group folded) is dropped, so it
        // never comes back later out of context.
        if (!StoreReplaced() && add_group.empty() && !sgd_drawn) {
            g.sgd_gid.clear();
            g.sgd_vid.clear();
        }
        // Antho 2026-10-12: the clicked row renames by F2 or its right-click menu (as the tree's rows), besides the
        // double-click; the menu also deletes it.
        {
            const SwitchGroup* cg = g.sg_gid.empty() ? nullptr : FindGroup(store, g.sg_gid);
            const SwitchValue* cv = nullptr;
            if (cg && !g.sg_vid.empty())
                for (const SwitchValue& v : cg->values)
                    if (v.uid == g.sg_vid) cv = &v;
            if (!cg || (!g.sg_vid.empty() && !cv)) {  // gone (deleted, undone)
                g.sg_gid.clear();
                g.sg_vid.clear();
            }
            const SwitchGroup* pg = g.sgd_gid.empty() ? nullptr : FindGroup(store, g.sgd_gid);
            if (!g.sgd_gid.empty() &&
                (!pg || std::none_of(pg->values.begin(), pg->values.end(), [](const SwitchValue& v) { return v.uid == g.sgd_vid; }))) {
                // its value went (undo)
                g.sgd_gid.clear();
                g.sgd_vid.clear();
            }
            auto start_rename = [&]() {
                if (cg->rav_owned) return;  // 13-68 v3
                g.rename = cv ? RenameKind::Value : RenameKind::Group;
                g.r_a = cg->uid;
                g.r_b = cv ? cv->uid : std::string();
                std::snprintf(g.buf, sizeof(g.buf), "%s", cv ? cv->name.c_str() : cg->name.c_str());
                g.r_focus = true;
            };
            if (cg && !StoreReplaced() && g.rename == RenameKind::None && !ImGui::GetIO().WantTextInput &&
                ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                ImGui::IsKeyPressed(ImGuiKey_F2, false))
                start_rename();
            if (g.sg_menu) {
                g.sg_menu = false;
                ImGui::OpenPopup("##sgmenu");
            }
            if (ui::BeginMenuPopup("##sgmenu")) {
                if (!cg) ImGui::CloseCurrentPopup();  // its row went (undo)
                const bool rav = cg && cg->rav_owned;  // 13-68 v3: RAV's group: nothing renamed, deleted or given values
                if (cg && ImGui::MenuItem("Rename", "F2", false, !rav && !StoreReplaced() && g.rename == RenameKind::None)) start_rename();
                if (cg && !cv && ImGui::MenuItem("Delete group", nullptr, false, !rav)) del_group = cg->uid;
                if (cg && cv) {
                    // 13-18 D2 / D3: the group's default; asks first when Switches have their own.
                    const bool is_def = cg->default_value == cv->uid;
                    if (ImGui::MenuItem("Make default", nullptr, is_def, !is_def && !rav)) {  // 13-68 v3: not RAV's
                        if (CountDefaultOverrides(store, cg->uid, cv->uid) == 0) {
                            def_group = cg->uid;
                            def_value = cv->uid;
                            def_follow = 0;
                        } else {
                            g.sgd_gid = cg->uid;
                            g.sgd_vid = cv->uid;
                        }
                    }
                    ui::ItemTipText("Plays for every Switch on this group that has no default of its own");
                    // 13-23 (D9): Roles ▸ -- which events (by role) get this value's part in every sound divided
                    // by the group. A role belongs to one value: one used by another shows "(→ Back)" and moves.
                    ui::MenuSeparator();
                    if (ui::BeginSubMenu("Roles", !rav)) {
                        const std::vector<std::string>& keys = LibraryRoleKeys();
                        const size_t                    nb = std::min(LibraryBuiltinRoleCount(), keys.size());
                        ui::MenuCaption(("Roles \xE2\x86\x92 " + cv->name).c_str());
                        for (size_t i = 0; i < keys.size(); ++i) {
                            if (i == nb) {
                                ui::MenuSeparator();
                                ui::MenuCaption("Custom roles");
                            }
                            const std::string& key = keys[i];
                            const SwitchValue* owner = nullptr;
                            for (const SwitchValue& o : cg->values)
                                if (std::find(o.roles.begin(), o.roles.end(), key) != o.roles.end()) owner = &o;
                            const bool        on = owner == cv;
                            const std::string hint = owner && !on ? "(\xE2\x86\x92 " + owner->name + ")" : std::string();
                            const std::string label = RoleKeyLabel(key) + "##role" + key;
                            if (ui::MenuEntry(label.c_str(), hint.empty() ? nullptr : hint.c_str(), on)) {
                                const std::string gid = cg->uid, vid = cv->uid, gname = GroupDisplayName(*cg), vname = cv->name;
                                const std::string toast = on ? gname + ": " + RoleKeyLabel(key) + " removed from " + vname
                                                             : gname + ": " + RoleKeyLabel(key) + " \xE2\x86\x92 " + vname +
                                                                   (owner ? " (moved from " + owner->name + ")" : std::string());
                                Later([gid, vid, key, toast] {
                                    Gesture("Roles", [&](SoundStore& s) { return ToggleGroupRole(s, gid, vid, key); }, toast);
                                });
                            }
                        }
                        ui::ToneText("One undo point per change. A role belongs to one value of the group.", ui::kFaint, true, ui::Dp(200.0f));
                        ImGui::EndMenu();
                    }
                }
                if (cg && cv) ui::MenuSeparator();
                if (cg && cv && ImGui::MenuItem("Remove value", nullptr, false, !rav)) {
                    del_value_group = cg->uid;
                    del_value = cv->uid;
                }
                ui::EndMenuPopup();
            }
        }
        if (!StoreReplaced() && def_follow >= 0 && !def_group.empty()) {
            const SwitchGroup* dg = FindGroup(store, def_group);
            std::string        vname;
            if (dg)
                for (const SwitchValue& v : dg->values)
                    if (v.uid == def_value) vname = v.name;
            std::string toast = vname + " is the group's default";
            if (def_follow == 1)
                toast += def_count == 1 ? " \xC2\xB7 1 Switch follows it" : " \xC2\xB7 " + std::to_string(def_count) + " Switches follow it";
            Later([def_group, def_value, def_follow, toast] {
                Gesture(
                    "Make group default",
                    [&](SoundStore& s) { return SetGroupDefault(s, def_group, def_value, def_follow == 1); }, toast);
            });
        }
        if (!StoreReplaced() && !del_group.empty())
            Later([del_group] { Gesture("Delete group", [&](SoundStore& s) { return DeleteGroup(s, del_group); }); });
        if (!StoreReplaced() && !del_value.empty())
            Later([del_value_group, del_value] {
                Gesture("Remove value", [&](SoundStore& s) { return DeleteValue(s, del_value_group, del_value); });
            });
        if (!StoreReplaced() && !add_group.empty())
            Later([add_group, add_name] {
                std::string vid;
                if (!Gesture("Add value", [&](SoundStore& s) { return AddValue(s, add_group, add_name, &vid); })) return;
                g.add_value[add_group].fill('\0');
                g.add_value_focus = add_group;  // type the next one
            });
        if (!StoreReplaced() && store.groups.empty()) ui::SubText("No Switch Group yet");
        if (!StoreReplaced()) {  // 13-33: what the buttons offer next frame
            g_group_folds.any_open = g_group_folds.now_open;
            g_group_folds.any_closed = g_group_folds.now_closed;
        }
    }
    g_group_folds.pending = 0;
    ui::EndSection(sec);  // ends the body too
}

}  // namespace

void DrawSwitchGroupsSection()
{
    SwitchGroupsSectionWidgets();
    g_picks.Run();  // the gestures picked above, the groups drawn
}

// ---- Column 2 -----------------------------------------------------------------------------------

namespace {

// 13-7a (audit C3.1): the tree's header (.pane-h, 28 px): the library's 8 px dot, its name as an
// inline title (14 px 600, transparent until hovered: typing renames it, one undo point), the ▾
// library switcher while column 1 is collapsed, then the ⋯ menu (Export / Locate / Refresh for a
// User Library, Delete).
void TreeHeader(const SoundLibrary& lib)
{
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float  hh = ui::Dp(28.0f), gap = ui::Dp(8.0f), bs = ui::ControlH();
    const bool   switcher = LibraryColumn1Collapsed();
    dl->AddCircleFilled(ImVec2(p.x + ui::Dp(4.0f), p.y + hh * 0.5f), ui::Dp(4.0f), LibDot(lib.color));
    const float tx = p.x + ui::Dp(8.0f) + gap;
    const float right = (switcher ? bs + ui::Dp(4.0f) : 0.0f) + bs + gap;
    const float tw = std::max(ui::Dp(40.0f), p.x + w - tx - right);
    const ImGuiID title_id = ImGui::GetID("##libtitle");
    if (ImGui::GetActiveID() != title_id) {  // shows the name, unless it is being typed
        g.title_lib = lib.uid;
        std::snprintf(g.title, sizeof(g.title), "%s", lib.name.c_str());
    }
    ImGui::SetCursorScreenPos(ImVec2(tx, p.y));
    ui::TitleField("##libtitle", g.title, sizeof(g.title), tw);
    if (ImGui::IsItemDeactivated()) {
        // The library typed into (another may be shown by now: a click in column 1 ended the typing).
        std::string         name = g.title;
        const std::string   uid = g.title_lib;
        const SoundLibrary* typed = FindLibrary(GetSoundStore(nullptr), uid);
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
        if (typed && !name.empty() && name != typed->name)
            Later([uid, name] { Gesture("Rename library", [&](SoundStore& s) { return RenameLibrary(s, uid, name); }); });
        g.title_lib.clear();
        if (StoreReplaced()) {
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + hh));
            return;
        }
    }
    const float by = std::floor(p.y + (hh - bs) * 0.5f);
    float       bx = p.x + w - bs;
    if (switcher) {
        ImGui::SetCursorScreenPos(ImVec2(bx - bs - ui::Dp(4.0f), by));
        if (ui::IconOnlyButton("##libswitch", "\xE2\x96\xBE", "Show another library")) ImGui::OpenPopup("##libswitchmenu");
        if (ui::BeginMenuPopup("##libswitchmenu")) {
            ui::MenuCaption("Libraries");
            for (const SoundLibrary& l : GetSoundStore(nullptr).libraries) {
                ImGui::PushID(l.uid.c_str());
                if (ImGui::MenuItem(l.name.c_str(), nullptr, l.uid == g.lib)) PickLibrary(l.uid);
                ImGui::PopID();
            }
            ui::EndMenuPopup();
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(bx, by));
    if (ui::IconOnlyButton("##libmore", "\xE2\x8B\xAF", "Library menu", 0.0f, ImGui::IsPopupOpen("##libheadmenu")))
        ImGui::OpenPopup("##libheadmenu");
    std::string to_delete;
    if (ui::BeginMenuPopup("##libheadmenu")) {
        LibraryMenuItems(lib, &to_delete, false);
        ui::EndMenuPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + hh));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    if (!to_delete.empty())
        Later([to_delete] {
            // 2026-10-21: the item rules that played it go back to inherit too (they were left pointing to nothing).
            if (Gesture("Delete library", [&](SoundStore& s) { return DeleteLibrary(s, to_delete); })) ResetStaleRules(nullptr);
        });
}

void LibraryTreeWidgets()
{
    g.gen = SoundStoreGeneration();
    g.tree_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);  // column 2 and its tree
    if (g.tree_focused) {  // the Switch Groups row picked last lets go (its F2 / highlight)
        g.sg_gid.clear();
        g.sg_vid.clear();
    }
    const SoundLibrary* lib = CurrentLib();
    if (!lib) {
        ui::SubText("No library yet");
        if (ui::SolidButton("+ Library##tree"))
            Later([] {
                std::string uid;
                if (Gesture("Add library", [&](SoundStore& s) { return NewLibrary(s, &uid); })) g.lib = uid;
            });
        return;
    }
    TreeHeader(*lib);
    lib = CurrentLib();
    if (!lib || StoreReplaced()) return;
    if (g.hooks.sync_card) g.hooks.sync_card(lib->uid);  // 13-35: the Placed sounds card
    // 13-7a (audit C3.2): the toolbar in its well; the pane's gap under it (no separator).
    Toolbar(*lib);
    if (!StoreReplaced()) TreeKeys(*lib);  // after a toolbar gesture `lib` is stale
    lib = CurrentLib();  // a gesture above rewrote the store
    if (!lib) return;
    // 13-17c: the search field under the toolbar filters the tree as you type.
    {  // Antho 2026-10-13: an × at its right clears it
        const float bs = ui::ControlH(), sp = ImGui::GetStyle().ItemSpacing.x;
        ui::TextField("##treesearch", "Search nodes", g.search, sizeof g.search,
                      std::max(ui::Dp(40.0f), ImGui::GetContentRegionAvail().x - bs - sp), ImGuiInputTextFlags_EscapeClearsAll);
        ImGui::SameLine(0.0f, sp);
        ImGui::BeginDisabled(g.search[0] == '\0');
        if (ui::IconOnlyButton("##treesearchx", "\xE2\x9C\x95", "Clear the search (Esc)")) g.search[0] = '\0';
        ImGui::EndDisabled();
    }
    ReadTreeFolds(*lib);  // 13-32: the saved folds first (the fold-all row reads them)
    TreeFoldAllRow(*lib, g.search[0] != '\0');  // 13-33
    const std::string search = g.search;
    SyncTreeFolds(*lib);  // 13-32: written when they change

    // Antho 2026-10-12: every container starts open (the whole hierarchy shows); ▶ folds one. BuildTreeRows takes
    // the open set: every container not folded ("!root" marks a folded root).
    std::set<std::string> open;
    for (const SoundNode& n : lib->nodes)
        if (n.type != SoundNodeType::Sound && !g.closed.count(n.uid)) open.insert(n.uid);
    if (g.closed.count(lib->root)) open.insert("!root");
    g.rows = BuildTreeRows(GetSoundStore(nullptr), *lib, open, search);
    // 13-17b: a node that just appeared (added, duplicated, dropped, brought back by an undo) is
    // scrolled into view, just enough (DrawRow); a library switch never scrolls.
    {
        std::set<std::string> now;
        for (const SoundNode& n : lib->nodes) now.insert(n.uid);
        if (g.known_lib == lib->uid && now != g.known_nodes)
            for (const TreeRow& r : g.rows)
                if (!r.node.empty() && !g.known_nodes.count(r.node)) {
                    g.scroll_to = r.row;
                    g.has_scroll_to = true;
                    g.scroll_centre = false;
                    break;
                }
        g.known_lib = lib->uid;
        g.known_nodes = std::move(now);
    }
    // The selection is pruned against the rows shown (an undo may remove uids; 13-17c: a search
    // keeps only the rows it shows, so Delete / Cut never act on a hidden row).
    g.sel.erase(std::remove_if(g.sel.begin(), g.sel.end(),
                               [&](const LibraryRow& s) {
                                   for (const TreeRow& r : g.rows)
                                       if (r.row == s && (r.kind == TreeRowKind::Node || r.kind == TreeRowKind::Value))
                                           return false;
                                   return true;
                               }),
                g.sel.end());
    // A row rename whose row is no longer shown (collapsed, undone, other library) ends, so the
    // tree keys are not blocked by an invisible field.
    if (g.rename == RenameKind::Row) {
        bool shown = g.r_a == lib->uid;
        if (shown) {
            shown = false;
            for (const TreeRow& r : g.rows)
                if (r.row == g.r_row && (r.kind == TreeRowKind::Node || r.kind == TreeRowKind::Value)) shown = true;
        }
        if (!shown) EndRename();
    }

    if (ImGui::BeginChild("##treerows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        if (!ImGui::IsAnyItemActive() && !ImGui::GetDragDropPayload() && ImGui::IsWindowHovered() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
            g.sel.clear();
        // The tree's rows touch (.tree gap 0).
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        g.row_menu_open = ImGui::IsPopupOpen("##rowmenu");
        const std::vector<TreeRow> rows = g.rows;  // a gesture may rebuild g.rows
        g.gaps.clear();
        g.hidden_gaps.clear();
        std::set<std::string> shown;
        for (const TreeRow& r : rows)
            if (!r.node.empty()) shown.insert(r.node);
        for (const LibraryGap& gp : CheckLibrary(GetSoundStore(nullptr), *lib).warnings) {
            std::string& t = g.gaps[gp.node];
            t += (t.empty() ? "" : "\n") + gp.reason;
            if (!shown.count(gp.node)) g.hidden_gaps.push_back(gp);
        }
        for (size_t i = 0; i < rows.size() && !StoreReplaced(); ++i) {
            const SoundLibrary* cur = FindLibrary(GetSoundStore(nullptr), g.lib);
            if (!cur) break;
            DrawRow(*cur, rows[i], i);
        }
        ImGui::PopStyleVar();
        lib = FindLibrary(GetSoundStore(nullptr), g.lib);
        const SoundNode* root = lib ? FindNode(*lib, lib->root) : nullptr;
        if (!search.empty() && rows.empty()) ui::SubText("No node matches");  // 13-17c
        else if (!StoreReplaced() && root && root->type != SoundNodeType::Switch && ChildrenOf(*lib, root->uid).empty())
            EmptyLibraryHint(*lib);
        lib = FindLibrary(GetSoundStore(nullptr), g.lib);
        if (!StoreReplaced() && lib && FindNode(*lib, lib->root)) EmptySpaceDropTarget(*lib);
        if (!ImGui::GetDragDropPayload()) g.hover_uid.clear();
        if (g.open_row_menu) {
            ImGui::OpenPopup("##rowmenu");
            g.open_row_menu = false;
        }
        if (const SoundLibrary* cur = FindLibrary(GetSoundStore(nullptr), g.lib)) RowMenu(*cur);
        // 13-17b: a gesture's frame stops drawing rows; the tree keeps its last full height so ImGui
        // does not clamp the scroll to the rows drawn (the tree jumped to the top).
        const float y = ImGui::GetCursorPosY();
        if (!StoreReplaced()) g.rows_h = y;
        else if (g.rows_h > y) ImGui::Dummy(ImVec2(0.0f, g.rows_h - y));
    }
    ImGui::EndChild();
}

// ---- Column 3: several rows selected ------------------------------------------------------------

// 13-7a (audit C6): the title "N rows selected" (15 / 600) and what they are, "Make them default"
// above the card, then the fixed "Change them all at once · one undo point" card: Type (with
// "mixed" in warn), the "Switch on" select, "Put into".
void LibraryBatchPanelWidgets()
{
    g.gen = SoundStoreGeneration();
    const SoundStore& store = GetSoundStore(nullptr);
    const SoundLibrary* lib = FindLibrary(store, g.lib);
    if (!lib) return;
    const std::vector<LibraryRow> rows = g.sel;
    // The common type of the selected containers (-1 = mixed or none).
    int common = -2;
    std::string common_group;
    int values = 0, containers = 0, sounds = 0, empty_values = 0;
    for (const LibraryRow& r : rows) {
        if (RowIsValue(*lib, r)) ++values;
        if (const SoundNode* shown = FindNode(*lib, RowNode(*lib, r)))
            (shown->type == SoundNodeType::Sound ? sounds : containers) += 1;
        else
            ++empty_values;
        // Bug 3: a Switch's value rows (a select-all) act on their Switch, as SetRowsType does.
        const SoundNode* n = FindNode(*lib, RowTypeNode(*lib, r));
        if (!n || n->type == SoundNodeType::Sound) continue;
        const int t = n->type == SoundNodeType::Random ? 0 : n->type == SoundNodeType::Blend ? 1 : 2;
        if (common == -2) {
            common = t;
            common_group = n->group_uid;
        } else if (common != t || (t == 2 && common_group != n->group_uid)) {
            common = -1;
        }
    }
    {
        const std::string title = std::to_string(rows.size()) + " rows selected";
        ui::FontScope     f(ui::FontPaneTitle());
        const ImVec2      p = ImGui::GetCursorScreenPos();
        const float       w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
        ImGui::Dummy(ImVec2(w, ImGui::GetTextLineHeight()));
        ui::EllipsisTextTip(ImGui::GetWindowDrawList(), p, p.x + w, ui::kText, title);
    }
    std::string sum;
    auto part = [&](int count, const char* one, const char* many) {
        if (count <= 0) return;
        if (!sum.empty()) sum += " \xC2\xB7 ";
        sum += std::to_string(count) + " " + (count == 1 ? one : many);
    };
    part(containers, "container", "containers");
    part(sounds, "sound", "sounds");
    part(empty_values, "empty value", "empty values");
    if (!sum.empty()) ui::SubText(sum.c_str());
    if (values == 0) ImGui::BeginDisabled();
    if (ui::SolidButton("Make them default (one per Switch)")) Later([rows] { DoMakeDefault(rows); });
    if (values == 0) ImGui::EndDisabled();
    ui::ItemTipText(values ? "One default per Switch" : "Select Switch value rows first");
    if (StoreReplaced()) return;
    ui::SectionOpts opts;
    opts.foldable = false;
    opts.suffix = "\xC2\xB7 one undo point";
    ui::Section sec;
    if (ui::BeginSection(sec, "Change them all at once", opts)) {
        static const char* const kTypes[3] = {"Random", "Blend", "Switch"};
        int sel = common >= 0 ? common : -1;
        ui::LabelRow("Type", ui::Dp(150.0f));
        const int was = sel;
        const ui::Icon kTypeIcons[3] = {TypeIcon(SoundNodeType::Random), TypeIcon(SoundNodeType::Blend),
                                        TypeIcon(SoundNodeType::Switch)};
        if (ui::Segmented("##batchtype", kTypes, 3, &sel, 0.0f, -1, kTypeIcons)) {
            if (sel == 0) Later([rows] { DoSetType(rows, SoundNodeType::Random, {}); });
            else if (sel == 1) Later([rows] { DoSetType(rows, SoundNodeType::Blend, {}); });
            else ImGui::OpenPopup("##batchswitch");
        } else if (was == 2 && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ui::SegmentedHovered() == 2 &&
                   !ImGui::IsPopupOpen("##batchswitch")) {
            // Bug 3: all already Switch, the segment does not "change": it still picks the group.
            ImGui::OpenPopup("##batchswitch");
        }
        if (common == -1) {
            // The mockup's "mixed": 11 px in warn.
            ui::FontScope f(ui::FontSmall());
            SameLineIfFits(ui::TextWidth("mixed"));
            const float y = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(y + std::max(0.0f, (ui::ControlH() - ImGui::GetTextLineHeight()) * 0.5f));
            ui::ToneText("mixed", ui::kWarn);
        }
        if (ui::BeginMenuPopup("##batchswitch")) {
            ui::MenuCaption("Switch on");
            const std::string gid = GroupMenuItems(false, nullptr);
            if (!gid.empty()) Later([rows, gid] { BatchSwitchOn(rows, gid); });
            ui::EndMenuPopup();
        }
        const SwitchGroup* cg = common == 2 ? FindGroup(store, common_group) : nullptr;
        ui::LabelRow("Switch on", ui::Dp(160.0f));
        if (ui::BeginComboStyled("##batchswitch2", cg ? cg->name.c_str() : "Choose a Switch Group...", ui::Dp(160.0f))) {
            const std::string gid = GroupMenuItems(false, nullptr);
            if (!gid.empty()) Later([rows, gid] { BatchSwitchOn(rows, gid); });
            ui::EndComboStyled();
        }
        ui::ItemTipText("Also converts the Random and Blend containers");
        ui::LabelRow("Put into", MenuButtonWidth("Put into"));
        if (MenuButton("Put into")) ImGui::OpenPopup("##putinto");
        if (ui::BeginMenuPopup("##putinto")) {
            if (ui::IconMenuItem(TypeIcon(SoundNodeType::Random), "New Random")) Later([rows] { DoWrap(rows, SoundNodeType::Random, {}); });
            if (ui::IconMenuItem(TypeIcon(SoundNodeType::Blend), "New Blend")) Later([rows] { DoWrap(rows, SoundNodeType::Blend, {}); });
            if (ui::IconBeginMenu(TypeIcon(SoundNodeType::Switch), "New Switch on")) {
                const std::string gid = GroupMenuItems(false, nullptr);
                if (!gid.empty()) Later([rows, gid] { DoWrap(rows, SoundNodeType::Switch, gid); });
                ImGui::EndMenu();
            }
            ImGui::Separator();
            for (size_t ni = 0; !StoreReplaced() && ni < lib->nodes.size(); ++ni) {
                const SoundNode& n = lib->nodes[ni];
                if (n.type != SoundNodeType::Random && n.type != SoundNodeType::Blend) continue;
                DropTarget to;
                to.lib = lib->uid;
                to.row = RowOfNode(*lib, n.uid);
                to.mode = DropMode::Into;
                const bool ok = CanDrop(store, lib->uid, rows, to);
                ImGui::PushID(n.uid.c_str());
                if (ui::IconMenuItem(TypeIcon(n.type), n.name.c_str(), TypeWord(n.type), false, ok))
                    Later([lib_uid = lib->uid, rows, to, name = n.name] {
                        Gesture("Put into " + name, [&](SoundStore& s) { return MoveRows(s, lib_uid, rows, to, nullptr); });
                    });
                ImGui::PopID();
            }
            ui::EndMenuPopup();
        }
    }
    ui::EndSection(sec);
}

}  // namespace

void DrawLibraryTree()
{
    LibraryTreeWidgets();
    g_picks.Run();  // the gestures picked above (toolbar, rows, menus, drops, keys), the tree drawn
}

void DrawLibraryBatchPanel()
{
    LibraryBatchPanelWidgets();
    g_picks.Run();  // the gestures picked above, the panel drawn
}

// ---- Seams --------------------------------------------------------------------------------------

const std::string& SelectedLibraryUid()
{
    CurrentLib();
    return g.lib;
}

const std::vector<LibraryRow>& SelectedLibraryRows() { return g.sel; }

std::string SelectedGroupUid() { return g.sg_vid.empty() ? g.sg_gid : std::string(); }

void SelectLibraryRow(const std::string& lib_uid, const LibraryRow& row)
{
    if (g.lib != lib_uid) g.has_anchor = false;
    g.sg_gid.clear();
    g.sg_vid.clear();
    g.lib = lib_uid;
    g.search[0] = '\0';  // 13-21: a search would prune the row picked here
    g.scroll_to = row;
    g.has_scroll_to = true;
    g.scroll_centre = true;
    if (const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), lib_uid)) {
        ReadTreeFolds(*lib);  // 13-32: before the reveal opens its way (a later first read would fold it again)
        const std::string n = RowNode(*lib, row);
        if (!n.empty()) {
            RevealNode(*lib, n);
        } else if (!row.parent.empty()) {  // 13-42: an empty value row: its Switch open, and the way to it
            g.closed.erase(row.parent);
            RevealNode(*lib, row.parent);
        }
    }
    SelectOnly(row);
}

void ShowInLibrary(const std::string& lib_uid, const LibraryRow& row)
{
    if (FindLibrary(GetSoundStore(nullptr), lib_uid)) SelectLibraryRow(lib_uid, row);
    SetViewMode(ViewMode::Library);
}

std::string LibraryRowNode()
{
    if (g.sel.size() != 1) return {};
    const SoundLibrary* lib = FindLibrary(GetSoundStore(nullptr), g.lib);
    return lib ? RowNode(*lib, g.sel.front()) : std::string();
}

void SetLibraryTreeHooks(const LibraryTreeHooks& hooks) { g.hooks = hooks; }

bool LibraryTreeTakesArrows()
{
    return g.tree_focused && g.rename == RenameKind::None && !g.rows.empty();
}
const LibraryTreeHooks& GetLibraryTreeHooks() { return g.hooks; }

const std::vector<std::string>& LibraryRoleKeys()
{
    static std::vector<std::string> keys;
    static int                      frame = -1000;
    const int                       f = ImGui::GetFrameCount();
    if (keys.empty() || f - frame >= 60 || f < frame) {
        frame = f;
        std::vector<std::string> custom;
        for (const CustomRole& c : GetCustomRoles(RulesResourceRoot())) custom.push_back(c.key);
        keys = RoleMenuKeys(custom);
    }
    return keys;
}

size_t LibraryBuiltinRoleCount() { return RoleMenuKeys({}).size(); }

void ToggleLibraryKitPart(const std::string& lib_uid, const std::string& part)
{
    const std::string uid = lib_uid, id = part;
    Later([uid, id] {
        Gesture("Set library kit", [&](SoundStore& st) {
            SoundLibrary* l = FindLibrary(st, uid);
            if (!l) return false;
            std::vector<std::string> parts = l->kit;
            if (KitServes(*l, id)) parts.erase(std::remove(parts.begin(), parts.end(), id), parts.end());
            else parts.push_back(id);
            if (!SetKitParts(*l, parts)) return false;
            l->kit_offered = true;  // set by hand here: no "use it?" offer later
            return true;
        });
    });
}

}  // namespace rav

#endif  // _WIN32
