// SPDX-License-Identifier: MIT
//
// See sound_tracks.h (13-11 decision 12, story 13-13).

#include "sound_tracks.h"

#ifdef _WIN32

#include <algorithm>
#include <map>
#include <set>

#include "ravlib.h"
#include "sound_record.h"
#include "sound_project.h"

namespace rav {

namespace {

using InsertTrackAtIndexFn = void (*)(int idx, bool want_defaults);
using SetMediaTrackInfoValueFn = bool (*)(MediaTrack* tr, const char* parm, double v);
using MoveMediaItemToTrackFn = bool (*)(MediaItem* item, MediaTrack* desttr);

InsertTrackAtIndexFn     f_insert_track = nullptr;
SetMediaTrackInfoValueFn f_set_track = nullptr;
MoveMediaItemToTrackFn   f_move_item = nullptr;

// 13-16 (B7): the mark of a track RAV made for sounds, saved with the track.
constexpr const char* kTrackMarkExt = "P_EXT:RAV_TRACK";

// ---- 13-16: the gesture's marks and lanes ----

int                                g_batch = 0;
bool                               g_marks_read = false;
std::map<std::string, MediaTrack*> g_marks;  // mark -> track, the batch's (read once)
struct LaneItem {
    double     start = 0.0, end = 0.0;
    MediaItem* item = nullptr;
    // 13-62h review (R1): its fades, and the placement its tag names (read only when it may crossfade, GroupOf).
    double      fin = 0.0, fout = 0.0;
    std::string group;
    bool        group_read = false;
};
std::map<MediaTrack*, std::vector<LaneItem>> g_lanes;  // track -> its items, the batch's

// The project's placed sounds as RankHomes reads them (`g_placed_item`: the item of each), the batch's.
std::vector<PlacedSound>             g_placed;
std::vector<MediaItem*>              g_placed_item;
bool                                 g_placed_read = false;
std::map<std::string, SoundKind>     g_node_kinds;  // a Library node -> its half of the kind ("lib" "" = not one to follow)

std::string ReadMark(MediaTrack* tr)
{
    char buf[4096] = {};  // P_EXT copies the whole stored value
    if (!tr || !GetSetMediaTrackInfo_String(tr, kTrackMarkExt, buf, false)) return {};
    return buf;
}

void SetTrackText(MediaTrack* tr, const char* key, const std::string& text)
{
    std::vector<char> buf(text.begin(), text.end());
    buf.push_back('\0');
    GetSetMediaTrackInfo_String(tr, key, buf.data(), true);
}

// Marks a track RAV just made.
void WriteMark(MediaTrack* tr, const std::string& mark)
{
    if (!tr || mark.empty()) return;
    SetTrackText(tr, kTrackMarkExt, mark);
    g_marks[mark] = tr;
}

std::string TrackGuidText(MediaTrack* tr)
{
    char buf[64] = {};
    if (!tr || !GetSetMediaTrackInfo_String(tr, "GUID", buf, false)) return {};
    return buf;
}

// The project's marks, and every track's GuidTrackMark (a RAV track with no mark, 13-11's "layer
// N", is found by it): read once a batch, every call outside one.
std::map<std::string, MediaTrack*>& Marks(ReaProject* proj)
{
    if (g_batch > 0 && g_marks_read) return g_marks;
    g_marks.clear();
    const int n = CountTracks(proj);
    for (int i = 0; i < n; ++i) {
        MediaTrack*       t = GetTrack(proj, i);
        const std::string m = ReadMark(t);
        if (!m.empty() && !g_marks.count(m)) g_marks[m] = t;  // the first one when copied
        const std::string g = TrackGuidText(t);
        if (!g.empty()) g_marks[GuidTrackMark(g)] = t;
    }
    g_marks_read = g_batch > 0;
    return g_marks;
}

LaneItem SpanItem(MediaItem* it)
{
    LaneItem li;
    li.item = it;
    li.start = GetMediaItemInfo_Value(it, "D_POSITION");
    li.end = li.start + GetMediaItemInfo_Value(it, "D_LENGTH");
    li.fin = GetMediaItemInfo_Value(it, "D_FADEINLEN");
    li.fout = GetMediaItemInfo_Value(it, "D_FADEOUTLEN");
    return li;
}

// 13-62h review (R1): the placement an item is a piece of (its tag), read once.
const std::string& GroupOf(LaneItem& l)
{
    if (!l.group_read) {
        PlacedTag tag;
        l.group = l.item && ReadPlacedTag(l.item, &tag) ? PlacementGroup(tag) : std::string();
        l.group_read = true;
    }
    return l.group;
}

LaneSpan SpanOf(const LaneItem& l)
{
    LaneSpan s;
    s.start = l.start;
    s.end = l.end;
    s.fade_in = l.fin;
    s.fade_out = l.fout;
    if (l.group_read) s.group = l.group;
    return s;
}

// The items of a track (cached in a batch).
std::vector<LaneItem>& LaneItems(MediaTrack* tr)
{
    static std::vector<LaneItem> scratch;
    std::vector<LaneItem>*       out = &scratch;
    if (g_batch > 0) {
        auto hit = g_lanes.find(tr);
        if (hit != g_lanes.end()) return hit->second;
        out = &g_lanes[tr];
    }
    out->clear();
    const int n = tr ? CountTrackMediaItems(tr) : 0;
    for (int i = 0; i < n; ++i)
        if (MediaItem* it = GetTrackMediaItem(tr, i)) out->push_back(SpanItem(it));
    return *out;
}

void DropLaneItem(MediaItem* it)
{
    for (auto& kv : g_lanes)
        kv.second.erase(std::remove_if(kv.second.begin(), kv.second.end(), [it](const LaneItem& l) { return l.item == it; }),
                        kv.second.end());
}

// The spans of a track's items but `skip`, in the track's order. 13-62h review (R1): an item that may crossfade
// with another one there or with `cand` (the item being settled) carries its placement (its tag read once), so the
// pieces of one placement crossfading at a Gap count as butted.
std::vector<LaneSpan> SpansOn(MediaTrack* tr, MediaItem* skip, const LaneSpan* cand = nullptr)
{
    std::vector<LaneItem>& items = LaneItems(tr);
    std::vector<size_t>    idx;
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].item != skip) idx.push_back(i);
    std::vector<size_t> by = idx;
    std::stable_sort(by.begin(), by.end(), [&](size_t x, size_t y) { return items[x].start < items[y].start; });
    std::vector<bool> need(items.size(), false);
    for (size_t k = 0; k < by.size(); ++k) {
        const LaneSpan x = SpanOf(items[by[k]]);
        for (size_t j = k + 1; j < by.size() && items[by[j]].start < x.end; ++j)
            if (MayCrossfade(x, SpanOf(items[by[j]]))) need[by[k]] = need[by[j]] = true;
        if (cand && !cand->group.empty() && MayCrossfade(x, *cand)) need[by[k]] = true;
    }
    std::vector<LaneSpan> out;
    for (size_t i : idx) {
        if (need[i]) GroupOf(items[i]);
        out.push_back(SpanOf(items[i]));
    }
    return out;
}

