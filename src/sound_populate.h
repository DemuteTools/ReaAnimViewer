// SPDX-License-Identifier: MIT
//
// Populate (13-8, REAPER): places each event's sound for the given animation items, one undo point.
// Epic 13 (D20). Created by 13-2 with declared interfaces and neutral stub bodies; story 13-8
// owns this file: it fills the stubs and may ADD declarations. Shared types: sound_model.h.
// The decisions are sound_populate_plan.h's (pure, host-tested).

#pragma once

#ifdef _WIN32

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "assign_view_model.h"  // 13-66 review: the staged entries Commit is given
#include "populate_progress.h"
#include "reaper_api.h"
#include "reaper_item_read.h"
#include "sound_assign.h"
#include "sound_model.h"
#include "sound_sync_plan.h"  // 13-35

namespace rav {

// Populates the items (the selected animation items): one undo point "RAV: Populate sounds".
SoundReport PopulateItems(const std::vector<MediaItem*>& items);

// ---- 13-8 additions ---------------------------------------------------------------------------

// Resolves this module's extra REAPER functions (D7).
void InitSoundPopulate(void* (*get_func)(const char* name));

// 13-56: a looped animation item extended (sound_follow.cpp): its populated events (those with a live
// populated sound) placed on the loop passes that miss a sound (review: PlanPassFill, Place steps only:
// nothing replaced, re-drawn or removed, no orphan prune, no report line), a node deleted by hand never
// placed again. The given items only (not their pools), on the current project. NO undo point: the
// follow runs after the user's gesture and rides it (13-9 F4).
SoundReport PopulateLoopPassesNoUndo(const std::vector<MediaItem*>& items);

// 13-35: Sync placed sounds. The populated sounds of the animation items `owners` (GUIDs) behind on a node of `scope`
// (sound_sync_plan.h BehindNodes) get the Library's settings now through Populate's engine, keeping the draw: same
// variation, track and position (a variation switched off is drawn again among the ones on); nothing placed, removed or
// replaced by another node, nothing else in the arrange moved. A hand-edited placed item (GUID in `overwrite`, any
// case) gets the Library's values and its nudge back to 0 when true, else keeps the user's edits (volume relative, fades,
// length, nudge) and takes the rest. `remember` writes the rule `rule` (Don't ask again) in the same undo point
// "RAV: Sync placed sounds". `counts` (optional) = what it did, per sound.
// 13-35b: `populate` = the chosen items holding a reshaped sound (a Library structure change): they get the usual Populate
// (PopulateOne, normal mode: a new draw, their behind sounds covered too), in the same undo point; an item in both lists
// is placed again only. counts->repopulated = how many.
struct SyncPlacedRequest {
    std::vector<std::string>    owners;
    std::vector<std::string>    populate;
    std::vector<std::string>    scope;
    std::map<std::string, bool> overwrite;
    bool                        remember = false;
    HandEditRule                rule = HandEditRule::Ask;
};
SoundReport SyncPlacedSounds(const SyncPlacedRequest& request, SyncCounts* counts = nullptr);

// PopulateItems, with the number of events it handled (`events`, optional).
// Antho 2026-10-12: what it did (placed / replaced / already in place / deleted by hand, not added back),
// also given as Info lines of the report.
struct PopulateCounts {
    int placed = 0, replaced = 0, removed = 0, kept = 0, deleted_kept = 0;  // sounds (a pile counts once)
};
// `revive_deleted` (the Populate button, Antho 2026-10-12): the sounds deleted by hand are placed again; the
// other callers (follow, copies) leave them deleted.
// 13-19: `progress` (optional) is told where the work is: once before any work, then before each item and
// each of its events (the caller paces its frames, populate_progress.h ProgressPacer). It must not touch
// the project.
// 13-68 (Antho 2026-10-18): `only_rids` (not empty) = only the events of these rules are placed; the other
// rules' events are left as they are (Attach selected items places one marker type, never the other libraries).
// What Populate and Reshuffle do with the sounds edited by hand in REAPER (their volume, volume curve, fades, length or
// place): kept while the sound under them changes, or put back to the Library's settings.
struct HandChoice {
    std::map<std::string, bool> overwrite;  // a placed item (GUID, upper case); one not listed follows the project's rule
    bool                        remember = false;  // Don't ask again: `rule` becomes the project's
    HandEditRule                rule = HandEditRule::Ask;
};
struct HandEditedSound {
    std::vector<std::string> items;  // its placed items' GUIDs
    std::string              name, owner;  // its own name, its animation item's
    double                   t = 0.0;      // its event's clip time
    HandEdit                 hand;
};
// The ones on these animation items (and their linked copies).
std::vector<HandEditedSound> HandEditedSounds(const std::vector<MediaItem*>& items);
using PopulateProgressFn = std::function<void(const PopulateProgress&)>;
SoundReport PopulateItemsCounted(const std::vector<MediaItem*>& items, int* events, PopulateCounts* counts = nullptr,
                                 bool revive_deleted = false, const PopulateProgressFn& progress = nullptr,
                                 const std::vector<std::string>& only_rids = {}, const HandChoice& hand = {});
// The items Populate acts on: the RAV items of `items` plus every other member of their pools.
std::vector<MediaItem*> PopulateTargets(const std::vector<MediaItem*>& items);
// The selected items that are RAV animation items.
std::vector<MediaItem*> SelectedRavItems();
// A new seed for the targets, then the populated events re-placed: one undo point
// "RAV: Reshuffle sounds" (no Replaced lines).
SoundReport ReshuffleItems(const std::vector<MediaItem*>& items, const HandChoice& hand = {});
// 13-68e v5 (the Attach manager's Reshuffle): only these events (an animation item, a rule id, a clip time) drawn again,
// as Reshuffle draws them (a new seed for their items, their draws not picked by hand erased, avoid-repeat carried
// across the items in time order), the other events left as they are: one undo point `undo_desc`. `counts` (optional).
struct ReshuffleEvent {
    MediaItem*  item = nullptr;
    std::string rid;
    double      t = 0.0;
};
SoundReport ReshuffleEvents(const std::vector<ReshuffleEvent>& events, const std::string& undo_desc, PopulateCounts* counts = nullptr);
// Sets the library of rule `block` of the item (and its pool; "" = inherit, kLibNoneWord = None, else a
// library uid), then re-places that rule's populated events: one undo point "RAV: Set rule library".
SoundReport SetRuleLibrary(MediaItem* item, int block, std::string library_uid);
enum class SoundValueLevel { Item, Rule, Event };
// Sets a Switch value at one level (Rule / Event: rule `block`, Event: clip time `t`; "" = inherit),
// pool-wide, then re-places the populated events it reaches: one undo point "RAV: Set sound value".
SoundReport SetSoundValue(MediaItem* item, SoundValueLevel level, int block, double t, std::string group_uid,
                          std::string value_uid);
// The library for these auto marker keys (sound_auto_assign.h) on the item's rules of those keys
// (pool-wide; "" = inherit, kLibNoneWord = None), their populated events re-placed: one undo point
// "RAV: Set auto marker library". Writes no store entry (13-15a: Project / Character own defaults).
SoundReport SetAutoMarkerLibrary(MediaItem* item, std::vector<std::string> keys, std::string library_uid);
// The same for one rule-level Switch value ("" = inherit): one undo point "RAV: Set sound value".
SoundReport SetAutoMarkerValue(MediaItem* item, std::vector<std::string> keys, std::string group_uid,
                               std::string value_uid);
// ---- 13-15b: the assignment window's Item scope --------------------------------------------------
//
// Several rules of the item in ONE undo point, pool-wide, their populated events re-placed. `rids` are the
// rules' ids; `blocks` are the item's rules that have no id yet (block indices): they get one first.
// "RAV: Set rule library" / "RAV: Set sound value". Nothing happens (no undo point) when nothing changes
// (the rids are not checked: an empty list does nothing).
SoundReport SetRulesAssignLibrary(MediaItem* item, std::vector<std::string> rids, LibState state, std::string library_uid,
                                  std::vector<int> blocks = {}, bool* changed = nullptr);
SoundReport SetRulesAssignValue(MediaItem* item, std::vector<std::string> rids, std::string group_uid,
                                std::string value_uid, std::vector<int> blocks = {}, bool* changed = nullptr);
// (`changed`, when given: false when the edit changed nothing, so no undo point was made.)
// 13-66: the assignment window's staged Switch values, written together: ONE undo point "RAV: Set sound values" and
// one re-place pass (each event of the rules the edits reach, once). An edit equal to what is stored changes nothing;
// when no edit changes anything there is no undo point (`changed` false).
// Review: the edits are the window's staged entries (PlanCommit decides which still apply: an Item entry whose item
// or rule is gone, or whose block no longer carries the rule id it was staged on, is skipped and counted).
// `counts` (optional) tells what was planned: edits, targets and the skipped ones.
SoundReport CommitAssignValues(const std::vector<assign::StagedEntry>& edits, bool* changed = nullptr, assign::CommitCounts* counts = nullptr);
// The RAV items of the project (the assignment window's item picker).
std::vector<MediaItem*> ProjectRavItems();
// 2026-10-21: every rule (and Project / Character key) pointing to a library the project no longer has goes back to
// inherit, on every RAV item (pool copies included); one undo point named `undo_desc` (null: none, inside a caller's
// scope). Returns how many were reset.
int ResetStaleRules(const char* undo_desc);

// 13-8 fix: these take their uids by value: a caller's reference into the sound store
// would dangle once the gesture replaces the store (ModifySoundStore).

// ---- 13-15a: layered assignment (sound_assign.h) -------------------------------------------------
//
// Each gesture is one undo point; it edits the store, then re-places the populated events of every
// RAV item whose effective library or values changed (ChangedRids). Nothing happens (no undo point)
// when nothing changes. Keys are body parts / part.types ("legs", "legs.step"). A character is given
// as a CharacterRef: its uid when stored, else its rig (skeleton + model + default name), which is
// stored at the first edit.
SoundReport SetProjectAssignLibrary(std::vector<std::string> keys, LibState state, std::string library_uid);
SoundReport SetProjectAssignValue(std::vector<std::string> keys, std::string group_uid, std::string value_uid);
SoundReport SetCharacterAssignLibrary(CharacterRef character, std::vector<std::string> keys, LibState state,
                                      std::string library_uid);
SoundReport SetCharacterAssignValue(CharacterRef character, std::vector<std::string> keys, std::string group_uid,
                                    std::string value_uid);
// Adopts the library's kit for `part` at the Project (an empty `character`) or the Character; a part already
// set at that level is left alone unless `replace`. "RAV: Use library kit".
SoundReport AdoptKit(std::string library_uid, std::string part, CharacterRef character, bool replace);
SoundReport RenameCharacter(std::string character_uid, std::string name);
// One character per model the project's items of that rig play (ProjectRigs), each named from its
// first file and starting with the character's settings. "RAV: Split character".
SoundReport SplitCharacter(std::string character_uid);
// 13-15c: the same for a character that may have no record yet (a rig the project plays, stored at the edit).
SoundReport RenameCharacterRef(CharacterRef character, std::string name);
// Stores the rig's character if it has no record, then splits it per model, in one undo point "RAV: Split character".
SoundReport SplitRig(CharacterRef character);
// The Library view's kit offer for a library: `accept` adopts its kit parts that are free at the Project level
// (the ones set are left alone), and either way the kit counts as offered, in one undo point "RAV: Use library kit"
// (declined: "RAV: Set library kit").
SoundReport OfferKit(std::string library_uid, bool accept);
// The body parts a library suggests itself for; `offered` -1 leaves kit_offered, 0 / 1 sets it.
SoundReport SetLibraryKit(std::string library_uid, std::vector<std::string> parts, int offered = -1);

// The rig of an item: its skeleton signature (SkeletonKey) and its model's signature (the meshes'
// shapes, ModelSignature: the clips of one model, each in its own file, share it), both cached per
// animation file and refreshed when the file changes ("" when the file does not load); its file name
// and bone count.
struct ItemRigInfo {
    std::string skeleton;
    std::string model;
    std::string file;
    int         bones = 0;
};
ItemRigInfo ItemRig(MediaItem* item);
// The rigs present in the project's RAV items: per model, its files and how many items play it.
struct RigModelCount {
    std::string              model;
    std::vector<std::string> files;  // first seen first
    int                      items = 0;
};
struct ProjectRig {
    std::string                skeleton;
    int                        bones = 0;
    int                        items = 0;
    std::vector<RigModelCount> models;
};
std::vector<ProjectRig> ProjectRigs();

// The events Populate would place on these items (their targets): events whose rule resolves to a
// library that is not blocked.
int CountPopulateEvents(const std::vector<MediaItem*>& items);
// Resilience 2026-10-19: the events of these items (their targets) holding a sound deleted by hand (what Restore puts back).
int CountDeletedByHandEvents(const std::vector<MediaItem*>& items);
// The item of the current project with this GUID (nullptr when none).
MediaItem* FindItemByGuid(const std::string& guid);
// ItemGuidOf: reaper_item_read.h (13-51, shared).
// Selects this item alone in REAPER.
void SelectOnlyItem(MediaItem* item);

}  // namespace rav

#endif  // _WIN32
