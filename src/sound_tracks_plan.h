// SPDX-License-Identifier: MIT
//
// What the Library says of a Sound for its track (its Switch path, its Blend layer), RAV's own overflow and pile tracks,
// and the folder depth math (pure, no REAPER). Which track a sound goes on: sound_home_plan.h.

#pragma once

#include <string>
#include <vector>

#include "sound_model.h"

namespace rav {

// Story 13-17 (N4): the separator a new track's name is joined with ("Footsteps_Wood"): the
// store header's `sep=dash|dot|space` token; none (or another value) = "_", the default.
std::string TrackSeparatorOf(const SoundStore& store);
// The separators offered, in menu order: "_", "-", ".", " ".
const std::vector<std::string>& TrackSeparators();
// Writes the token ("_" removes it), the header's other tokens untouched. False when unchanged or
// `sep` is not one of TrackSeparators().
bool SetTrackSeparator(SoundStore& store, const std::string& sep);

// N1: a numbered name, game convention: no separator, two digits ("Heel01", "Thud02", "Heel100").
std::string NumberedName(const std::string& base, int n);

// One Switch on a Sound's path: the group and the value whose case holds the child on the path.
struct SwitchStep {
    std::string group_uid, group_name, value_uid, value_name;
};

// The Switch path of a Sound, from the root down (T1): each Switch ancestor's group and the value
// whose case holds the child on the path (Random and Blend ancestors give none). From the tree,
// not from an event's value. Empty when no Switch is on the path, when a Switch has the child on
// no value (Unassigned), or on a cycle. A missing group or value is named "?".
std::vector<SwitchStep> SwitchPathOf(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid);

// ---- Story 13-16: Blend layer tracks, no overlapping placed items ------------------------------

// A Sound's Blend layer (B1, B2): the child of its nearest Blend ancestor on its path (a Sound, a
// Random or a Switch). Blends nested straight in Blends share the outermost one's folder: their
// layers sit flat beside the outer layers.
struct BlendLayer {
    bool        in_blend = false;
    std::string blend_uid;   // the Blend whose folder holds the layer (the outermost of a Blend-in-Blend chain)
    std::string blend_name;  // its name, "(unnamed)" when empty
    std::string layer_uid;   // the nearest Blend's child on the Sound's path
    std::string layer_name;  // its name trimmed, "(unnamed)" when empty; "Thud", "Thud02"... in the Blend's
                             // flat layer order when two layers share a name (13-17 N1)
};
BlendLayer LayerOf(const SoundLibrary& lib, const std::string& sound_uid);

// The marks of the tracks RAV makes (track P_EXT): an NVK pile's member track (B5) under a layer track, per source
// track (its GUID); an overflow track (k >= 1) of the track marked `base`; any other track, by its GUID.
std::string PileChildMark(const std::string& layer_mark, const std::string& source_track_guid);
std::string LaneMark(const std::string& base, int k);
std::string GuidTrackMark(const std::string& track_guid);
// The k of a spill child's mark (and its base's mark in `base`); 0 (base = the mark) otherwise.
int LaneOfMark(const std::string& mark, std::string* base);

// An item's time span on a track lane; `id` names the item (-1 = none).
// 13-62h review (R1): `group` = the placement it is a piece of ("" = none known: PlacementGroup of its tag), and
// its fades (s), so two pieces of one placement crossfading at a Gap stay on one lane (CrossfadeButted).
struct LaneSpan {
    double      start = 0.0;
    double      end = 0.0;
    int         id = -1;
    std::string group;
    double      fade_in = 0.0, fade_out = 0.0;
};
// True when they overlap: items that only touch (end = start, within 1 us) do not, nor two pieces of one placement
// whose overlap is their crossfade (CrossfadeButted).
bool SpansOverlap(const LaneSpan& a, const LaneSpan& b);
// 13-62h review (R1): the geometry of a crossfade: they overlap (more than 1 us) by no more than the earlier one's
// fade out and the later one's fade in (within 1 us), the later one ending after the earlier one (not inside it).
bool MayCrossfade(const LaneSpan& a, const LaneSpan& b);
// MayCrossfade and both pieces of the same placement (same non-empty `group`): butted for the lane rules.
bool CrossfadeButted(const LaneSpan& a, const LaneSpan& b);
// The placement a placed item's tag names (its owner, rule id, event time and node: every piece of one placement
// carries the same ones); "" for an empty owner.
std::string PlacementGroup(const PlacedTag& tag);
// True when `s` overlaps no span of `lane` but those with id `exclude_id` (the item itself).
bool FitsLane(const std::vector<LaneSpan>& lane, const LaneSpan& s, int exclude_id = -1);
// The layer track of an NVK pile child mark ("<track mark>|K|<source guid>"), else "" (not a pile child).
std::string PileChildBase(const std::string& mark);
// Folder depth math over the project's tracks' I_FOLDERDEPTH (`depths`, track order), as FolderChildren (ravlib.h):
// the index of the folder holding the track at `idx` (-1 = top level).
int ParentOfDepth(const std::vector<int>& depths, int idx);
// A new track as the next sibling of the track at `anchor` (same parent): inserted at `at` (after the anchor's last
// descendant when it is a folder), with depth `new_depth`; the track at `changed` (an index before `at`, -1 = none)
// takes `changed_depth`, so every folder still closes where it did. A folder with nothing in it (the last track)
// becomes a plain track.
struct SiblingInsert {
    int at = -1;
    int new_depth = 0;
    int changed = -1;
    int changed_depth = 0;
};
SiblingInsert SiblingAfterDepths(const std::vector<int>& depths, int anchor);

// B7b: where a placed item sits, from its tag's tk and whether it is on the track RAV uses for that
// mark (FindTrackByMark: a copy of a RAV track carrying the same mark is not it).
enum class PlacedSpot {
    NotRav,       // tk "": placed on a track RAV did not make (its source's own): never "moved"
    OnRavTrack,   // where RAV put it
    MovedByUser,  // the user put it elsewhere: kept there by a replace, the follow and the spill
};
// `base` (optional) = the mark of its track family (a spill child's tk resolves to its base).
PlacedSpot PlacedSpotOf(const std::string& tk, bool on_tk_track, std::string* base = nullptr);

}  // namespace rav