// The span of `item` as a candidate for a lane: its placement read when it has a fade (it may crossfade).
LaneSpan CandidateSpan(MediaItem* item)
{
    LaneItem l = SpanItem(item);
    if (l.fin > 0.0 || l.fout > 0.0) GroupOf(l);
    return SpanOf(l);
}

// Moves `it` to `tr` (the lane cache in step). False when REAPER refused.
bool MoveToTrack(MediaItem* it, MediaTrack* tr)
{
    if (GetMediaItem_Track(it) != tr && (!f_move_item || !f_move_item(it, tr))) return false;
    if (g_batch > 0) {
        DropLaneItem(it);
        auto hit = g_lanes.find(tr);
        if (hit != g_lanes.end()) hit->second.push_back(SpanItem(it));
    }
    return true;
}

// The spill children of the track marked `base`, by k.
std::vector<std::pair<int, MediaTrack*>> LanesOf(ReaProject* proj, const std::string& base)
{
    std::vector<std::pair<int, MediaTrack*>> out;
    const std::map<std::string, MediaTrack*>& marks = Marks(proj);
    const std::string                         prefix = LaneMark(base, 0).substr(0, base.size() + 3);  // "<base>|S|"
    for (auto it = marks.lower_bound(prefix); it != marks.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
        std::string b;
        const int   k = LaneOfMark(it->first, &b);
        if (k > 0 && b == base && it->second) out.push_back({k, it->second});
    }
    std::sort(out.begin(), out.end(), [](const std::pair<int, MediaTrack*>& a, const std::pair<int, MediaTrack*>& b) {
        return a.first < b.first;
    });
    return out;
}

