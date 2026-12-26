// SPDX-License-Identifier: MIT
//
// Switch resolution (13-4): what an event plays through its library's tree.
// Epic 13 (D20). Created by 13-2 with declared interfaces and neutral stub bodies; story 13-4
// owns this file: it fills the stubs and may ADD declarations. Shared types: sound_model.h.

#pragma once

#include <functional>
#include <string>
#include <vector>

#include "sound_model.h"

namespace rav {

// The Switch values set at each level (the event's win over the rule's, over the item's).
struct ValueLayers {
    std::vector<ValueSet> item;
    std::vector<ValueSet> rule;
    std::vector<ValueSet> event;
    double                intensity = -1.0;  // the event's Intensity (0..100, intensity.h); < 0 = none: nothing follows it
    bool                  has_stop = false;  // a Start whose Stop is known: its "Start to Stop" layers last until it
    bool                  at_stop = false;   // the Stop itself: those layers are silent
    std::string           role;  // 13-23 (D1): the event's side-free role key ("" = none: the whole variation)
};

// What resolution asks its caller (so it calls no other module): the child index a Random node
// plays (-1 = none), the variation a Sound plays (-1 = none), whether a Sound's media is missing.
struct ResolveHooks {
    // Random: an index into ChildrenOf(lib, node.uid) (line order); null hook = 0; -1 or out of
    // range = that branch plays nothing (not blocked).
    std::function<int(const SoundNode&)>  random_child;
    std::function<int(const SoundNode&)>  variation;
    std::function<bool(const SoundNode&)> is_missing;
    // 13-23 (D3): the variation a Sound plays for a part (a value uid; "" = the whole variation); used
    // instead of `variation` when set (a variation whose part is empty or excluded cannot play it).
    std::function<int(const SoundNode&, const std::string& part_value)> part_variation;
    // 13-68 (Antho 2026-10-18): how many full rounds of its variations a Sound has drawn (for that part) before
    // its current pick (a Blend shifts its other layers by it: LinkedVariation). Null = 0.
    std::function<int(const SoundNode&, const std::string& part_value)> rounds;
    // 13-68 v3: the variations a Sound draws from for a part (on, with something of the part, on the event's side:
    // 13-73), in order. A Blend's linked layer pairs by rank in it (the lead's rank in its pool -> the same rank, shifted,
    // in the layer's), so a switched-off variation or an empty part never plays. Null = every frame.
    std::function<std::vector<int>(const SoundNode&, const std::string& part_value)> pool;
    // 13-68 v3: a Blend's linked layer links to `linked`: returns what it plays and records it (the
    // caller's draw made `linked`; a hand-picked draw is kept: returns it). Null = `linked`.
    // 13-68 v3: `lead` = the Blend's first Sound layer (a lead that kept its stored pick keeps the layer's too).
    std::function<int(const SoundNode&, const std::string& part_value, int linked, const SoundNode& lead)> link;
};

struct ResolvedSound {
    std::string node;             // the Sound node
    double      offset_ms = 0.0;  // Blend offsets summed down the path
    double      gain_db = 0.0;    // volumes summed down the path (and their Intensity curves, `span` aside)
    bool        span = false;     // it lasts until the event's Stop: its curves become an envelope (PathLevelDb)
    int         variation = -1;
    bool        missing = false;
    std::string part_value;       // 13-23 (D3): the part it plays (value uid, "" = the whole variation)
};

struct Resolution {
    std::vector<ResolvedSound> sounds;
    std::vector<std::string>   path;  // node uids walked, depth-first
    std::string                path_text;  // e.g. "Material Wood → Concrete (default) › Blend ×2"
    bool                       blocked = false;
    std::string                reason;
    // 13-21: no sound at all because a branch ended on a library gap (a Switch value without
    // sound, an empty Random / Blend): e.g. "Steps › Material Concrete (default) has no sound".
    // Empty when a sound resolved or nothing played for another reason.
    std::string                gap;
    std::string                gap_node;  // the node of that gap
    // 13-62i (D, P1): notes for the Populate report, in walk order, each once: a Blend without layer roles
    // reached on an event with a role plays every layer (RolelessBlendNote).
    std::vector<std::string>   notes;
};
// 13-62i (D, P1): "Blend <name> has no layer roles: every layer plays on every event" (role-free: said once per Blend
// per Populate, whatever events reach it).
std::string RolelessBlendNote(const std::string& blend_name);

// Where a value came from (EffectiveValue's `from`).
enum class ValueFrom { Default, Item, Rule, Event };
// A Switch whose group follows Intensity plays, when no layer sets it, the value of the event's Intensity (its own default
// only when that value has no sound).

// 13-23 (D3): each Sound reached gets its part (ResolvedSound::part_value): when the Sound is divided,
// the value its role map (its own, else its divide group's) gives `layers.role`; else "" (the whole
// variation). Takes mode and a value outside the Sound's divide values read as "".
// 13-31: a Blend where some child has layer_roles plays, on an event with a role, only the children
// holding that role, offset 0 unless layer_keep_offset; none holding it = nothing, with a gap
// ("<Blend>: no layer plays on <role>"). A combined event, or a Blend with no role on any child,
// plays every child with its offset.
Resolution ResolveEvent(const SoundStore& store, const SoundLibrary& lib, const ValueLayers& layers,
                        const ResolveHooks& hooks);
// 13-68 v2: the variation a Blend's other Sound child plays (every Blend since Antho 2026-10-18): the first
// child's pick `lead` modulo its own variation `count` (1 variation: 0); `own` (its own pick) when the first
// drew none (-1) or it has no variation. Antho 2026-10-18: once the first child has drawn all its variations
// (`round` full rounds), the `layer`-th other child (1 = the second) shifts by round x layer, so the layers
// mix: round 0 = 1-1 / 2-2 / 3-3, round 1 = 1-2 / 2-3 / 3-1, round 2 = 1-3 / 2-1 / 3-2.
int LinkedVariation(int lead, int count, int own, int round = 0, int layer = 1);
// The value a Switch node plays for these layers ("" = none); `from` (optional) says which layer.
// Layers: item < rule < event; a ValueSet with an empty value_uid is unset. When no layer sets it,
// returns sw.default_value (may be "") with `from` = Default. What a Switch then plays (and what a
// UI shows as its effective value) is DefaultValue(store, sw), not this "".
std::string EffectiveValue(const SoundNode& sw, const ValueLayers& layers, ValueFrom* from);
// A Switch's default value (13-18 D1): the node's own default_value (when still a value of the
// group), else the group's default_value (same), else the group's first value, else (group not
// found) the node's own, else the first case's value; "" when none.
std::string DefaultValue(const SoundStore& store, const SoundNode& sw);
// 13-18: whether `value_uid` is one of the group's values ("" = no).
bool GroupHasValue(const SwitchGroup& g, const std::string& value_uid);
// 13-18: what a Switch with no default of its own plays: the group's default_value (when still a
// value), else its first value; "" when it has none.
std::string GroupDefaultValue(const SwitchGroup& g);

// 13-31: whether a Blend has a child with a role (SoundNode::layer_roles): only then does it filter by role.
bool BlendUsesRoles(const SoundLibrary& lib, const SoundNode& blend);
// 13-31: whether a Blend's child plays on an event with `role` ("" = combined: always), given whether the
// Blend uses roles (BlendUsesRoles; false: always).
bool LayerPlays(const SoundNode& blend_child, const std::string& role, bool blend_has_roles);

// 13-21: a gap that warns, not blocks: the node and why ("Mat: default Concrete has no sound").
struct LibraryGap {
    std::string node;
    std::string reason;
};
struct LibraryCheck {
    bool                     blocked = false;
    std::string              reason;   // the first blocking reason
    std::vector<std::string> nodes;    // the nodes that block it
    std::vector<LibraryGap>  warnings; // 13-21: every gap, in tree order (the library stays usable)
};
// Blocked (W1): no root, a cycle, a Switch whose group is missing or has no value (the 2-argument
// form only). Warnings (13-21 W2, not blocking): a Switch whose default value has no sound, an
// empty Random / Blend; an event that lands on one places nothing. The 1-argument form checks
// against an empty store (default "" = the first case).
LibraryCheck CheckLibrary(const SoundStore& store, const SoundLibrary& lib);
LibraryCheck CheckLibrary(const SoundLibrary& lib);
// Changes a container's type, keeping its children (to a Switch: by name, the rest Unassigned).
bool ConvertNodeType(SoundLibrary& lib, const std::string& uid, SoundNodeType type, const std::string& group_uid,
                     const SoundStore& store);
// A name as Switch matching compares it (ASCII case, '_', '-' and spaces ignored; accented
// letters keep their case, so "Été" and "été" do not match).
std::string SwitchNameKey(const std::string& s);

}  // namespace rav
