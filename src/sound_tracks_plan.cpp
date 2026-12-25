// SPDX-License-Identifier: MIT
//
// See sound_tracks_plan.h (stories 13-13, 13-16, 13-17).

#include "sound_tracks_plan.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

#include "ravlib.h"
#include "sound_record.h"

namespace rav {

namespace {

constexpr const char* kUnnamed = "(unnamed)";

std::string Named(const std::string& s)
{
    return s.empty() ? std::string(kUnnamed) : s;
}

std::string Trimmed(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return s.substr(a, b - a);
}

std::string TrimmedLower(const std::string& s)
{
    std::string out = Trimmed(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

constexpr const char* kSepKey = "sep=";

struct SepWord {
    const char* sep;
    const char* word;  // "" = the default (no token)
};
constexpr SepWord kSeps[] = {{"_", ""}, {"-", "dash"}, {".", "dot"}, {" ", "space"}};

bool IsSepToken(const std::string& tok)
{
    return tok.compare(0, 4, kSepKey) == 0;
}

}  // namespace

std::string TrackSeparatorOf(const SoundStore& store)
{
    for (const std::string& tok : store.kept) {
        if (!IsSepToken(tok)) continue;
        const std::string v = tok.substr(4);
        for (const SepWord& w : kSeps)
            if (*w.word && v == w.word) return w.sep;
        return "_";
    }
    return "_";
}

const std::vector<std::string>& TrackSeparators()
{
    static const std::vector<std::string> kAll = {"_", "-", ".", " "};
    return kAll;
}

bool SetTrackSeparator(SoundStore& store, const std::string& sep)
{
    const SepWord* want = nullptr;
    for (const SepWord& w : kSeps)
        if (sep == w.sep) want = &w;
    if (!want || TrackSeparatorOf(store) == sep) return false;
    std::vector<std::string> kept;
    bool                     written = false;
    for (const std::string& tok : store.kept) {
        if (!IsSepToken(tok)) {
            kept.push_back(tok);
            continue;
        }
        if (*want->word && !written) kept.push_back(std::string(kSepKey) + want->word);
        written = true;
    }
    if (*want->word && !written) kept.push_back(std::string(kSepKey) + want->word);
    store.kept = kept;
    return true;
}

std::string NumberedName(const std::string& base, int n)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d", n < 0 ? 0 : n);
    return base + buf;
}

std::vector<SwitchStep> SwitchPathOf(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid)
{
    std::vector<SwitchStep> up;  // bottom-up
    const SoundNode*        n = FindNode(lib, sound_uid);
    size_t                  guard = 0;
    for (; n && !n->parent.empty() && guard <= lib.nodes.size(); ++guard) {
        const SoundNode* p = FindNode(lib, n->parent);
        if (!p) break;
        if (p->type == SoundNodeType::Switch) {
            const SwitchCase* hit = nullptr;
            for (const SwitchCase& c : p->cases)
                if (c.child_uid == n->uid) {
                    hit = &c;
                    break;
                }
            // On no value, or cased but also Unassigned (CaseChild: no content): never played
            // through this Switch.
            if (!hit || std::find(p->unassigned.begin(), p->unassigned.end(), n->uid) != p->unassigned.end())
                return {};
            SwitchStep s;
            s.group_uid = p->group_uid;
            s.value_uid = hit->value_uid;
            s.group_name = "?";
            s.value_name = "?";
            if (const SwitchGroup* g = FindGroup(store, p->group_uid)) {
                s.group_name = g->name;
                for (const SwitchValue& v : g->values)
                    if (v.uid == hit->value_uid) s.value_name = v.name;
            }
            up.push_back(s);
        }
        n = p;
    }
    if (guard > lib.nodes.size()) return {};  // a cycle
    std::reverse(up.begin(), up.end());
    return up;
}

// ---- Story 13-16 ---------------------------------------------------------------------------

namespace {

// The flat layers of a Blend: its children in order, a Blend child's own flat layers in its place.
void FlatLayers(const SoundLibrary& lib, const std::string& blend_uid, std::vector<const SoundNode*>* out,
                std::set<std::string>* seen)
{
    if (!seen->insert(blend_uid).second) return;  // a cycle
    for (const SoundNode* c : ChildrenOf(lib, blend_uid)) {
        if (c->type == SoundNodeType::Blend) FlatLayers(lib, c->uid, out, seen);
        else out->push_back(c);
    }
}

constexpr const char* kLaneTag = "|S|";

}  // namespace

BlendLayer LayerOf(const SoundLibrary& lib, const std::string& sound_uid)
{
    BlendLayer  out;
    std::string nearest, child;
    if (!BlendLayerPath(lib, sound_uid, &nearest, &child)) return out;
    // The folder: the outermost Blend of a chain of Blends nested straight in Blends.
    std::string top = nearest;
    for (size_t guard = 0; guard <= lib.nodes.size(); ++guard) {
        const SoundNode* b = FindNode(lib, top);
        const SoundNode* p = b && !b->parent.empty() ? FindNode(lib, b->parent) : nullptr;
        if (!p || p->type != SoundNodeType::Blend || p->uid == nearest) break;
        top = p->uid;
    }
    const SoundNode* top_node = FindNode(lib, top);
    const SoundNode* layer = FindNode(lib, child);
    if (!top_node || !layer) return out;
    out.in_blend = true;
    out.blend_uid = top;
    out.blend_name = Named(top_node->name);
    out.layer_uid = child;
    // "Thud", "Thud 2": the layers before it in the flat order that share its name.
    std::vector<const SoundNode*> flat;
    std::set<std::string>         seen;
    FlatLayers(lib, top, &flat, &seen);
    const std::string mine = TrimmedLower(Named(layer->name));
    int               same = 0;
    for (const SoundNode* f : flat) {
        if (f->uid == child) break;
        if (TrimmedLower(Named(f->name)) == mine) ++same;
    }
    out.layer_name = Named(Trimmed(layer->name));  // "thud " and "Thud" give "Thud", "thud 2"
    if (same > 0) out.layer_name = NumberedName(out.layer_name, same + 1);  // "Thud02" (13-17 N1)
    return out;
}

std::string PileChildMark(const std::string& layer_mark, const std::string& source_track_guid)
{
    return layer_mark + "|K|" + source_track_guid;
}

std::string LaneMark(const std::string& base, int k)
{
    return base + kLaneTag + std::to_string(k);
}

std::string GuidTrackMark(const std::string& track_guid)
{
    return "#" + track_guid;
}

int LaneOfMark(const std::string& mark, std::string* base)
{
    if (base) *base = mark;
    const size_t at = mark.rfind(kLaneTag);
    if (at == std::string::npos) return 0;
    const std::string digits = mark.substr(at + 3);
    if (digits.empty() || digits.size() > 6) return 0;
    for (char c : digits)
        if (c < '0' || c > '9') return 0;
    const int k = std::stoi(digits);
    if (k < 1) return 0;
    if (base) *base = mark.substr(0, at);
    return k;
}

bool MayCrossfade(const LaneSpan& a, const LaneSpan& b)
{
    constexpr double kTouch = 1e-6;
    const bool       a_first = a.start < b.start || (a.start == b.start && a.end <= b.end);
    const LaneSpan&  x = a_first ? a : b;
    const LaneSpan&  y = a_first ? b : a;
    const double     over = x.end - y.start;
    return over > kTouch && y.end > x.end + kTouch && over <= std::min(x.fade_out, y.fade_in) + kTouch;
}

bool CrossfadeButted(const LaneSpan& a, const LaneSpan& b)
{
    return !a.group.empty() && a.group == b.group && MayCrossfade(a, b);
}

std::string PlacementGroup(const PlacedTag& tag)
{
    if (tag.owner.empty()) return {};
    char t[64];
    std::snprintf(t, sizeof(t), "%.9f", tag.t);
    return tag.owner + "|" + tag.rid + "|" + t + "|" + tag.node;
}

bool SpansOverlap(const LaneSpan& a, const LaneSpan& b)
{
    constexpr double kTouch = 1e-6;
    return a.start < b.end - kTouch && b.start < a.end - kTouch && !CrossfadeButted(a, b);
}

bool FitsLane(const std::vector<LaneSpan>& lane, const LaneSpan& s, int exclude_id)
{
    for (const LaneSpan& o : lane) {
        if (exclude_id >= 0 && o.id == exclude_id) continue;
        if (SpansOverlap(o, s)) return false;
    }
    return true;
}

PlacedSpot PlacedSpotOf(const std::string& tk, bool on_tk_track, std::string* base)
{
    if (base) base->clear();
    if (tk.empty()) return PlacedSpot::NotRav;
    LaneOfMark(tk, base);
    return on_tk_track ? PlacedSpot::OnRavTrack : PlacedSpot::MovedByUser;
}

// ---- Folder depths --------------------------------------------------------------------------------

std::string PileChildBase(const std::string& mark)
{
    // A template mark's keys hold no '|': "|K|" with no '|' after it is a pile child's.
    const size_t kpos = mark.rfind("|K|");
    if (kpos == std::string::npos || mark.find('|', kpos + 3) != std::string::npos) return {};
    return mark.substr(0, kpos);
}

int ParentOfDepth(const std::vector<int>& depths, int idx)
{
    std::vector<int> open;  // the folders open before `idx`
    for (int j = 0; j < idx && j < static_cast<int>(depths.size()); ++j) {
        const int d = depths[static_cast<size_t>(j)];
        if (d > 0) open.push_back(j);
        for (int c = d; c < 0 && !open.empty(); ++c) open.pop_back();
    }
    return open.empty() ? -1 : open.back();
}

SiblingInsert SiblingAfterDepths(const std::vector<int>& depths, int anchor)
{
    SiblingInsert s;
    if (anchor < 0 || anchor >= static_cast<int>(depths.size())) return s;
    const int d = depths[static_cast<size_t>(anchor)];
    int       last = anchor;
    const int beyond = d >= 1 ? FolderChildren(depths, anchor, nullptr, &last) : 0;
    if (d < 1 || last == anchor) {
        // A plain track (or a folder with nothing after it): the new one right after it closes what it closed.
        s.at = anchor + 1;
        s.changed = anchor;
        s.changed_depth = 0;
        s.new_depth = d < 1 ? d : d - 1;
        return s;
    }
    // A folder: after its last descendant, which now closes only up to `anchor`; the new one closes the folders above
    // `anchor` that the old last one closed.
    s.at = last + 1;
    s.changed = last;
    s.changed_depth = depths[static_cast<size_t>(last)] + beyond;
    s.new_depth = -beyond;
    return s;
}

}  // namespace rav