// A new overflow track k of `base`, right after `after` ("Footsteps01").
MediaTrack* MakeLane(ReaProject* proj, MediaTrack* base, const std::string& base_mark, int k, MediaTrack* after)
{
    MediaTrack* t = AddSiblingTrackAfter(proj, after, NumberedName(TrackName(base), k));
    if (t) WriteMark(t, LaneMark(base_mark, k));
    return t;
}

// The I_FOLDERDEPTH of every track, in order.
std::vector<int> TrackDepths(ReaProject* proj)
{
    std::vector<int> depths;
    const int        n = CountTracks(proj);
    for (int j = 0; j < n; ++j) {
        MediaTrack* t = GetTrack(proj, j);
        depths.push_back(t ? static_cast<int>(GetMediaTrackInfo_Value(t, "I_FOLDERDEPTH")) : 0);
    }
    return depths;
}

// The track a new overflow track goes right after: the one with the highest k (under the same
// parent as `base`), else `base`.
MediaTrack* BesideAnchor(ReaProject* proj, MediaTrack* base, const std::vector<std::pair<int, MediaTrack*>>& lanes)
{
    const int bi = TrackIndex(proj, base);
    if (bi < 0) return base;
    const std::vector<int> depths = TrackDepths(proj);
    const int              parent = ParentOfDepth(depths, bi);
    for (auto it = lanes.rbegin(); it != lanes.rend(); ++it) {  // k ascending: the highest first
        const int li = TrackIndex(proj, it->second);
        if (li >= 0 && ParentOfDepth(depths, li) == parent) return it->second;
    }
    return base;
}

double DepthOf(MediaTrack* tr)
{
    return tr ? GetMediaTrackInfo_Value(tr, "I_FOLDERDEPTH") : 0.0;
}

// The Library half of a node's kind, looked up once a batch. False for a node no library of the project plays.
bool NodeKind(const std::string& node, SoundKind* out)
{
    auto hit = g_node_kinds.find(node);
    if (hit == g_node_kinds.end()) {
        SoundKind         k;
        const SoundStore& store = GetSoundStore(nullptr);
        for (const SoundLibrary& l : store.libraries)
            if (!l.attached && FindNode(l, node)) {
                k = LibraryKindOf(store, l, node);
                break;
            }
        hit = g_node_kinds.emplace(node, std::move(k)).first;
    }
    *out = hit->second;
    return !out->v.empty();
}

// A placed item as a PlacedSound. False when it is none to follow (not populated, an Attached library's, a deleted node).
bool ReadPlaced(ReaProject* proj, MediaItem* it, PlacedSound* out)
{
    PlacedTag tag;
    if (!it || !ReadPlacedTag(it, &tag) || tag.own != Ownership::Populated || !NodeKind(tag.node, &out->kind)) return false;
    if (tag.tk.empty()) return false;  // on its source's own track, never a choice of track
    out->kind.Set("rid", tag.rid);
    out->kind.Set("owner", tag.owner);
    out->kind.Set("part", tag.pt);
    MediaTrack* on = GetMediaItem_Track(it);
    MediaTrack* home = on;
    out->by_user = on != FindTrackByMark(proj, tag.tk);
    if (!out->by_user) {  // where RAV put it: an overflow or a pile's member track counts for the track it belongs to
        std::string       mark = tag.tk, base;
        const bool        lane = LaneOfMark(mark, &base) > 0;
        const std::string pile = PileChildBase(lane ? base : mark);
        if (!pile.empty()) mark = pile;
        else if (lane) mark = base;
        MediaTrack* b = mark != tag.tk ? FindTrackByMark(proj, mark) : nullptr;
        if (b && (!pile.empty() || DepthOf(b) < 1.0)) home = b;  // an older spill folder holds no sound itself
    }
    out->home = HomeMarkOf(home);
    return !out->home.empty();
}

