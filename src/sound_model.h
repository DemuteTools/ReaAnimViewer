// SPDX-License-Identifier: MIT
//
// Epic 13 (D20, story 13-2) -- the shared sound model: Switch Groups, sound libraries (a tree
// of Switch / Random / Blend / Sound nodes), the per-animation-item sound state (values,
// draws, placements) and the tag on each item RAV places. Pure, header only, no REAPER.
//
// FROZEN after 13-2 (architecture.md D20): a wave story never edits this file; a needed change
// goes to the orchestrator. Text grammars: sound_record.h. Ids are random 16-hex strings
// (NewSoundUid, rule_record.h), never indices.
//
// 13-15a: append-only extension (assignment layers), orchestrator decision: SoundAssign,
// SoundCharacter, SoundStore::project / characters, SoundLibrary::kit, RuleSounds::none.
// 13-20/23/25 (spec 13-20-23-25 D4): append-only extension (parts, zones, sync points, roles):
// SoundFrame cuts / syncs, SoundData divide / roles / sync / zones, SwitchValue::roles,
// SoundDraw::part, PlacedTag::pt. 13-31: SoundNode::layer_roles / layer_keep_offset.
// 13-62 (spec 13-62 Contract): SoundFrame::owners, PartSettings, SoundData::parts.
// 13-62h (spec 13-62h Contract): EditZone, SoundFrame::zones, PartSettings::fader_db, SoundData::gap_xfade.
// 13-62i (spec 13-62i A0): kWholePart, EditZone::fade_in_shape / fade_out_shape, SoundData::fader_db.
// 13-68 v2 (spec 13-68): SoundLibrary::attached / attached_type. v3: SoundData::keep_rate, SwitchGroup::rav_owned.
// 13-73 (spec 13-73): SidePattern, NewSoundSides, SoundFrame::side / side_hand, SoundData::sides / side_pattern.
// 13-35 (spec 13-35): PlacedTag::NodePrint / Written, PlacedTag::lib / va / has_wr / wr.
// SoundLibrary::track_levels.
//
// Every `kept` member holds text this version did not understand, written back as read:
// unknown fields ("key=value" tokens) of the object's own line, and `kept_lines` the unknown
// lines read right after it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fade_curve.h"         // 13-75: FadeCurve
#include "file_change_check.h"  // FileVersion (13-54 review: what peaks were read from)

