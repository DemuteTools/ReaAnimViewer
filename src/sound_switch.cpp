// SPDX-License-Identifier: MIT
//
// See sound_switch.h. Story 13-4: pure functions over sound_model.h; Random picks, variations and
// missing media come only from ResolveHooks. Every walk keeps the ancestors it is inside, so a
// malformed store (a cycle) never loops.

#include "sound_switch.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "level_curve.h"
#include "sound_entries.h"  // 13-23: PartIndex, PartOfRole
#include "sound_record.h"

namespace rav {

namespace {

const char* const kSep = " \xE2\x80\xBA ";    // " › "
const char* const kArrow = " \xE2\x86\x92 ";  // " → "
const char* const kTimes = "\xC3\x97";        // "×"

bool Contains(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

// The child a Switch case plays for `value`, nullptr when it has no content (D2, D3).
const SoundNode* CaseChild(const SoundLibrary& lib, const SoundNode& sw, const std::string& value)
{
    if (value.empty()) return nullptr;
    for (const SwitchCase& c : sw.cases) {
        if (c.value_uid != value) continue;
        if (c.child_uid.empty() || Contains(sw.unassigned, c.child_uid)) return nullptr;
        const SoundNode* n = FindNode(lib, c.child_uid);
        if (!n || n->parent != sw.uid || n->uid == sw.uid) return nullptr;
        return n;
    }
    return nullptr;
}

// A value's name for the path text; a uid no longer in the group (a deleted value still set on a
// layer) reads "(deleted value)", never the raw uid.
std::string ValueName(const SwitchGroup* g, const std::string& value)
{
    if (g)
        for (const SwitchValue& v : g->values)
            if (v.uid == value) return v.name;
    return "(deleted value)";
}

// A node's name in a gap's reason; an unnamed one reads as its Switch Group (a Switch) or its type,
// never its uid.
std::string NodeLabel(const SoundStore* store, const SoundNode& n)
{
    if (!n.name.empty()) return n.name;
    switch (n.type) {
    case SoundNodeType::Switch:
        if (const SwitchGroup* g = store ? FindGroup(*store, n.group_uid) : nullptr)
            if (!g->name.empty()) return g->name;
        return "Switch";
    case SoundNodeType::Random: return "Random";
    case SoundNodeType::Blend: return "Blend";
    case SoundNodeType::Sound: return "Sound";
    }
    return "Node";
}

// 13-31: how a role key reads in a gap ('_' as spaces, as RoleKeyLabel; no other module called).
std::string RoleText(const std::string& key)
{
    std::string s = key;
    for (char& c : s)
        if (c == '_') c = ' ';
    return s;
}

// 13-31 (a): whether a played Blend layer keeps its offset_ms.
bool LayerOffsetApplies(const SoundNode& c, const std::string& role, bool blend_has_roles)
{
    return !c.layer_span && (role.empty() || !blend_has_roles || c.layer_keep_offset);
}

std::string GroupLabel(const SwitchGroup* g, const SoundNode& sw)
{
    return g ? GroupDisplayName(*g) : sw.name;  // 13-68 v3: "RAV - <name>"
}

struct Walker {
    const SoundStore&   store;
    const SoundLibrary& lib;
    const ValueLayers&  layers;
    const ResolveHooks& hooks;
    Resolution&         res;
    std::set<std::string> stack;
    bool                text_open = true;  // the path text still follows this branch

    // 13-21: the first library gap walked (kept only when nothing resolved).
    void Gap(const SoundNode& n, const std::string& why)
    {
        if (!res.gap.empty()) return;
        res.gap = (lib.name.empty() ? std::string() : lib.name + kSep) + why;
        res.gap_node = n.uid;
    }

    void Seg(const std::string& s)
    {
        if (!text_open) return;
        if (!res.path_text.empty()) res.path_text += kSep;
        res.path_text += s;
    }

    // 13-23 (D3): the part a Sound plays for this event: the part its role map gives the event's role;
    // "" (the whole variation) when combined, or for a value that is not one of its divide values (13-62i: Takes mode
    // too, its takes are zones of its parts). 13-31 (d): a Blend layer reached composes with this (the Blend picks,
    // the Sound divides).
    std::string PartFor(const SoundNode& n) const
    {
        if (!IsDivided(n.sound)) return std::string();
        return PartOfRole(store, n.sound, layers.role);
    }

    // 13-68 v3: the variations a Sound draws from for a part (ResolveHooks::pool; null hook: every frame).
    std::vector<int> PoolOf(const SoundNode& n, const std::string& part) const
    {
        if (hooks.pool) return hooks.pool(n, part);
        std::vector<int> all;
        for (size_t i = 0; i < n.sound.frames.size(); ++i) all.push_back(static_cast<int>(i));
        return all;
    }

    // `level` = the Intensity curves so far; `span` = under a layer that lasts from Start to Stop.
    void Walk(const SoundNode& n, double gain, double level, double offset, bool span)
    {
        if (stack.count(n.uid)) return;
        stack.insert(n.uid);
        res.path.push_back(n.uid);
        if (layers.intensity >= 0.0) level += LevelDb(n.level_curve, layers.intensity);
        gain += n.volume_db;  // 13-31: a Blend layer's offset is added by the Blend case (its rule)

        switch (n.type) {
        case SoundNodeType::Sound: {
            ResolvedSound rs;
            rs.node = n.uid;
            rs.offset_ms = offset;
            rs.gain_db = span ? gain : gain + level;
            rs.span = span;
            rs.part_value = PartFor(n);
            if (hooks.is_missing && hooks.is_missing(n)) {
                rs.missing = true;
                rs.variation = -1;
            } else {
                if (hooks.part_variation) rs.variation = hooks.part_variation(n, rs.part_value);
                else rs.variation = hooks.variation ? hooks.variation(n) : -1;
            }
            // 13-62h / 13-62i: every Sound carries its gains in its zones (each piece its own, PieceApply::db): the
            // nodes' volumes alone here.
            res.sounds.push_back(rs);
            break;
        }
        case SoundNodeType::Random: {
            std::vector<const SoundNode*> kids = ChildrenOf(lib, n.uid);
            int idx = hooks.random_child ? hooks.random_child(n) : 0;
            if (kids.empty()) Gap(n, NodeLabel(&store, n) + ": empty Random");
            if (idx < 0 || idx >= (int)kids.size()) {
                Seg("Random");
                text_open = false;
                break;
            }
            const SoundNode* c = kids[(size_t)idx];
            Seg("Random " + c->name);
            if (c->type == SoundNodeType::Sound) text_open = false;
            Walk(*c, gain, level, offset, span);
            break;
        }
        case SoundNodeType::Blend: {
            // 13-31: on an event with a role, a Blend where some child has a role plays only the children
            // holding it, their offsets dropped unless kept (Q1: a Blend without roles plays every child).
            std::vector<const SoundNode*> kids = ChildrenOf(lib, n.uid);
            const bool uses_roles = BlendUsesRoles(lib, n);
            std::vector<const SoundNode*> play;
            const bool stops = layers.at_stop && std::any_of(kids.begin(), kids.end(), [](const SoundNode* c) { return c->layer_span; });
            for (const SoundNode* c : kids)
                if (!(c->layer_span && layers.at_stop) && LayerPlays(*c, layers.role, uses_roles)) play.push_back(c);
            if (kids.empty()) Gap(n, NodeLabel(&store, n) + ": empty Blend");
            else if (play.empty() && !stops)  // Q2: a role no layer holds
                Gap(n, NodeLabel(&store, n) + ": no layer plays on " + RoleText(layers.role));
            // 13-62i (D, P1): a role event on a Blend of several layers none of which has a role: all play, said.
            if (!layers.role.empty() && !uses_roles && kids.size() > 1) {
                const std::string note = RolelessBlendNote(NodeLabel(&store, n));
                if (!Contains(res.notes, note)) res.notes.push_back(note);
            }
            Seg(std::string("Blend ") + kTimes + std::to_string(play.size()));
            text_open = false;
            // 13-68 v2, every Blend since Antho 2026-10-18 ("a global rule"): its Sound layers play the first one's
            // variation number, then mix once its variations are used up (LinkedVariation).
            int lead = -1, lead_rank = -1;  // the first Sound child's pick (13-73 review: and its rank on its side)
            const SoundNode* lead_node = nullptr;  // 13-68 v3: that child, for ResolveHooks::link
            int round = 0, layer = 0;  // its full rounds drawn before (Antho 2026-10-18), the other child's rank
            for (const SoundNode* c : play) {
                const size_t before = res.sounds.size();
                Walk(*c, gain, level, offset + (LayerOffsetApplies(*c, layers.role, uses_roles) ? c->offset_ms : 0.0),
                     span || (c->layer_span && layers.has_stop));
                if (c->type != SoundNodeType::Sound || res.sounds.size() != before + 1) continue;
                ResolvedSound& rs = res.sounds.back();
                if (rs.missing) continue;
                // 13-68 v3: one path, by rank in each layer's pool (its on variations of its part, on the event's side).
                const std::vector<int> pool = PoolOf(*c, rs.part_value);
                if (lead < 0) {
                    lead = rs.variation;
                    lead_node = c;  // 13-68 v3
                    round = hooks.rounds ? hooks.rounds(*c, rs.part_value) : 0;
                    const auto it = std::find(pool.begin(), pool.end(), lead);
                    lead_rank = it != pool.end() ? static_cast<int>(it - pool.begin()) : hooks.pool ? -1 : lead;  // no hook: its number
                } else {
                    ++layer;
                    if (lead_rank < 0 || pool.empty()) continue;  // no lead in its pool, or nothing to play: its own draw
                    const int linked =
                        pool[static_cast<size_t>(LinkedVariation(lead_rank, static_cast<int>(pool.size()), 0, round, layer))];
                    rs.variation = hooks.link ? hooks.link(*c, rs.part_value, linked, *lead_node) : linked;  // 13-68 v3: lead
                }
            }
            break;
        }
        case SoundNodeType::Switch: {
            const SwitchGroup* g = FindGroup(store, n.group_uid);
            ValueFrom from = ValueFrom::Default;
            std::string v = EffectiveValue(n, layers, &from);
            std::string def = DefaultValue(store, n);
            const SoundNode* c = nullptr;
            std::string label = GroupLabel(g, n) + " ";
            const std::string iv = from == ValueFrom::Default && g && g->by_intensity && layers.intensity >= 0.0
                                       ? IntensityValue(*g, layers.intensity)
                                       : std::string();
            if (!iv.empty()) {
                label += ValueName(g, iv) + " (Intensity " + std::to_string(std::lround(layers.intensity)) + ")";
                if (!(c = CaseChild(lib, n, iv))) {
                    c = CaseChild(lib, n, def);
                    label += kArrow + ValueName(g, def) + " (default)";
                }
            } else if (from == ValueFrom::Default) {
                c = CaseChild(lib, n, def);
                label += ValueName(g, def) + " (default)";
            } else if ((c = CaseChild(lib, n, v))) {
                label += ValueName(g, v);
            } else {
                c = CaseChild(lib, n, def);
                label += ValueName(g, v) + kArrow + ValueName(g, def) + " (default)";
            }
            Seg(label);
            if (c) {
                if (c->type == SoundNodeType::Sound) {
                    Seg(c->name);
                    text_open = false;
                }
                Walk(*c, gain, level, offset, span);
            } else {
                if (!(g && g->rav_owned)) Gap(n, label + " has no sound");  // 13-68 v3: a RAV layers Switch's default adds nothing
                text_open = false;
            }
            break;
        }
        }
        stack.erase(n.uid);
    }
};

struct Checker {
    const SoundStore*   store;  // nullptr = the 1-argument form (no group checks)
    const SoundLibrary& lib;
    LibraryCheck&       out;
    std::set<std::string> stack;

    void Block(const SoundNode& n, const std::string& why)
    {
        if (!out.blocked) out.reason = why.empty() ? n.name : n.name + ": " + why;
        out.blocked = true;
        if (!Contains(out.nodes, n.uid)) out.nodes.push_back(n.uid);
    }

    // 13-21: a gap that warns (the library stays usable).
    void Warn(const SoundNode& n, const std::string& why)
    {
        out.warnings.push_back({n.uid, NodeLabel(store, n) + ": " + why});
    }

    void Walk(const SoundNode& n)
    {
        if (stack.count(n.uid)) {
            if (!out.blocked) out.reason = n.name + ": cycle";
            out.blocked = true;
            if (!Contains(out.nodes, n.uid)) out.nodes.push_back(n.uid);
            return;
        }
        stack.insert(n.uid);
        switch (n.type) {
        case SoundNodeType::Sound:
            break;
        case SoundNodeType::Random:
        case SoundNodeType::Blend: {
            std::vector<const SoundNode*> kids = ChildrenOf(lib, n.uid);
            if (kids.empty()) Warn(n, n.type == SoundNodeType::Random ? "empty Random" : "empty Blend");
            for (const SoundNode* c : kids) Walk(*c);
            break;
        }
        case SoundNodeType::Switch: {
            static const SoundStore kEmpty;
            const SoundStore& st = store ? *store : kEmpty;
            const SwitchGroup* g = store ? FindGroup(st, n.group_uid) : nullptr;
            bool               group_ok = true;
            if (store) {
                if (!g) Block(n, "Switch Group not found");
                else if (g->values.empty()) Block(n, "Switch Group has no value");
                group_ok = g && !g->values.empty();
            }
            const std::string def = DefaultValue(st, n);
            if (group_ok && !(g && g->rav_owned) && !CaseChild(lib, n, def))  // 13-68 v3: a RAV layers Switch's default adds nothing
                Warn(n, g ? "default " + ValueName(g, def) + " has no sound" : std::string("default value has no sound"));
            std::set<std::string> seen;
            for (const SwitchCase& c : n.cases) {
                const SoundNode* k = CaseChild(lib, n, c.value_uid);
                if (k && seen.insert(k->uid).second) Walk(*k);
            }
            break;
        }
        }
        stack.erase(n.uid);
    }
};

// Both CheckLibrary forms; store nullptr skips the Switch Group checks.
LibraryCheck Check(const SoundStore* store, const SoundLibrary& lib)
{
    LibraryCheck out;
    const SoundNode* root = lib.root.empty() ? nullptr : FindNode(lib, lib.root);
    if (!root) {
        out.blocked = true;
        out.reason = "no root";
        return out;
    }
    Checker c{store, lib, out, {}};
    c.Walk(*root);
    return out;
}

}  // namespace

std::string EffectiveValue(const SoundNode& sw, const ValueLayers& layers, ValueFrom* from)
{
    auto find = [&](const std::vector<ValueSet>& vs) -> const ValueSet* {
        for (const ValueSet& v : vs)
            if (v.group_uid == sw.group_uid && !v.value_uid.empty()) return &v;
        return nullptr;
    };
    if (const ValueSet* v = find(layers.event)) {
        if (from) *from = ValueFrom::Event;
        return v->value_uid;
    }
    if (const ValueSet* v = find(layers.rule)) {
        if (from) *from = ValueFrom::Rule;
        return v->value_uid;
    }
    if (const ValueSet* v = find(layers.item)) {
        if (from) *from = ValueFrom::Item;
        return v->value_uid;
    }
    if (from) *from = ValueFrom::Default;
    return sw.default_value;
}

bool GroupHasValue(const SwitchGroup& g, const std::string& value_uid)
{
    if (value_uid.empty()) return false;
    for (const SwitchValue& x : g.values)
        if (x.uid == value_uid) return true;
    return false;
}

std::string GroupDefaultValue(const SwitchGroup& g)
{
    if (GroupHasValue(g, g.default_value)) return g.default_value;
    return g.values.empty() ? std::string() : g.values.front().uid;
}

std::string DefaultValue(const SoundStore& store, const SoundNode& sw)
{
    const SwitchGroup* g = FindGroup(store, sw.group_uid);
    if (!g) {
        if (!sw.default_value.empty()) return sw.default_value;
        return sw.cases.empty() ? std::string() : sw.cases.front().value_uid;
    }
    if (GroupHasValue(*g, sw.default_value)) return sw.default_value;  // the node's own (13-18: an override)
    return GroupDefaultValue(*g);
}

LibraryCheck CheckLibrary(const SoundStore& store, const SoundLibrary& lib)
{
    return Check(&store, lib);
}

LibraryCheck CheckLibrary(const SoundLibrary& lib)
{
    return Check(nullptr, lib);
}

int LinkedVariation(int lead, int count, int own, int round, int layer)
{
    if (lead < 0 || count <= 0) return own;
    if (count == 1) return 0;
    const long long shift = static_cast<long long>(std::max(round, 0)) * std::max(layer, 0);
    return static_cast<int>((lead + shift) % count);
}

Resolution ResolveEvent(const SoundStore& store, const SoundLibrary& lib, const ValueLayers& layers,
                        const ResolveHooks& hooks)
{
    Resolution res;
    LibraryCheck chk = CheckLibrary(store, lib);
    if (chk.blocked) {
        res.blocked = true;
        res.reason = chk.reason;
        return res;
    }
    const SoundNode* root = FindNode(lib, lib.root);
    Walker w{store, lib, layers, hooks, res, {}, true};
    if (root->type == SoundNodeType::Sound) {
        w.Seg(root->name);
        w.text_open = false;
    }
    w.Walk(*root, 0.0, 0.0, 0.0, false);
    if (!res.sounds.empty()) {  // 13-21: a gap matters only when it left the event with nothing
        res.gap.clear();
        res.gap_node.clear();
    }
    return res;
}

bool ConvertNodeType(SoundLibrary& lib, const std::string& uid, SoundNodeType type, const std::string& group_uid,
                     const SoundStore& store)
{
    if (type == SoundNodeType::Sound) return false;
    SoundNode* n = FindNode(lib, uid);
    if (!n || n->type == SoundNodeType::Sound) return false;

    if (type != SoundNodeType::Switch) {
        if (n->type == type) return false;
        if (n->type == SoundNodeType::Switch) {
            n->group_uid.clear();
            n->cases.clear();
            n->default_value.clear();
            n->preview_value.clear();
            n->unassigned.clear();
        }
        n->type = type;
        return true;
    }

    const SwitchGroup* g = FindGroup(store, group_uid);
    if (!g) return false;
    if (n->type == SoundNodeType::Switch && n->group_uid == group_uid) return false;

    if (n->type != SoundNodeType::Switch) {
        std::vector<const SoundNode*> kids = ChildrenOf(lib, uid);
        std::vector<std::string> kid_uids, kid_names;
        for (const SoundNode* k : kids) {
            kid_uids.push_back(k->uid);
            kid_names.push_back(k->name);
        }
        n->cases.clear();
        n->unassigned.clear();
        std::vector<bool> taken(g->values.size(), false);
        for (size_t i = 0; i < kid_uids.size(); ++i) {
            std::string key = SwitchNameKey(kid_names[i]);
            bool placed = false;
            for (size_t j = 0; j < g->values.size(); ++j) {
                if (taken[j] || SwitchNameKey(g->values[j].name) != key) continue;
                taken[j] = true;
                SwitchCase c;
                c.value_uid = g->values[j].uid;
                c.child_uid = kid_uids[i];
                n->cases.push_back(c);
                placed = true;
                break;
            }
            if (!placed) n->unassigned.push_back(kid_uids[i]);
        }
        // Decision 2026-10-12: the default is the first group value (in group order) that
        // received a child, else none. 13-18: none either when the group's effective default
        // received one (the node follows the group's default).
        n->default_value.clear();
        const std::string gdef = GroupDefaultValue(*g);
        bool group_def_taken = false;
        for (size_t j = 0; j < g->values.size(); ++j)
            if (taken[j] && g->values[j].uid == gdef) group_def_taken = true;
        for (size_t j = 0; j < g->values.size() && !group_def_taken; ++j) {
            if (!taken[j]) continue;
            n->default_value = g->values[j].uid;
            break;
        }
        n->preview_value.clear();
        n->group_uid = group_uid;
        n->type = SoundNodeType::Switch;
        return true;
    }

    // Switch -> Switch on another group: map by value name.
    const SwitchGroup* old_g = FindGroup(store, n->group_uid);
    auto map_value = [&](const std::string& old_uid) -> std::string {
        if (!old_g) return std::string();
        for (const SwitchValue& ov : old_g->values) {
            if (ov.uid != old_uid) continue;
            std::string key = SwitchNameKey(ov.name);
            for (const SwitchValue& v : g->values)
                if (SwitchNameKey(v.name) == key) return v.uid;
            break;
        }
        return std::string();
    };
    std::vector<SwitchCase> cases;
    std::vector<std::string> unassigned = n->unassigned;
    std::vector<std::string> dropped;  // children of unmatched cases
    for (const SwitchCase& c : n->cases) {
        std::string nv = map_value(c.value_uid);
        bool dup = false;
        for (const SwitchCase& e : cases)
            if (e.value_uid == nv) dup = true;
        if (!nv.empty() && !dup) {
            SwitchCase m = c;
            m.value_uid = nv;
            cases.push_back(m);
        } else if (!c.child_uid.empty()) {
            dropped.push_back(c.child_uid);
        }
    }
    // A dropped child joins Unassigned unless another case still plays it.
    for (const std::string& k : dropped) {
        bool still_cased = false;
        for (const SwitchCase& e : cases)
            if (e.child_uid == k) still_cased = true;
        if (!still_cased && !Contains(unassigned, k)) unassigned.push_back(k);
    }
    // The default maps by name, including an implicit one (the old group's first value).
    // 13-18: it followed the old group's default (no own default, or a stale one).
    const bool  followed = old_g ? !GroupHasValue(*old_g, n->default_value) : n->default_value.empty();
    std::string old_def = DefaultValue(store, *n);
    n->default_value = old_def.empty() ? std::string() : map_value(old_def);
    if (followed && !n->default_value.empty() && n->default_value == GroupDefaultValue(*g))
        n->default_value.clear();  // the same value by name: it keeps following (the new group's)
    n->preview_value = n->preview_value.empty() ? std::string() : map_value(n->preview_value);
    n->cases = cases;
    n->unassigned = unassigned;
    n->group_uid = group_uid;
    return true;
}

std::string RolelessBlendNote(const std::string& blend_name)
{
    return "Blend " + blend_name + " has no layer roles: every layer plays on every event";
}

bool BlendUsesRoles(const SoundLibrary& lib, const SoundNode& blend)
{
    if (blend.type != SoundNodeType::Blend) return false;
    for (const SoundNode* c : ChildrenOf(lib, blend.uid))
        if (!c->layer_roles.empty()) return true;
    return false;
}

bool LayerPlays(const SoundNode& blend_child, const std::string& role, bool blend_has_roles)
{
    return role.empty() || !blend_has_roles || blend_child.layer_span || Contains(blend_child.layer_roles, role);
}

std::string SwitchNameKey(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch == '_' || ch == '-' || ch == ' ') continue;
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        out.push_back(ch);
    }
    return out;
}

}  // namespace rav