// The project's placed sounds: read once a batch, every call outside one.
const std::vector<PlacedSound>& Placed(ReaProject* proj)
{
    if (g_batch > 0 && g_placed_read) return g_placed;
    g_placed.clear();
    g_placed_item.clear();
    g_node_kinds.clear();
    for (int i = 0, n = CountMediaItems(proj); i < n; ++i) {
        PlacedSound p;
        MediaItem*  it = GetMediaItem(proj, i);
        if (!ReadPlaced(proj, it, &p)) continue;
        g_placed.push_back(std::move(p));
        g_placed_item.push_back(it);
    }
    g_placed_read = g_batch > 0;
    return g_placed;
}

void DropPlaced(MediaItem* it)
{
    const auto at = std::find(g_placed_item.begin(), g_placed_item.end(), it);
    if (at == g_placed_item.end()) return;
    g_placed.erase(g_placed.begin() + (at - g_placed_item.begin()));
    g_placed_item.erase(at);
}

// The track a new one goes right after: the overflow tracks of `like` (the sounds most like it), else the animation's
// track and the tracks of sounds that already follow it.
MediaTrack* NewHomeAnchor(ReaProject* proj, const HomeRequest& req, const std::string& like)
{
    if (MediaTrack* t = FindTrackByMark(proj, like)) return BesideAnchor(proj, t, LanesOf(proj, like));
    MediaTrack* at = req.anim_track;
    int         i = TrackIndex(proj, at);
    if (i < 0) return nullptr;
    const std::vector<int> depths = TrackDepths(proj);
    if (depths[static_cast<size_t>(i)] >= 1) return at;  // a folder: after its last track (AddSiblingTrackAfter)
    std::set<MediaTrack*> used;
    for (MediaItem* it : g_placed_item) used.insert(GetMediaItem_Track(it));
    for (int j = i + 1; j < static_cast<int>(depths.size()) && ParentOfDepth(depths, j) == ParentOfDepth(depths, i); ++j) {
        MediaTrack* t = GetTrack(proj, j);
        if (!used.count(t) || depths[static_cast<size_t>(j)] >= 1) break;
        at = t;
    }
    return at;
}

// The track the user named as this library's "Lands in": a folder named so, else any track (nullptr when there is none).
MediaTrack* LandsInTrack(ReaProject* proj, const std::string& name)
{
    MediaTrack* plain = nullptr;
    for (int i = 0, n = CountTracks(proj); i < n; ++i) {
        MediaTrack* t = GetTrack(proj, i);
        if (!t || TrackName(t) != name) continue;
        if (DepthOf(t) >= 1.0) return t;
        if (!plain) plain = t;
    }
    return plain;
}

}  // namespace

void InitSoundTracks(void* (*get_func)(const char* name))
{
    if (!get_func) return;
    f_insert_track = reinterpret_cast<InsertTrackAtIndexFn>(get_func("InsertTrackAtIndex"));
    f_set_track = reinterpret_cast<SetMediaTrackInfoValueFn>(get_func("SetMediaTrackInfo_Value"));
    f_move_item = reinterpret_cast<MoveMediaItemToTrackFn>(get_func("MoveMediaItemToTrack"));
}

bool CanMakeTracks()
{
    return f_insert_track && f_set_track;
}

std::string TrackName(MediaTrack* tr)
{
    char buf[512] = {};
    if (!tr || !GetSetMediaTrackInfo_String(tr, "P_NAME", buf, false)) return {};
    return buf;
}

int TrackIndex(ReaProject* proj, MediaTrack* tr)
{
    const int n = CountTracks(proj);
    for (int i = 0; i < n; ++i)
        if (GetTrack(proj, i) == tr) return i;
    return -1;
}

