// SPDX-License-Identifier: MIT
//
// The tracks RAV places sounds on (REAPER side). The session decides, RAV follows: a sound goes on the track where the
// sounds most like it are (sound_home_plan.h), found from the placed items' tags, never from a track. RAV makes a track
// only for the first sound of a kind, for the values the user keeps apart, and when two sounds would overlap; it never
// renames, moves or deletes one. No undo point of its own: call inside a SoundUndoScope.

#pragma once

#ifdef _WIN32

#include <string>
#include <vector>

#include "reaper_api.h"
#include "sound_home_plan.h"
#include "sound_tracks_plan.h"

namespace rav {

// Resolves this module's REAPER functions (InsertTrackAtIndex, SetMediaTrackInfo_Value).
void InitSoundTracks(void* (*get_func)(const char* name));
// True when tracks can be made (the functions above resolved).
bool CanMakeTracks();

// The track's name ("" when none).
std::string TrackName(MediaTrack* tr);
// The track's index in the project (-1 when not there).
int TrackIndex(ReaProject* proj, MediaTrack* tr);
// The direct children of the folder at `fi`, its last descendant, and how many folders above `fi`
// that one also closes (FolderChildren, ravlib.h).
std::vector<int> DirectChildren(ReaProject* proj, int fi, int* last, int* beyond);
// A new track named so at index `idx` (nullptr when it could not be made).
MediaTrack* AddTrackAt(ReaProject* proj, int idx, const std::string& name);
// A new track named so, the parent's last child: after its last descendant, the folder depths
// fixed so every folder still closes where it did (a parent that was no folder becomes one).
MediaTrack* AddChildTrack(ReaProject* proj, MediaTrack* parent, const std::string& name);
// 13-39d: a new track named so, the next sibling of `anchor` (same parent): after its last descendant when it is a
// folder, the folder depths fixed so every folder still closes where it did.
MediaTrack* AddSiblingTrackAfter(ReaProject* proj, MediaTrack* anchor, const std::string& name);

// The mark a track holds sounds under: its GUID, whatever the user does with the track.
std::string HomeMarkOf(MediaTrack* tr);

// Where a sound goes.
struct HomeRequest {
    SoundKind                kind;                  // LibraryKindOf, with "rid", "owner" and "part"
    std::vector<std::string> apart;                 // SeparateKeys
    std::string              name;                  // a new track's (NewHomeName)
    std::string              lands_in;              // a new track goes inside this one; "" = after the animation's track
    MediaTrack*              anim_track = nullptr;
    MediaItem*               replaces = nullptr;    // the placed item it replaces: it stays where that one is
};
// The track for it, made when there is none (nullptr when it could not be). `others` = the other tracks where the very
// same kind is, for a sound that would overlap there (SettleOnLanes).
MediaTrack* HomeTrackFor(ReaProject* proj, const HomeRequest& req, std::vector<MediaTrack*>* others);
// A kept sound RAV put on a track of other values, now that the user keeps them apart, goes to its own. True when
// moved. Never one the user moved.
bool RehomeMisplaced(ReaProject* proj, MediaItem* item, const HomeRequest& req);
// Sounds just placed (tagged): the next ones of the batch follow them.
void NotePlacedSounds(ReaProject* proj, const std::vector<MediaItem*>& items);

// ---- Story 13-16: marks, NVK pile children, overflow tracks ------------------------------------------

// A gesture's batch (sound_place.h PlaceBatch): the project's marks are read once and the lanes'
// items cached; off (nested calls count) forgets them. Outside a batch every call reads the project.
void TracksBatch(bool on);
// The track's RAV mark, else (a track RAV did not mark, such as 13-11's "layer N") GuidTrackMark
// of its GUID. "" for a null track.
std::string TrackMarkOf(MediaTrack* tr);
// The track that carries `mark` (a GuidTrackMark: the track of that GUID). nullptr = none.
MediaTrack* FindTrackByMark(ReaProject* proj, const std::string& mark);
// The child of `parent` marked `mark`, found anywhere by its mark, else made as `parent`'s last
// child named `name` and marked (B5). nullptr when it could not be made.
MediaTrack* EnsureMarkedChild(ReaProject* proj, MediaTrack* parent, const std::string& name, const std::string& mark);
// Puts `item` (just placed or replaced for the track `base`, marked `base_mark`) where it overlaps no item: `base`, else
// its first overflow track that fits, else one of `others`, else a new overflow track right after ("Heel01", "Heel02").
// Nothing already placed moves. Returns the mark of the track it ends on (its tag's tk); "" when it could not move it.
std::string SettleOnLanes(ReaProject* proj, MediaItem* item, MediaTrack* base, const std::string& base_mark,
                          const std::vector<MediaTrack*>& others);
// B7c: a placed item still on the RAV track its tag records that now overlaps an item there (a
// follow move) moves to a free overflow track of the same track, re-tagged. True when moved.
bool FixLaneOverlap(ReaProject* proj, MediaItem* item);
// The lane cache: an item about to be deleted is dropped; an item changed in place is read again.
void ForgetLaneItem(MediaItem* item);
void RefreshLaneItem(MediaItem* item);

}  // namespace rav

#endif  // _WIN32
