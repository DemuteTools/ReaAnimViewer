// SPDX-License-Identifier: MIT
//
// Which track a placed sound goes on (pure, no REAPER). The REAPER session decides, RAV follows it: a sound goes
// with the placed sounds most like it, wherever the user put them. What a sound is comes from the Library (its node:
// library, Switch values, Blend layer) and its event, never from a track. The REAPER side is sound_tracks.h.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "sound_model.h"

namespace rav {

// What a sound is: (key, value) pairs sorted by key. Keys: "lib", "layer" (only inside a Blend), "g:<group uid>" (one
// per Switch on its path, "g:<uid>#2" for the same group nested again), "rid", "owner", "part". A key a sound does not
// have reads as "".
struct SoundKind {
    std::vector<std::pair<std::string, std::string>> v;
    std::string Get(const std::string& key) const;
    void        Set(const std::string& key, const std::string& value);
    bool        operator==(const SoundKind& o) const { return v == o.v; }
};
// The Library half of a kind (lib, layer, Switch values) for a Sound of `lib`.
SoundKind LibraryKindOf(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid);

// "Separate tracks for each": the Switch groups of `lib` the user ticked, as stored on it (the "g:<group uid>" words
// of SoundLibrary::track_levels; the other words, of the older Track template, are ignored), in order, each once.
std::vector<std::string> SeparateGroups(const SoundLibrary& lib);
// Ticks or unticks one group. False when nothing changed.
bool SetSeparateGroup(SoundStore& store, const std::string& lib_uid, const std::string& group_uid, bool on);
// The groups the library's Switches use, in the order its nodes list them, each once.
std::vector<std::string> GroupsUsed(const SoundLibrary& lib);
// The keys whose values never share a track unless the user puts them together: the library, the Blend layer (the
// layers of one event always overlap), and the groups of SeparateGroups.
std::vector<std::string> SeparateKeys(const SoundLibrary& lib);

// One sound already in the project. `home` = the track it counts for (its own, or the one it overflowed from).
// `by_user` = the user put it on that track.
struct PlacedSound {
    SoundKind   kind;
    std::string home;
    bool        by_user = false;
};

// The tracks for a sound of `kind`, best first, empty = none yet (a new track). A track qualifies when it holds a sound
// with the same values for every key of `apart`, and those values are the most common there or the user put one there.
// Then: the tracks where the very same kind lives, the most of it first; without any, the one track whose sounds look
// most like it, a key counting only as much as the project's tracks already separate it.
std::vector<std::string> RankHomes(const std::vector<PlacedSound>& placed, const SoundKind& kind,
                                   const std::vector<std::string>& apart);
// True when `home` does not qualify for `kind` (as RankHomes): a sound RAV put there belongs elsewhere now.
bool IsMisplaced(const std::vector<PlacedSound>& placed, const std::string& home, const SoundKind& kind,
                 const std::vector<std::string>& apart);

// A new track's name: the library's, then the value names of its separated groups and its Blend layer's, joined with
// the store's separator ("Footsteps", "Footsteps_Wood", "Footsteps_Wood_Thud").
std::string NewHomeName(const SoundStore& store, const SoundLibrary& lib, const std::string& sound_uid);

}  // namespace rav