std::vector<int> DirectChildren(ReaProject* proj, int fi, int* last, int* beyond)
{
    std::vector<int> depths;
    const int        n = CountTracks(proj);
    for (int j = 0; j < n; ++j) {
        MediaTrack* t = GetTrack(proj, j);
        depths.push_back(t ? static_cast<int>(GetMediaTrackInfo_Value(t, "I_FOLDERDEPTH")) : 0);
    }
    std::vector<int> kids;
    *beyond = FolderChildren(depths, fi, &kids, last);
    return kids;
}

MediaTrack* AddTrackAt(ReaProject* proj, int idx, const std::string& name)
{
    if (!f_insert_track) return nullptr;
    f_insert_track(idx, false);
    MediaTrack* tr = GetTrack(proj, idx);
    if (!tr) return nullptr;
    std::string n = name;
    std::vector<char> buf(n.begin(), n.end());
    buf.push_back('\0');
    GetSetMediaTrackInfo_String(tr, "P_NAME", buf.data(), true);
    return tr;
}

MediaTrack* AddChildTrack(ReaProject* proj, MediaTrack* parent, const std::string& name)
{
    if (!CanMakeTracks()) return nullptr;
    const int fi = TrackIndex(proj, parent);
    if (fi < 0) return nullptr;
    const double d_parent = DepthOf(parent);
    if (d_parent < 1.0) {
        // Not a folder yet: it becomes one, its only child closing what it closed.
        MediaTrack* t = AddTrackAt(proj, fi + 1, name);
        if (!t) return nullptr;
        f_set_track(parent, "I_FOLDERDEPTH", 1.0);
        f_set_track(t, "I_FOLDERDEPTH", d_parent - 1.0);
        return t;
    }
    // A new child after the last descendant, closing the folder and the folders the old last one
    // closed above it (a nested folder).
    int              last = fi, beyond = 0;
    std::vector<int> kids = DirectChildren(proj, fi, &last, &beyond);
    MediaTrack*      old_last = GetTrack(proj, last);
    const double     d_last = last == fi ? 0.0 : DepthOf(old_last);
    MediaTrack*      t = AddTrackAt(proj, last + 1, name);
    if (!t) return nullptr;
    if (last != fi) f_set_track(old_last, "I_FOLDERDEPTH", d_last + 1.0 + beyond);
    f_set_track(t, "I_FOLDERDEPTH", -1.0 - beyond);
    return t;
}

MediaTrack* AddSiblingTrackAfter(ReaProject* proj, MediaTrack* anchor, const std::string& name)
{
    if (!CanMakeTracks()) return nullptr;
    const int ai = TrackIndex(proj, anchor);
    if (ai < 0) return nullptr;
    const SiblingInsert s = SiblingAfterDepths(TrackDepths(proj), ai);  // the depth math (sound_tracks_plan.h)
    if (s.at < 0) return nullptr;
    MediaTrack* changed = s.changed >= 0 ? GetTrack(proj, s.changed) : nullptr;  // before the insert: index unmoved
    MediaTrack* t = AddTrackAt(proj, s.at, name);
    if (!t) return nullptr;
    if (changed) f_set_track(changed, "I_FOLDERDEPTH", static_cast<double>(s.changed_depth));
    f_set_track(t, "I_FOLDERDEPTH", static_cast<double>(s.new_depth));
    return t;
}

std::string HomeMarkOf(MediaTrack* tr)
{
    const std::string g = tr ? TrackGuidText(tr) : std::string();
    return g.empty() ? std::string() : GuidTrackMark(g);
}