namespace rav {

enum class SoundNodeType { Sound, Random, Blend, Switch };

// How a file is found again (13-5): the name ignoring case, the size, the length (s, +-1.5 ms);
// the paths are hints; mtime is a hint only, never a match key.
struct AssetIdentity {
    std::string name;            // file name with extension
    int64_t     size = -1;       // bytes, -1 = unknown
    double      length = -1.0;   // seconds, -1 = unknown
    std::string last_path;       // the absolute path last seen
    std::string rel_path;        // relative to the project folder, "" = none
    int64_t     mtime = 0;       // hint only
};

// How a Sound's variations (frames) were detected (13-3).
enum class DetectMode { Whole, Takes, TakeMarkers, Silence };

struct SilenceParams {  // 13-17b (Antho 2026-10-12): 200 ms gap, 100 ms tail; 13-67b (Antho 2026-10-17): -60 dB for new Sounds
    double threshold_db = -60.0;
    double min_gap_ms = 200.0;
    double preroll_ms = 5.0;
    double tail_ms = 100.0;
    bool   operator==(const SilenceParams& o) const
    {
        return threshold_db == o.threshold_db && min_gap_ms == o.min_gap_ms && preroll_ms == o.preroll_ms && tail_ms == o.tail_ms;
    }
    bool operator!=(const SilenceParams& o) const { return !(*this == o); }
};

// 13-62i: the part key of an undivided Sound's zones (its one implicit part: the whole Sound). Never "" (a Gap) and
// never a value uid (those are 16-hex). Its settings are the Sound's own (PartSettingsOf returns none for it).
constexpr const char kWholePart[] = "*";

// 13-62h (spec 13-62h Contract): one zone of a Sound's variation, laid on the file (absolute source
// seconds; 13-62i: every Sound, a divided one's parts or an undivided one's kWholePart, in Takes mode on its take's
// own source). A part zone (`part` = a divide value uid, or kWholePart) is the REAPER item Populate places; a Gap (`part` "") is
// a wormhole between the two zones it touches: playback jumps it and glues them with a crossfade of xl + xr
// (its left / right sides). `slot_a` / `slot_b`: the cuts around a part zone (its automatic edges never cross
// them); `a_hand` / `b_hand`: an edge dragged by hand (else it follows its part's Pre-roll / Tail);
// `a_auto_cut`: its left cut is RAV's and follows its Pre-roll before `onset` (the detected onset, -1 none).
// `snap`, `fade_in`, `fade_out`: its own (none = automatic / default). `db`: its own gain. sound_zones.h.
struct EditZone {
    double                                           a = 0.0, b = 0.0;
    std::string                                      part;  // value uid; "" = Gap
    double                                           slot_a = 0.0, slot_b = 0.0;
    bool                                             a_hand = false, b_hand = false, a_auto_cut = false;
    double                                           onset = -1.0;
    std::optional<double>                            snap, fade_in, fade_out;  // s (snap: absolute)
    double                                           db = 0.0;
    double                                           xl = 0.0, xr = 0.0;  // Gap crossfade sides (s)
    std::vector<std::pair<std::string, std::string>> kept;                // unknown fields of its `fzone` line
    // 13-62h review (R2): its automatic snap as measured on the file's peaks (`t`, absolute: its part's Sync point +
    // Offset) and what it was measured for (its edges, the Sync mode, the Attack threshold, the Offset). Used while
    // they still hold, so a placement never depends on whether the peaks can be read (ZoneSnap; `as` in its fzone).
    struct AutoSnap {
        bool   set = false;
        double t = 0.0, a = 0.0, b = 0.0, thr = 0.0, off = 0.0;
        int    mode = 0;
        // Fix 2026-10-19: measured on the file's samples (PeakData::samples), not on its peak bins (a few ms
        // early): one measured on the bins is measured again as soon as the samples can be read.
        bool   fine = false;
        // Freeze audit #2, runtime only (neither saved nor compared): `rough` = measured on the bins during a live
        // drag (its commit measures it on the samples: SettleZoneSnaps); `tried` = the samples could not settle it
        // for these values (silence, a span too long, a file that does not open): not read again until it changes.
        bool   rough = false, tried = false;
        bool operator==(const AutoSnap& o) const
        {
            return set == o.set && (!set || (t == o.t && a == o.a && b == o.b && thr == o.thr && off == o.off && mode == o.mode &&
                                             fine == o.fine));
        }
        bool operator!=(const AutoSnap& o) const { return !(*this == o); }
    };
    AutoSnap                                         auto_snap;
    // 13-62i (appended): its own fades' shapes (REAPER's C_FADEINSHAPE / C_FADEOUTSHAPE index, 0 = linear), read only
    // with its own fade on that side (a frame's shaped fades migrated).
    int                                              fade_in_shape = 0, fade_out_shape = 0;
    // 13-75 (appended): their curvatures (REAPER's D_FADEINDIR / D_FADEOUTDIR, -1..1; none = the shape's preset, as
    // REAPER sets it with the shape: fade_curve.h). Unlike the lengths they apply whatever gives the fade its length
    // (its own, At cuts, its part's, the Sound's), but a side a Gap holds: that crossfade's curves are the Gap's.
    // A Gap's: fade_out_* = the curve of the left zone's fade-out across it (its xl / left side), fade_in_* = the
    // right zone's fade-in (its right side); 0 / none = linear, as before 13-75.
    std::optional<double>                            fade_in_dir, fade_out_dir;
    bool IsGap() const { return part.empty(); }
};

// One variation of a Sound: a stretch of its source (source seconds).
struct SoundFrame {
    double                   start = 0.0;
    double                   length = 0.0;
    bool                     on = true;    // part of the draw
    double                   db = 0.0;     // per-variation gain
    bool                     hand = false; // edited by hand (kept across a re-detect)
    std::vector<std::string> kept;
    // Fades (Antho 2026-10-12; after `kept` so brace-initialised frames keep their meaning): seconds,
    // < 0 = none set here (the Sound's default fade applies). Shape = REAPER's C_FADEINSHAPE /
    // C_FADEOUTSHAPE index (0 = linear).
    double                   fade_in = -1.0;
    double                   fade_out = -1.0;
    int                      fade_in_shape = 0;
    int                      fade_out_shape = 0;
    // 13-23 / 13-25 (spec 13-20-23-25 D4, appended): the variation's parts and sync points, stored so
    // Populate never re-detects (D6). Absolute source seconds. `cuts`: the parts' edges inside the frame
    // (parts - 1 of them when the Sound is divided, none when combined); `cuts_hand`: moved by hand
    // (kept across a threshold change, cleared by Reset to detected); `cut_unsure`: RAV's cut is a guess
    // (2 parts, two candidates within 3 dB). `syncs`: one sync point per part (1 when combined; -1 for a
    // part with nothing left), as measured by RefreshParts; `hand_syncs`: sync points moved by hand (any
    // count; the one inside a part's spans wins for that part).
    std::vector<double>      cuts;
    bool                     cuts_hand = false;
    bool                     cut_unsure = false;
    std::vector<double>      syncs;
    std::vector<double>      hand_syncs;
    // 13-28: per-part gains (dB) set by a "Per part" Normalize, keyed by the part's Switch value uid. A part
    // with none plays at `db` (FrameGainDb).
    std::map<std::string, double> part_db;
    // 13-54: each part as a section inside the variation: per raw span of the variation (PartSpansOf, in
    // time order), the start and end (absolute source s) of what is placed once the Sound's pre-roll and
    // tail are applied around the part's own sound (PartPieces). Silence mode + divided only; empty
    // or stale (another span count, out of bounds) = the raw spans. Measured by RefreshParts /
    // MeasureSyncs from the peaks, never edited by hand.
    std::vector<double>      part_trims;
    // 13-54 review: what `part_trims` were measured with (PartTrimKey: the threshold, pre-roll, tail, the
    // raw spans and the file's date + size). Another key = stale trims (PartTrimsStale).
    std::string              part_trim_key;
    // 13-62 (appended): who owns each piece between the cuts (decision 11, comping): one value uid per piece,
    // `cuts.size() + 1` of them, in time order. Empty = the legacy rule (piece k -> divide_values[min(k, n-1)],
    // with parts - 1 cuts). Any comp gesture (AssignRange, a cut removed by MoveCut) fills it; with it set, a
    // variation may hold any number of cuts and a part several separate pieces.
    std::vector<std::string> owners;
    // 13-62h (appended): the variation's zones (sound_zones.h), time ordered; the frame's start / length are
    // its first zone's start and its last zone's end. 13-62i: every Sound (undivided: kWholePart zones; Takes mode:
    // on its take's own source, each take a timeline of its own).
    std::vector<EditZone>    zones;
    // 13-73 (appended): its Left / Right side (which foot or hand it is a step of; never a channel). `side`: the
    // rule's side ('L' / 'R'), set when the variation became known (Pattern, then kept by time across re-detections);
    // 0 = not set yet (it follows the Pattern from its neighbours: FrameRuleSides, sound_entries.h). `side_hand`:
    // set by hand ('L' / 'R'; 0 = follows the rule).
    char                     side = 0;
    char                     side_hand = 0;
};

// The Sound-level default fades (s): every variation with no fade of its own gets them.
constexpr double kDefaultFadeIn = 0.001;
constexpr double kDefaultFadeOut = 0.005;

enum class SoundSourceKind { Item, File };

// Where a Sound comes from: an item of the project (its GUID) or a file (its identity).
struct SoundSource {
    SoundSourceKind kind = SoundSourceKind::Item;
    std::string     item_guid;
    AssetIdentity   asset;
    // Antho 2026-10-13: the gain (dB) of the item it was imported from, given to every detected variation
    // (as in REAPER, the item's gain sits on what it plays). Kept when the Sound becomes a file (User
    // Library), so a later detection on the file still starts from it. An item Sound reads its live item.
    double          item_db = 0.0;
    // A generated sound's name in the footstep model ("hollow"): Populate makes a new file for each event, the Sound's own
    // file is only its example (sound_generate.h). "" = none.
    std::string     gen;
};

// 13-73: how a Sound's variations get their Left / Right side, in time order.
enum class SidePattern { AltLR, AltRL, AllLeft, AllRight };
// 13-73: whether a new Sound starts with Left / Right on (Sound Edit Options > New sounds, the user's pref; Off by default,
// Antho 2026-10-19). Saved Sounds keep their own (a missing `sides` reads Off).
inline bool& NewSoundSidesRef()
{
    static bool on = false;
    return on;
}
inline bool NewSoundSides() { return NewSoundSidesRef(); }
inline void SetNewSoundSides(bool on) { NewSoundSidesRef() = on; }

// 13-25: where a variation's (or part's) sync point sits before its offset: the attack, the loudest
// bin, or the start of its first span.
enum class SyncMode { Attack, Peak, SliceStart };
// 13-67b: the snap offset mode a new Sound gets (Sound Edit Options, the user's pref; Peak until the pref is read).
// Saved Sounds keep their own mode (sound_record.cpp reads a missing `sync` as the old default, Attack).
inline SyncMode& NewSoundSyncModeRef()
{
    static SyncMode m = SyncMode::Peak;
    return m;
}
inline SyncMode NewSoundSyncMode() { return NewSoundSyncModeRef(); }
inline void     SetNewSoundSyncMode(SyncMode m) { NewSoundSyncModeRef() = m; }
// Antho 2026-10-20: the silence detection a new Sound gets (burger menu > Library > Sound Edit > New sounds, the
// user's pref; SilenceParams{}'s built-in values until the pref is read). Saved Sounds keep their own (sound_record.cpp
// reads a missing thr / gap / pre / tail as the pinned old defaults, never this).
inline SilenceParams& NewSoundSilenceRef()
{
    static SilenceParams p;
    return p;
}
inline SilenceParams NewSoundSilence() { return NewSoundSilenceRef(); }
inline void          SetNewSoundSilence(const SilenceParams& p) { NewSoundSilenceRef() = p; }
constexpr double kDefaultSyncOffsetMs = 0.0;  // Antho 2026-10-19: on the point itself (was -2 ms, 13-25)
// 13-23 (A4): the fade each part gets at a cut or zone edge (s).
constexpr double kDefaultCutFade = 0.002;
// 13-62h: the crossfade a new Gap gets (s, total of both sides).
constexpr double kDefaultGapXfade = 0.010;

// 13-20: a zone of a Sound's source (source seconds). `to` "" = excluded (never placed), else a value
// uid of the Sound's divide group: that stretch belongs to that part. Later zones win.
struct SoundZone {
    double                   start = 0.0;
    double                   length = 0.0;
    std::string              to;
    std::vector<std::string> kept;
};

// 13-23: one entry of a role -> value map (a Sound's own override of its divide group's roles).
struct RoleValue {
    std::string role;   // a side-free role key: "heel", "toe_end", a custom role's key
    std::string value;  // a value uid of the divide group
};

// 13-41: a Sound forced to mono (the Edit window): Off = as the file; Left / Right = that channel alone;
// Sum = L + R mixed. Placed as the take's channel mode (I_CHANMODE, ChanModeFor), heard on audition.
enum class MonoMode { Off, Left, Right, Sum };

// 13-62 (decisions 2-8): one part's own settings on a divided Sound, keyed by its Switch value uid. A
// field left unset follows the Sound's (PartPrerollMs ... in sound_entries.h); touching it in the Edit
// window makes it the part's own, its revert arrow unsets it. Saved with the Sound (project + .ravlib, a `part` line),
// cleared when Divide by changes (SetDivide).
struct PartSettings {
    std::string              value;  // the divide value uid
    std::optional<double>    preroll_ms, tail_ms;
    std::optional<SyncMode>  sync_mode;
    std::optional<double>    sync_offset_ms;
    std::optional<double>    gain_db;      // on top of the variation dB and the per-part Normalize (decision 3)
    std::optional<int>       norm_mode;    // a NormMode index (normalize_presets.h)
    std::optional<double>    norm_target;  // dB
    std::optional<MonoMode>  mono;
    std::optional<double>    fade_in, fade_out;  // s: on both edges of each of its pieces (decision 6)
    std::vector<std::string> kept;               // unknown fields of its `part` line
    // 13-62h (appended): what the lane fader has applied to every zone of this part (dB, a view: never added at
    // placement; ShiftPartGain).
    std::optional<double>    fader_db;
};

// A Sound leaf's data. `frames` = the detected (pre-edit) variations, stored: Populate never
// re-detects (D6).
struct SoundData {
    SoundSource              source;
    DetectMode               mode = DetectMode::Whole;
    SilenceParams            silence = NewSoundSilence();  // Antho 2026-10-20: the user's default
    std::vector<SoundFrame>  frames;
    bool                     edited = false;        // frames edited after detection
    bool                     linked_copies = true;  // copies of the pile share the takes
    // 13-68 v3 (appended): its copies keep the source take's playrate, pitch and preserve-pitch (an Attached
    // library's sources, tuned by ear on the timeline) instead of playing as auditioned at rate 1.
    bool                     keep_rate = false;
    std::vector<std::string> kept;
    double                   fade_in = kDefaultFadeIn;    // default fades of its variations (s)
    double                   fade_out = kDefaultFadeOut;
    // 13-23 / 13-20 / 13-25 (spec 13-20-23-25 D4, appended). Divided by a Switch Group: `divide_group`
    // ("" = combined) and its value uids at divide time (part k = value k, in time order). `role_map`:
    // this Sound's own role -> value map (empty = the group's, SwitchValue::roles). `lanes_split`: the
    // Edit window draws one lane per value. Sync point: mode + offset (ms). `cut_fade`: the fade at a
    // cut or zone edge (s). `zones`: excluded / forced stretches of the source.
    std::string              divide_group;
    std::vector<std::string> divide_values;
    std::vector<RoleValue>   role_map;
    bool                     lanes_split = false;
    SyncMode                 sync_mode = NewSoundSyncMode();  // 13-67b: was Attack
    double                   sync_offset_ms = kDefaultSyncOffsetMs;
    double                   cut_fade = kDefaultCutFade;
    std::vector<SoundZone>   zones;
    // 13-41 (appended): forced to mono.
    MonoMode                 mono = MonoMode::Off;
    // 13-62 (appended): the parts' own settings (at most one entry per divide value).
    std::vector<PartSettings> parts;
    // 13-62h (appended): the crossfade of a new Gap (s, half on each side: "At Gaps").
    double                   gap_xfade = kDefaultGapXfade;
    // 13-62i (appended): what the fader of the implicit part (kWholePart, an undivided Sound) has applied to its zones
    // (dB, a view: PartSettings::fader_db's home for the part that has no PartSettings).
    std::optional<double>    fader_db;
    // 13-67b (appended): the variations (and their zones) of the mode last left, kept while another mode is shown, so
    // switching back (e.g. Silence -> Takes -> Silence) gives the hand edits back (SwitchDetectMode). `parked_mode` /
    // `parked_edited`: that mode and its `edited` flag. Saved (`park` / `pframe` / `pzone` lines).
    std::vector<SoundFrame>  parked;
    DetectMode               parked_mode = DetectMode::Whole;
    bool                     parked_edited = false;
    // 13-73 (appended): Left / Right per variation (Parts card): on, a left event plays a Left variation, a right one a
    // Right one (sound_draw.h SideVariations); the Pattern gives each variation its side in time order.
    bool                     sides = NewSoundSides();
    SidePattern              side_pattern = SidePattern::AltLR;
};

// A Switch's value -> child.
struct SwitchCase {
    std::string              value_uid;
    std::string              child_uid;
    std::vector<std::string> kept;
};

// A node's volume over Intensity (level_curve.h): points from 0 to 100, `shape` = the segment that leaves the point.
enum class CurveShape { Linear, Log, Exp, S, Constant };
struct LevelPoint {
    double     x = 0.0;
    double     db = 0.0;
    CurveShape shape = CurveShape::Linear;
};
inline bool operator==(const LevelPoint& a, const LevelPoint& b) { return a.x == b.x && a.db == b.db && a.shape == b.shape; }
inline bool operator!=(const LevelPoint& a, const LevelPoint& b) { return !(a == b); }

struct SoundNode {
    std::string              uid;
    std::string              parent;  // "" = the library's root
    SoundNodeType            type = SoundNodeType::Random;
    std::string              name;
    double                   volume_db = 0.0;   // on the node (multiplies down the tree)
    double                   offset_ms = 0.0;   // Blend: this child's offset in its Blend parent
    int                      avoid_repeat = 2;  // Random: avoid repeating the last N
    // Switch only.
    std::string              group_uid;
    std::vector<SwitchCase>  cases;
    std::string              default_value;   // value uid: overrides the group's ("" = the group's default, DefaultValue)
    std::string              preview_value;   // value uid ("" = the default)
    std::vector<std::string> unassigned;      // child uids on no value (the orange list)
    // User Library sounds (13-11): the destination folder ("Lands in").
    std::string              lands_in;
    // Sound only.
    SoundData                sound;
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
    // 13-31: a Blend layer's role keys (EventRoleKey form): on an event with a role, a Blend where some
    // child has a role plays only the children holding it; "" list = combined events only.
    std::vector<std::string> layer_roles;
    // 13-31: keep offset_ms on events with a role (off: the offset applies on combined events only).
    bool                     layer_keep_offset = false;
    // Its volume follows each event's Intensity: this curve's dB on top of volume_db (empty = it does not).
    std::vector<LevelPoint>  level_curve;
    // The transient of the generated sounds in it (SoundSource::gen), added down the tree as volumes are: its dB, and that following each event's Intensity (as level_curve).
    double                   transient_db = 0.0;
    std::vector<LevelPoint>  transient_curve;
    // A Blend layer that lasts from the event's Start to its Stop: its sound loops over that length, its volume curves
    // written as an envelope. Without a Stop it plays once.
    bool                     layer_span = false;
    // 13-72 (appended): an Unassigned child keeps where it was before the tree gesture that put it there:
    // its path then ("Steps › LocomotionType › Run"), and when it was a Switch value's content, that
    // Switch and value ("Put back where it was"). Set and cleared by the tree edits (library_tree_edit.cpp).
    std::string              was_path;
    std::string              was_switch;
    std::string              was_value;
};

struct SwitchValue {
    std::string              uid;
    std::string              name;
    std::vector<std::string> kept;
    // 13-23 (D2): the side-free role keys whose events get this value's part ("heel", "toe_end"...). A
    // key belongs to at most one value of a group.
    std::vector<std::string> roles;
};

struct SwitchGroup {
    std::string              uid;
    std::string              name;
    // 13-68 v3 (appended): a group RAV made and manages (Side, an Attached library's per-animation layers): shown
    // "RAV - <name>", never renamed, deleted or given values by hand.
    bool                     rav_owned = false;
    std::vector<SwitchValue> values;
    std::string              default_value;  // 13-18: value uid ("" = the first value); a Switch's own overrides it
    // Its value follows each event's Intensity, in place of the default: `values` from the softest to the hardest, `cuts`
    // = where each but the first starts (0..100; empty = equal shares, IntensityCuts).
    bool                     by_intensity = false;
    std::vector<double>      cuts;
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
};

struct SoundLibrary {
    std::string              uid;
    std::string              name;
    uint32_t                 color = 0;   // 0 = none, else 0x1000000 | 0xRRGGBB (Block::color form)
    std::string              root;        // the root node's uid
    bool                     user = false;  // 13-77a: legacy, read only (a pre-13-77 project's User Library); never written
    // 13-77a: linked = a .ravlib file name of the User Library folder (LibraryLinked, library_tree_edit.h).
    std::string              ravlib_path;
    std::vector<SoundNode>   nodes;         // children in line order
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
    // 13-15a: the body parts this library suggests itself for (a kit, sound_assign.h part ids); it
    // travels in the .ravlib and is never read by resolution. `kit_offered`: the kit was offered
    // to the project already.
    std::vector<std::string> kit;
    bool                     kit_offered = false;
    std::vector<std::string> kit_kept;  // unknown fields of its `kit` line
    // 13-68 v2 (appended): an Attached library (the "Attached" category of the Library tree): made by
    // "RAV: Tagging - Attach selected items to selected marker" from the selected sounds, named after the
    // marker type. A project library otherwise (never `user`).
    bool                     attached = false;
    // 13-68 v2 (appended): the marker type an Attached library serves (found by it, so a rename keeps it; ""
    // = an older one, found by its name).
    std::string              attached_type;
    // "Separate tracks for each": "g:<group uid>" words (sound_home_plan.h SeparateGroups; `tpl=`). The other words an
    // older Track template left here are ignored.
    std::vector<std::string> track_levels;
};

// A Switch Group's value at one level (item, rule, event, auto marker type).
struct ValueSet {
    std::string              group_uid;
    std::string              value_uid;
    std::vector<std::string> kept;
};

// The sound an auto marker type gets (Antho 2026-10-12, 13-8): the library and rule-level Switch
// values the Tagging view's Smart Detection section sets per marker type, before or after Detect.
// Detect gives it to the rule of each auto block of that key with no library yet; an edit in the
// section or in an auto block's Sound card writes both (sound_auto_assign.h).
struct AutoSoundAssign {
    std::string              key;      // AutoSoundKey (sound_auto_assign.h): "step:L", "slide_heel:R"...
    std::string              library;  // library uid ("" = none)
    std::vector<ValueSet>    values;   // rule-level Switch values
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
};

// ---- 13-15a: assignment layers (Kit > Project > Character > Item > Event) -----------------------

// inherit = this level says nothing; None = place nothing, on purpose; Library = that library.
enum class LibState { Inherit, None, Library };

// One target at Project or Character level: a body part ("legs") or a part and type ("legs.step";
// the type is an AutoType word, or "rules" for the bone rules of that part).
struct SoundAssign {
    std::string              key;
    LibState                 state = LibState::Inherit;
    std::string              library;       // state Library: its uid
    bool                     kit = false;   // adopted from a library's kit
    std::vector<ValueSet>    values;        // Switch values at this target
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
};

// A rig the project knows (recognised by its skeleton signature), with its own assignments.
struct SoundCharacter {
    std::string              uid;
    std::string              name;
    std::string              skeleton;    // SkeletonKey (16 hex)
    std::string              model;  // "" = the whole rig; else a split's model signature (ModelSignature)
    std::vector<std::string> files;       // model file names seen (a hint)
    std::vector<SoundAssign> assigns;
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
};

// 13-77a: the common version of a linked library: the .ravlib text this project last read from or wrote to the
// file (the merge base of 13-77b), in the project's uid space, with a plain "RAVLIB 2" header line.
struct LinkBase {
    std::string                                      lib_uid;
    std::string                                      text;
    std::vector<std::pair<std::string, std::string>> uid_map;  // file uid -> project uid, the renewed ones only
    int64_t                                          synced_at = 0;  // unix s
    std::string                                      file_by;  // who wrote the file (its header `by`) when read / written
    int64_t                                          file_at = 0;
    // Review 13-77b H3 (appended): the file's own text as this project last read or wrote it, in the project's uid
    // space ("" = unknown: a project saved before; every difference then reads as changed on both sides), and the
    // count of Applies (the Ctrl+Z journal follows it).
    std::string                                      file_base;
    int64_t                                          syncs = 0;
    std::vector<std::string>                         kept;
    std::vector<std::string>                         kept_lines;
};

// The project's store (the .rpp's <RAVSOUNDS chunk).
struct SoundStore {
    int                       version = 1;
    std::vector<SwitchGroup>  groups;
    std::vector<SoundLibrary> libraries;
    std::vector<std::string>  kept;  // unknown fields of the header line
    std::vector<std::string>  kept_lines;  // unknown lines right after the header line
    // Antho 2026-10-12 (13-8): each auto marker type's sound (written right after the header).
    std::vector<AutoSoundAssign> auto_sounds;  // 13-15a: read for migration only, never written
    // 13-15a: the project's and the characters' assignments.
    std::vector<SoundAssign>     project;
    std::vector<SoundCharacter>  characters;
    // 13-68e v5 (appended): the Attach manager's "Apply to" (0 Item, 1 Anim, 2 Project; header field `amscope`, written
    // only when not Anim): how far an Attach manager gesture, or a gesture on an instance in REAPER, goes.
    int                          attach_scope = 1;
    // 13-77a (appended): the common version of each linked library (`linkbase` / `bline` lines, after the libraries).
    std::vector<LinkBase>        link_bases;
};

// ---- Per-animation-item state (the take's P_EXT:RAV_SOUNDS) -------------------------------------

// A draw: which variation (pick) a Random / Sound node gave this event.
struct SoundDraw {
    std::string              node;
    int                      pick = -1;
    bool                     hand = false;  // picked by hand: kept on Reshuffle
    std::vector<std::string> kept;
    std::string              part;  // 13-23: the part (value uid) this draw is for ("" = whole)
};

enum class Ownership { Populated, Attached, Spread, Deleted };

struct SoundPlacement {
    std::string              item_guid;
    std::string              node;
    Ownership                own = Ownership::Populated;
    double                   offset_s = 0.0;  // the user's nudge, kept while following
    int                      variation = -1;
    std::string              track_guid;
    std::vector<std::string> kept;
};

// One event = (rule id, clip time), matched within +-30 ms.
struct EventSounds {
    std::string                 rid;
    double                      t = 0.0;
    std::vector<ValueSet>       overrides;  // event-level Switch values
    std::vector<SoundDraw>      draws;
    std::vector<SoundPlacement> placed;
    std::vector<std::string>    kept;
    std::vector<std::string>    kept_lines;
};

struct RuleSounds {
    std::string              rid;
    std::string              library;  // library uid ("" and !none = inherit)
    std::vector<ValueSet>    values;   // rule-level Switch values
    std::vector<std::string> kept;
    std::vector<std::string> kept_lines;
    bool                     none = false;  // 13-15a: "None (place nothing)"
};

struct ItemSounds {
    int                       version = 1;
    uint64_t                  seed = 0;
    std::vector<ValueSet>     item_values;  // item-level Switch values
    std::vector<RuleSounds>   rules;
    std::vector<EventSounds>  events;
    std::vector<std::string>  kept;
    std::vector<std::string>  kept_lines;
};

// The tag on each item RAV placed (item P_EXT:RAV_SND). Never on a folder item.
struct PlacedTag {
    std::string owner;  // the animation item's GUID
    std::string rid;
    double      t = 0.0;
    std::string node;
    Ownership   own = Ownership::Populated;
    // 13-8 (version 2): how the item was placed. `ao` = its offset from the pile's anchor (a folder
    // pile member: where it was put minus the anchor, so a member clamped at 0 still inverts; else 0),
    // `sy` = the snap the anchor was placed by. Without them (has_anchor false) the item's own
    // position and snap are read.
    bool        has_anchor = false;
    double      ao = 0.0;
    double      sy = 0.0;
    // Story 13-16 (B7b): the mark of the RAV track it was placed on ("" = a track RAV did not make,
    // such as the source's own). An item no longer on that track was moved there by the user.
    std::string tk;
    int         version = 2;      // a higher version is read best-effort and kept on write
    std::vector<std::string> kept;  // unknown fields, written back after the known ones
    std::string pt;                 // 13-23: the part (value uid) it plays ("" = the whole variation)
    // 13-62i (D, P2): the library dB it was placed at (`g`, the request's gain_db + its piece's db) and its piece
    // index (`pi`, 0 without pieces). An older tag has neither (has_g false, pi -1): its gain is unknown.
    bool        has_g = false;
    double      g = 0.0;
    int         pi = -1;
    // 13-35 (appended): what the Library looked like when RAV placed it (`lib`: one print per node of its path, the
    // node first, its root last; sound_sync_plan.h NodePrint) and the variation it played (`va`), and what RAV wrote on
    // the item (`wr`). Behind = a node whose print now differs; a hand edit = the item no longer holds `wr`. An older tag
    // has neither (empty lib, has_wr false): never counted nor synced until a Populate or a Sync stamps it.
    struct NodePrint {
        std::string node;
        double      vol = 0.0;   // the node's volume_db
        double      off = 0.0;   // its offset_ms in its Blend parent
        uint32_t    fades = 0, sync = 0, zones = 0, level = 0;  // hashes of its user settings (a Sound's: of its variation)
        bool        on = true;   // a Sound: the variation it played is on
        // 13-35b: a hash of the node's structure as it shaped the placed sound (a Switch's case for the path child, a
        // Random's children, a Blend's layers; 0 = a Sound, or an older tag: unknown). Not in operator==, which stays the
        // settings verdict (behind); a differing st makes the sound reshaped (sound_sync_plan.h ReshapedNodes).
        uint32_t    st = 0;
        uint32_t    curve = 0;  // a hash of its volume curve (0 = none)
        bool operator==(const NodePrint& o) const
        {
            return node == o.node && vol == o.vol && off == o.off && fades == o.fades && sync == o.sync && zones == o.zones &&
                   level == o.level && on == o.on && curve == o.curve;
        }
        bool operator!=(const NodePrint& o) const { return !(*this == o); }
    };
    struct Written {
        double vol = 1.0;                         // D_VOL
        double fade_in = 0.0, fade_out = 0.0;     // D_FADEINLEN / D_FADEOUTLEN
        int    in_shape = 0, out_shape = 0;       // C_FADEINSHAPE / C_FADEOUTSHAPE
        double in_dir = 0.0, out_dir = 0.0;       // D_FADEINDIR / D_FADEOUTDIR
        double length = 0.0;                      // D_LENGTH
        bool     has_env = false;                 // false: an older tag, unknown
        uint32_t env = 0;                         // its take volume envelope (EnvelopeHash; 0 = none)
    };
    std::vector<NodePrint> lib;
    int                    va = -1;
    bool                   has_wr = false;
    Written                wr;
    bool                   span = false;  // made to last from its event's Start to its Stop
};

// ---- Shared working types --------------------------------------------------------------------

// A slice of a source (take markers / .rpp markers; 13-3).
struct Slice {
    double      start = 0.0;
    double      length = 0.0;
    std::string name;
};

// Peaks of a source (13-7b reads them). `max_abs` is the max |sample| over every channel: what
// detection reads (SplitOnSilence, FramePeakDb, NormalizeFrames). 13-14: the waveform's lanes,
// one for a mono source; 13-71: one per channel for a source of 2 channels or more (up to
// kPeakMaxLanes; a channel past them goes to lane c % kPeakMaxLanes). A mono source keeps `lanes`
// empty: its one lane is `max_abs`, so its memory is unchanged. Read them with PeakChannels / PeakLane.
constexpr int kPeakMaxLanes = 8;

// A stretch of a file's samples (PeakData::samples): max |sample| over every channel per frame, frame k at
// t0 + k / sr (source seconds).
struct SampleMags {
    double             t0 = 0.0;
    double             sr = 0.0;
    std::vector<float> mag;
};

struct PeakData {
    double             rate = 0.0;  // peaks per second
    std::vector<float> max_abs;
    int                channels = 1;            // lanes: 1 (mono) or the source's channels (2..kPeakMaxLanes)
    std::vector<float> lanes[kPeakMaxLanes];    // channels >= 2: max |sample| of each lane; else empty
    FileVersion        file;                    // 13-54 review: the file's date + size they were read from (0 = unknown)
    // Fix (Antho 2026-10-19, snap offset a few ms early): the file's own samples over [t0, t1) source seconds,
    // for what must land on a sample (AutoSync's Attack / Peak): the bins above are 1 ms (a short file) to
    // ~2.6 ms (REAPER's peak file) wide and a bin's time is its start, so a snap measured on them sat up to a
    // few ms before the transient the sample-accurate waveform shows. Empty (no reader: the host tests' plain
    // peaks, ReadPeaks' resampled ones) = the bins alone. Set by RequestPeaks (sound_peaks.cpp).
    std::function<std::shared_ptr<const SampleMags>(double t0, double t1)> samples;
};

// ---- Peak lanes (13-14): pure helpers shared by the peak readers and the waveform drawers ----

// The lanes to draw: `channels` when the per-lane series are there, else 1 (a mono source, or peaks
// read without lanes).
inline int PeakChannels(const PeakData& p)
{
    if (p.channels < 2 || p.channels > kPeakMaxLanes) return 1;
    for (int l = 0; l < p.channels; ++l)
        if (p.lanes[l].size() != p.max_abs.size()) return 1;
    return p.channels;
}

// The series of lane `ch` (max |sample| per bin; the lane spans -v..+v). Mono, or a lane out of
// range: `max_abs`.
inline const std::vector<float>& PeakLane(const PeakData& p, int ch)
{
    return ch >= 0 && ch < PeakChannels(p) && PeakChannels(p) >= 2 ? p.lanes[ch] : p.max_abs;
}

// The max of lane `ch` over bins [i0, i1) (clamped; 0 when empty): the lane is drawn from -max to
// +max.
inline float PeakLaneMax(const PeakData& p, int ch, size_t i0, size_t i1)
{
    const std::vector<float>& v = PeakLane(p, ch);
    float                     m = 0.0f;
    for (size_t i = i0; i < i1 && i < v.size(); ++i) m = v[i] > m ? v[i] : m;
    return m;
}

// Sizes `p` for `bins` bins of a source of `source_channels` channels (all bins 0): one lane per
// channel (at most kPeakMaxLanes) only when it has 2 channels or more. `rate` is left to the caller.
inline void PeakInit(PeakData* p, int source_channels, size_t bins)
{
    p->max_abs.assign(bins, 0.0f);
    p->channels = source_channels >= 2 ? (source_channels < kPeakMaxLanes ? source_channels : kPeakMaxLanes) : 1;
    for (int l = 0; l < kPeakMaxLanes; ++l) {
        if (p->channels >= 2 && l < p->channels) p->lanes[l].assign(bins, 0.0f);
        else std::vector<float>().swap(p->lanes[l]);
    }
}

// Folds one sample frame (`nch` interleaved values; |v| is taken) into bin `bin`: `max_abs` gets the
// max over all channels, lane c % channels the max of its channels. A bin out of range is ignored.
template <typename Sample>
inline void PeakAddFrame(PeakData* p, size_t bin, const Sample* frame, int nch)
{
    if (bin >= p->max_abs.size()) return;
    const int nl = p->channels >= 2 && p->channels <= kPeakMaxLanes ? p->channels : 1;
    float     m = 0.0f, lane[kPeakMaxLanes] = {};
    for (int c = 0; c < nch; ++c) {
        const Sample s = frame[c];
        const float  a = static_cast<float>(s < 0 ? -s : s);
        m = m < a ? a : m;  // as std::max(m, a): a NaN sample is skipped
        float& l = lane[c % nl];
        l = l < a ? a : l;
    }
    p->max_abs[bin] = p->max_abs[bin] < m ? m : p->max_abs[bin];
    if (nl >= 2)
        for (int l = 0; l < nl; ++l)
            if (bin < p->lanes[l].size()) p->lanes[l][bin] = p->lanes[l][bin] < lane[l] ? lane[l] : p->lanes[l][bin];
}

// Info (13-11): not counted. NoSound (13-21): an event left with nothing by a library gap.
enum class ReportKind { Missing, Replaced, Detached, Blocked, Info, NoSound };

struct ReportLine {
    ReportKind  kind = ReportKind::Missing;
    std::string text;
    std::string node;
    std::string item_guid;
    double      t = 0.0;
};

struct SoundReport {
    std::vector<ReportLine> lines;
};

}  // namespace rav
