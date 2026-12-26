// SPDX-License-Identifier: MIT
//
// 13-35 (ImGui): Sync placed sounds in the Library view (mockup maquette-sync-placed-sounds-13-35.html): the Placed
// sounds card at the top of the tree, the ↻ mark of a node whose placed sounds are behind, the node panel's pending
// line, and the two dialogs (where to apply it: the animation items; then the sounds edited by hand: Keep / Overwrite).
// The gesture is Populate's (sound_populate.h SyncPlacedSounds), one undo point.

#pragma once

#ifdef _WIN32

#include <functional>
#include <string>
#include <vector>

#include "sound_populate.h"  // HandEditedSound, HandChoice

namespace rav {

// Plugs the card and the marks into the library tree (LibraryTreeHooks::sync_card / sync_mark); called each frame.
void MergeSyncTreeHooks();
// The card of library `lib` (nothing when no placed sound plays from it).
void DrawPlacedSoundsCard(const std::string& lib);
// The width of the marks' column (every row reserves it, a mark or not).
float SyncMarkColumnWidth(const std::string& lib);
// The ↻ N mark of `node`, its right edge at `right_x`, centred on `cy`; its click opens the dialog limited to the node.
// Returns the width it took (0 = none).
float DrawSyncMark(const std::string& lib, const std::string& node, float right_x, float cy);
// The node panel's line "Not yet on N placed sounds: <change>  [Sync this node…]" (nothing when none is behind).
void DrawSyncPendingLine(const std::string& lib, const std::string& node);
// Opens the where-dialog for library `lib` (`node` "" = every change of the library).
void OpenSyncDialog(const std::string& lib, const std::string& node);
// Before `verb` (Populate, Reshuffle) runs on sounds edited by hand: the project's rule decides, else the Keep / Overwrite
// dialog asks and `go` runs with the choice once it is drawn (never when cancelled). No such sound: `go` runs at once.
void AskHandEdits(const std::vector<HandEditedSound>& sounds, const std::string& verb, std::function<void(const HandChoice&)> go);
// The dialogs (modal cards), drawn each frame of the Library and Tagging views; the gesture runs after them.
void DrawSyncDialogs();

}  // namespace rav

#endif  // _WIN32