MediaTrack* HomeTrackFor(ReaProject* proj, const HomeRequest& req, std::vector<MediaTrack*>* others)
{
    if (others) others->clear();
    const std::vector<PlacedSound>& placed = Placed(proj);
    if (req.replaces) {
        // A sound replaced stays where it is, unless its new values have tracks of their own.
        const auto at = std::find(g_placed_item.begin(), g_placed_item.end(), req.replaces);
        if (at != g_placed_item.end()) {
            const PlacedSound& was = placed[static_cast<size_t>(at - g_placed_item.begin())];
            bool               stays = was.by_user;
            if (!stays) {
                stays = !IsMisplaced(placed, was.home, was.kind, req.apart);
                for (const std::string& k : req.apart) stays = stays && was.kind.Get(k) == req.kind.Get(k);
            }
            if (stays)
                if (MediaTrack* t = FindTrackByMark(proj, was.home)) return t;
        }
    }
    MediaTrack* home = nullptr;
    for (const std::string& h : RankHomes(placed, req.kind, req.apart)) {
        MediaTrack* t = FindTrackByMark(proj, h);
        if (!t) continue;
        if (!home) home = t;
        else if (others) others->push_back(t);
    }
    if (home || !CanMakeTracks()) return home;
    if (!req.lands_in.empty()) {
        // Inside the track the user named (it becomes a folder at its first child). Named like the sounds' own track, it is
        // that track, unless the user already made it a folder. One that holds placed sounds stays a track: the new one goes
        // beside it.
        MediaTrack* in = LandsInTrack(proj, req.lands_in);
        const bool  own = req.name == req.lands_in;
        if (in && DepthOf(in) < 1.0) {
            const bool holds = std::any_of(g_placed_item.begin(), g_placed_item.end(),
                                           [in](MediaItem* it) { return GetMediaItem_Track(it) == in; });
            if (own) return in;
            if (holds) return AddSiblingTrackAfter(proj, BesideAnchor(proj, in, LanesOf(proj, HomeMarkOf(in))), req.name);
        }
        if (in) return AddChildTrack(proj, in, req.name);
        if (!own) {
            in = AddTrackAt(proj, CountTracks(proj), req.lands_in);
            return in ? AddChildTrack(proj, in, req.name) : nullptr;
        }
    }
    const std::vector<std::string> like = RankHomes(placed, req.kind, {"lib"});
    MediaTrack*                    after = NewHomeAnchor(proj, req, like.empty() ? std::string() : like.front());
    return after ? AddSiblingTrackAfter(proj, after, req.name) : AddTrackAt(proj, CountTracks(proj), req.name);
}

bool RehomeMisplaced(ReaProject* proj, MediaItem* item, const HomeRequest& req)
{
    const std::vector<PlacedSound>& placed = Placed(proj);
    const auto                      at = std::find(g_placed_item.begin(), g_placed_item.end(), item);
    if (at == g_placed_item.end()) return false;
    const PlacedSound was = placed[static_cast<size_t>(at - g_placed_item.begin())];
    PlacedTag         tag;
    if (was.by_user || !IsMisplaced(placed, was.home, was.kind, req.apart) || !ReadPlacedTag(item, &tag)) return false;
    std::string base;
    if (!PileChildBase(LaneOfMark(tag.tk, &base) > 0 ? base : tag.tk).empty()) return false;  // a pile stays whole
    std::vector<MediaTrack*> others;
    MediaTrack*              home = HomeTrackFor(proj, req, &others);
    if (!home) return false;
    const std::string landed = SettleOnLanes(proj, item, home, HomeMarkOf(home), others);
    if (landed.empty()) return false;
    tag.tk = landed;
    WritePlacedTag(item, tag);
    NotePlacedSounds(proj, {item});
    return true;
}

void NotePlacedSounds(ReaProject* proj, const std::vector<MediaItem*>& items)
{
    if (g_batch <= 0 || !g_placed_read) return;
    for (MediaItem* it : items) {
        DropPlaced(it);
        PlacedSound p;
        if (!ReadPlaced(proj, it, &p)) continue;
        g_placed.push_back(std::move(p));
        g_placed_item.push_back(it);
    }
}

// ---- Story 13-16 ---------------------------------------------------------------------------------

void TracksBatch(bool on)
{
    if (on) {
        ++g_batch;
        return;
    }
    if (g_batch <= 0) return;
    if (--g_batch == 0) {
        g_marks.clear();
        g_marks_read = false;
        g_lanes.clear();
        g_placed.clear();
        g_placed_item.clear();
        g_placed_read = false;
    }
}

std::string TrackMarkOf(MediaTrack* tr)
{
    if (!tr) return {};
    const std::string m = ReadMark(tr);
    if (!m.empty()) return m;
    const std::string g = TrackGuidText(tr);
    return g.empty() ? std::string() : GuidTrackMark(g);
}

MediaTrack* FindTrackByMark(ReaProject* proj, const std::string& mark)
{
    if (mark.empty()) return nullptr;
    std::map<std::string, MediaTrack*>& marks = Marks(proj);
    auto                                hit = marks.find(mark);
    if (hit != marks.end()) return TrackIndex(proj, hit->second) >= 0 ? hit->second : nullptr;
    if (mark[0] == '#' && g_batch > 0) {  // a track made during the batch (a new "layer 1"): looked up once
        const int n = CountTracks(proj);
        for (int i = 0; i < n; ++i) {
            MediaTrack* t = GetTrack(proj, i);
            if (t && GuidTrackMark(TrackGuidText(t)) == mark) return marks[mark] = t;
        }
    }
    return nullptr;
}

MediaTrack* EnsureMarkedChild(ReaProject* proj, MediaTrack* parent, const std::string& name, const std::string& mark)
{
    if (MediaTrack* t = FindTrackByMark(proj, mark)) return t;
    if (!parent) return nullptr;
    MediaTrack* t = AddChildTrack(proj, parent, name);
    if (t) WriteMark(t, mark);
    return t;
}

std::string SettleOnLanes(ReaProject* proj, MediaItem* item, MediaTrack* base, const std::string& base_mark,
                          const std::vector<MediaTrack*>& others)
{
    if (!item || !base || base_mark.empty() || !f_move_item) return {};
    const LaneSpan span = CandidateSpan(item);
    auto fits = [&](MediaTrack* t) { return FitsLane(SpansOn(t, item, &span), span); };
    auto stay = [&]() -> std::string {  // on the track itself
        if (!MoveToTrack(item, base)) return {};
        RefreshLaneItem(item);
        return base_mark;
    };
    if (fits(base)) return stay();
    // Its overflow tracks, then the other tracks where such sounds already are, else a new one right after.
    const std::vector<std::pair<int, MediaTrack*>> lanes = LanesOf(proj, base_mark);
    for (const auto& l : lanes)
        if (fits(l.second) && MoveToTrack(item, l.second)) return LaneMark(base_mark, l.first);
    for (MediaTrack* t : others)
        if (t != base && fits(t) && MoveToTrack(item, t)) return HomeMarkOf(t);
    const int   k = lanes.empty() ? 1 : lanes.back().first + 1;
    MediaTrack* made = MakeLane(proj, base, base_mark, k, BesideAnchor(proj, base, lanes));
    if (!made || !MoveToTrack(item, made)) return stay();
    return LaneMark(base_mark, k);
}

bool FixLaneOverlap(ReaProject* proj, MediaItem* item)
{
    if (!item) return false;
    PlacedTag tag;
    if (!ReadPlacedTag(item, &tag) || tag.tk.empty()) return false;
    MediaTrack* cur = GetMediaItem_Track(item);
    std::string base_mark;
    // On the track RAV uses for its mark (a copy carrying the same mark is not it), else theirs (B7b).
    if (!cur || PlacedSpotOf(tag.tk, cur == FindTrackByMark(proj, tag.tk), &base_mark) != PlacedSpot::OnRavTrack)
        return false;
    const LaneSpan me = CandidateSpan(item);
    if (FitsLane(SpansOn(cur, item, &me), me)) return false;
    MediaTrack* base = base_mark == tag.tk ? cur : FindTrackByMark(proj, base_mark);
    if (!base) return false;
    const std::string landed = SettleOnLanes(proj, item, base, base_mark, {});
    if (landed.empty() || landed == tag.tk) return false;
    tag.tk = landed;
    WritePlacedTag(item, tag);
    return true;
}

void ForgetLaneItem(MediaItem* item)
{
    if (!item || g_batch <= 0) return;
    DropLaneItem(item);
    DropPlaced(item);
}

void RefreshLaneItem(MediaItem* item)
{
    if (!item || g_batch <= 0) return;
    DropLaneItem(item);
    auto hit = g_lanes.find(GetMediaItem_Track(item));
    if (hit != g_lanes.end()) hit->second.push_back(SpanItem(item));
}

}  // namespace rav

#endif  // _WIN32
