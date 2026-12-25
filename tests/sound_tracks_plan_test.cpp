// SPDX-License-Identifier: MIT
//
// Host tests of src/sound_tracks_plan.h (stories 13-13, 13-16, 13-17). Which track a sound goes on:
// sound_home_plan_test.cpp.

#include "sound_tracks_plan.h"

#include <cstdio>
#include <string>
#include <vector>

#include "ravlib.h"
#include "sound_record.h"

using namespace rav;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);             \
            ++g_fail;                                                            \
        }                                                                        \
    } while (0)

static SoundNode Node(const std::string& uid, const std::string& parent, SoundNodeType t)
{
    SoundNode n;
    n.uid = uid;
    n.parent = parent;
    n.type = t;
    n.name = uid;
    return n;
}

static SoundNode Switch(const std::string& uid, const std::string& parent, const std::string& group,
                        std::vector<SwitchCase> cases)
{
    SoundNode n = Node(uid, parent, SoundNodeType::Switch);
    n.group_uid = group;
    n.cases = std::move(cases);
    return n;
}

static SwitchGroup Group(const std::string& uid, const std::string& name,
                         std::vector<std::pair<std::string, std::string>> values)
{
    SwitchGroup g;
    g.uid = uid;
    g.name = name;
    for (const auto& v : values) g.values.push_back({v.first, v.second, {}});
    return g;
}

// Loco (Run, Walk) > Feet (Shoes, Bare) > Material (Concrete, Wood).
static SoundStore NestedStore()
{
    SoundStore s;
    s.groups.push_back(Group("gLoco", "LocomotionType", {{"vRun", "Run"}, {"vWalk", "Walk"}}));
    s.groups.push_back(Group("gFeet", "FeetType", {{"vShoes", "Shoes"}, {"vBare", "Bare"}}));
    s.groups.push_back(Group("gMat", "Material", {{"vConcrete", "Concrete"}, {"vWood", "Wood"}, {"vEmpty", ""}}));
    SoundLibrary lib;
    lib.uid = "lib";
    lib.name = "Feet";
    lib.root = "loco";
    lib.nodes.push_back(Switch("loco", "", "gLoco", {{"vRun", "feet", {}}}));
    lib.nodes.push_back(Switch("feet", "loco", "gFeet", {{"vShoes", "mat", {}}}));
    // Concrete has no case of its own: the default (Wood) plays; Wood's sound is named "Wood".
    lib.nodes.push_back(Switch("mat", "feet", "gMat",
                               {{"vConcrete", "conc", {}}, {"vWood", "wood", {}}, {"vEmpty", "empty", {}}}));
    lib.nodes.push_back(Node("conc", "mat", SoundNodeType::Sound));
    lib.nodes.push_back(Node("wood", "mat", SoundNodeType::Sound));
    lib.nodes.push_back(Node("empty", "mat", SoundNodeType::Sound));
    s.libraries.push_back(lib);
    return s;
}

static std::vector<std::string> Names(const std::vector<SwitchStep>& p)
{
    std::vector<std::string> out;
    for (const SwitchStep& s : p) out.push_back(s.value_name);
    return out;
}

static void TestSwitchPath()
{
    SoundStore          s = NestedStore();
    const SoundLibrary& lib = s.libraries.front();
    // 3 nested Switches.
    const std::vector<SwitchStep> p = SwitchPathOf(s, lib, "conc");
    CHECK((Names(p) == std::vector<std::string>{"Run", "Shoes", "Concrete"}));
    CHECK(p.size() == 3 && p[0].group_name == "LocomotionType" && p[2].group_uid == "gMat" && p[2].value_uid == "vConcrete");
    // Default fallback: the tree's value (the sound under Wood lands on Wood's track).
    CHECK((Names(SwitchPathOf(s, lib, "wood")) == std::vector<std::string>{"Run", "Shoes", "Wood"}));
    // A Switch node itself: its ancestors only.
    CHECK((Names(SwitchPathOf(s, lib, "mat")) == std::vector<std::string>{"Run", "Shoes"}));
    // An unknown node: empty.
    CHECK(SwitchPathOf(s, lib, "nope").empty());
}

static void TestRandomBlend()
{
    SoundStore s;
    s.groups.push_back(Group("gLoco", "Loco", {{"vRun", "Run"}}));
    s.groups.push_back(Group("gMat", "Mat", {{"vWood", "Wood"}}));
    SoundLibrary lib;
    lib.uid = "lib";
    lib.name = "L";
    // Random between Switches: Loco > Run > Random > Mat > Wood > Sound.
    lib.nodes.push_back(Switch("loco", "", "gLoco", {{"vRun", "rnd", {}}}));
    lib.nodes.push_back(Node("rnd", "loco", SoundNodeType::Random));
    lib.nodes.push_back(Switch("mat", "rnd", "gMat", {{"vWood", "s1", {}}}));
    lib.nodes.push_back(Node("s1", "mat", SoundNodeType::Sound));
    // No Switch: Random > Sound.
    lib.nodes.push_back(Node("r2", "", SoundNodeType::Random));
    lib.nodes.push_back(Node("s2", "r2", SoundNodeType::Sound));
    // Switch under Blend, and a Blend sibling with no Switch.
    lib.nodes.push_back(Node("bl", "", SoundNodeType::Blend));
    lib.nodes.push_back(Switch("mat2", "bl", "gMat", {{"vWood", "s3", {}}}));
    lib.nodes.push_back(Node("s3", "mat2", SoundNodeType::Sound));
    lib.nodes.push_back(Node("s4", "bl", SoundNodeType::Sound));
    s.libraries.push_back(lib);
    CHECK((Names(SwitchPathOf(s, lib, "s1")) == std::vector<std::string>{"Run", "Wood"}));
    CHECK(SwitchPathOf(s, lib, "s2").empty());
    CHECK((Names(SwitchPathOf(s, lib, "s3")) == std::vector<std::string>{"Wood"}));
    CHECK(SwitchPathOf(s, lib, "s4").empty());
}

static void TestOddTrees()
{
    SoundStore s;
    s.groups.push_back(Group("gMat", "Mat", {{"vWood", "Wood"}}));
    SoundLibrary lib;
    lib.uid = "lib";
    // Unassigned: the child is on no value.
    SoundNode sw = Switch("sw", "", "gMat", {{"vWood", "a", {}}});
    sw.unassigned = {"b"};
    lib.nodes.push_back(sw);
    lib.nodes.push_back(Node("a", "sw", SoundNodeType::Sound));
    lib.nodes.push_back(Node("b", "sw", SoundNodeType::Sound));
    // A missing group, a missing value.
    lib.nodes.push_back(Switch("g1", "", "gGone", {{"vX", "c", {}}}));
    lib.nodes.push_back(Node("c", "g1", SoundNodeType::Sound));
    lib.nodes.push_back(Switch("g2", "", "gMat", {{"vGone", "d", {}}}));
    lib.nodes.push_back(Node("d", "g2", SoundNodeType::Sound));
    // A cycle: x <-> y.
    lib.nodes.push_back(Switch("x", "y", "gMat", {{"vWood", "e", {}}, {"vWood", "y", {}}}));
    lib.nodes.push_back(Switch("y", "x", "gMat", {{"vWood", "x", {}}}));
    lib.nodes.push_back(Node("e", "x", SoundNodeType::Sound));
    CHECK((Names(SwitchPathOf(s, lib, "a")) == std::vector<std::string>{"Wood"}));
    CHECK(SwitchPathOf(s, lib, "b").empty());
    const std::vector<SwitchStep> c = SwitchPathOf(s, lib, "c");
    CHECK(c.size() == 1 && c[0].group_name == "?" && c[0].value_name == "?");
    const std::vector<SwitchStep> d = SwitchPathOf(s, lib, "d");
    CHECK(d.size() == 1 && d[0].group_name == "Mat" && d[0].value_name == "?");
    CHECK(SwitchPathOf(s, lib, "e").empty());
    // Cased but also Unassigned (review F4): CaseChild reads no content, so no path.
    SoundNode sw2 = Switch("sw2", "", "gMat", {{"vWood", "f", {}}});
    sw2.unassigned = {"f"};
    lib.nodes.push_back(sw2);
    lib.nodes.push_back(Node("f", "sw2", SoundNodeType::Sound));
    CHECK(SwitchPathOf(s, lib, "f").empty());
}

// ---- Story 13-16: Blend layer tracks, no overlapping placed items -------------------------------

static SoundNode Named(const std::string& uid, const std::string& parent, SoundNodeType t, const std::string& name)
{
    SoundNode n = Node(uid, parent, t);
    n.name = name;
    return n;
}


static void TestLayerKinds()
{
    SoundStore   s;
    SoundLibrary lib;
    lib.uid = "lib";
    lib.name = "Foley";
    // Blend in Blend: Blend [Body, Impact = Blend [Click, Thud]].
    lib.nodes.push_back(Named("outer", "", SoundNodeType::Blend, "Hit"));
    lib.nodes.push_back(Named("body", "outer", SoundNodeType::Sound, "Body"));
    lib.nodes.push_back(Named("impact", "outer", SoundNodeType::Blend, "Impact"));
    lib.nodes.push_back(Named("click", "impact", SoundNodeType::Sound, "Click"));
    lib.nodes.push_back(Named("thud", "impact", SoundNodeType::Sound, "Thud"));
    s.libraries.push_back(lib);
    const BlendLayer body = LayerOf(s.libraries.front(), "body");
    const BlendLayer click = LayerOf(s.libraries.front(), "click");
    const BlendLayer thud = LayerOf(s.libraries.front(), "thud");
    CHECK(body.blend_uid == "outer" && click.blend_uid == "outer" && thud.blend_uid == "outer");
    CHECK(body.layer_name == "Body" && click.layer_name == "Click" && thud.layer_name == "Thud");
    // Random layer: Blend [Cloth = Random (3 files), Heel]; same names: Blend [Thud, Thud].
    SoundStore   r;
    SoundLibrary l2;
    l2.uid = "l2";
    l2.name = "Steps";
    l2.nodes.push_back(Named("bl", "", SoundNodeType::Blend, "Footstep"));
    l2.nodes.push_back(Named("cloth", "bl", SoundNodeType::Random, "Cloth"));
    l2.nodes.push_back(Named("c1", "cloth", SoundNodeType::Sound, "a"));
    l2.nodes.push_back(Named("c2", "cloth", SoundNodeType::Sound, "b"));
    l2.nodes.push_back(Named("c3", "cloth", SoundNodeType::Sound, "c"));
    l2.nodes.push_back(Named("heel", "bl", SoundNodeType::Sound, "Heel"));
    l2.nodes.push_back(Named("t1", "bl", SoundNodeType::Sound, "Thud"));
    l2.nodes.push_back(Named("t2", "bl", SoundNodeType::Sound, "thud "));
    l2.nodes.push_back(Named("u", "bl", SoundNodeType::Sound, ""));
    r.libraries.push_back(l2);
    const SoundLibrary& L = r.libraries.front();
    CHECK(LayerOf(L, "c1").layer_uid == "cloth" && LayerOf(L, "c3").layer_name == "Cloth");
    CHECK(LayerOf(L, "c1").layer_uid == LayerOf(L, "c2").layer_uid && LayerOf(L, "c1").layer_uid != LayerOf(L, "heel").layer_uid);
    CHECK(LayerOf(L, "t1").layer_name == "Thud" && LayerOf(L, "t2").layer_name == "thud02");
    CHECK(LayerOf(L, "u").layer_name == "(unnamed)");
    // The Blend itself, and a node with no Blend above: no layer.
    CHECK(!LayerOf(L, "bl").in_blend);
    CHECK(!LayerOf(L, "nope").in_blend);
}

static void TestBlendAboveSwitch()
{
    // Blend [Heel > Switch Material > Wood, Scuff], One per path.
    SoundStore s;
    s.groups.push_back(Group("gMat", "Material", {{"vWood", "Wood"}}));
    SoundLibrary lib;
    lib.uid = "lib";
    lib.name = "Steps";
    lib.nodes.push_back(Named("bl", "", SoundNodeType::Blend, "Footstep"));
    SoundNode heel = Switch("heelsw", "bl", "gMat", {{"vWood", "w", {}}});
    heel.name = "Heel";
    lib.nodes.push_back(heel);
    lib.nodes.push_back(Named("w", "heelsw", SoundNodeType::Sound, "wood file"));
    lib.nodes.push_back(Named("scuff", "bl", SoundNodeType::Sound, "Scuff"));
    s.libraries.push_back(lib);
    const BlendLayer w = LayerOf(s.libraries.front(), "w"), scuff = LayerOf(s.libraries.front(), "scuff");
    CHECK(w.in_blend && w.layer_name == "Heel" && w.layer_uid == "heelsw");
    CHECK(scuff.layer_name == "Scuff" && scuff.blend_uid == w.blend_uid);
}

static void TestMarks()
{
    std::string base;
    CHECK(LaneOfMark(LaneMark("L|x|lib|Y|heel", 3), &base) == 3 && base == "L|x|lib|Y|heel");
    CHECK(LaneOfMark("L|x|lib|Y|heel", &base) == 0 && base == "L|x|lib|Y|heel");
    CHECK(LaneOfMark(LaneMark(GuidTrackMark("{AB}"), 12), &base) == 12 && base == "#{AB}");
    CHECK(LaneOfMark("a|S|", &base) == 0 && base == "a|S|");
    CHECK(LaneOfMark("a|S|x1", nullptr) == 0);
    CHECK(LaneOfMark("a|S|0", nullptr) == 0);
    CHECK(PileChildMark("m", "{G}") != PileChildMark("m", "{H}"));
}

// 13-62h review (R1): two pieces of one placement crossfading at a Gap stay on one lane whatever spills later.
static LaneSpan Piece(double a, double b, const std::string& group, double fin, double fout)
{
    LaneSpan s{a, b, -1};
    s.group = group;
    s.fade_in = fin;
    s.fade_out = fout;
    return s;
}

static void TestSpans()
{
    CHECK(FitsLane({{0.0, 0.2, 1}}, {0.3, 0.5, 2}));
    // Touching: end = start does not overlap.
    CHECK(!SpansOverlap({0.0, 1.0, 1}, {1.0, 2.0, 2}));
    CHECK(!SpansOverlap({1.0, 2.0, 2}, {0.0, 1.0000000001, 1}));
    CHECK(SpansOverlap({0.0, 1.01, 1}, {1.0, 2.0, 2}));
    // Nested: a short item inside a long one overlaps.
    CHECK(SpansOverlap({0.0, 5.0, 1}, {1.0, 1.5, 2}));
    // The item itself is excluded.
    CHECK(FitsLane({{0.0, 1.0, 1}, {3.0, 4.0, 3}}, {0.0, 1.2, 1}, 1));
    CHECK(!FitsLane({{0.0, 1.0, 1}, {3.0, 4.0, 3}}, {0.0, 1.2, 1}));
}

static void TestCrossfadeButted()
{
    PlacedTag t;
    t.owner = "{A}";
    t.rid = "r1";
    t.t = 1.25;
    t.node = "n";
    const std::string g = PlacementGroup(t);
    CHECK(!g.empty() && g != PlacementGroup(PlacedTag{}) && PlacementGroup(PlacedTag{}).empty());
    PlacedTag u = t;
    u.t = 1.30;
    CHECK(PlacementGroup(u) != g);
    // Heel [10.0, 10.305] fading out over its last 10 ms, Heel [10.295, 10.55] fading in over 10 ms: one placement.
    const LaneSpan L = Piece(10.0, 10.305, g, 0.005, 0.010), R = Piece(10.295, 10.55, g, 0.010, 0.005);
    CHECK(MayCrossfade(L, R) && MayCrossfade(R, L) && CrossfadeButted(L, R) && !SpansOverlap(L, R) && !SpansOverlap(R, L));
    // another placement, no group, or an overlap longer than the fades: an overlap
    CHECK(SpansOverlap(L, Piece(10.295, 10.55, PlacementGroup(u), 0.010, 0.005)));
    CHECK(SpansOverlap(L, Piece(10.295, 10.55, "", 0.010, 0.005)));
    CHECK(SpansOverlap(L, Piece(10.290, 10.55, g, 0.010, 0.005)));
    CHECK(SpansOverlap(Piece(10.0, 10.6, g, 0.0, 0.6), Piece(10.1, 10.5, g, 0.4, 0.0)));  // inside it
    // and a later fix of either piece finds it fits next to the other
    CHECK(FitsLane({L}, R) && FitsLane({R}, L));
}

// The moved-by-user rule (B7b).
static void TestPlacedSpot()
{
    const std::string base = "L|RAV Library|lib|Y|heel";
    std::string b;
    CHECK(PlacedSpotOf("", false, &b) == PlacedSpot::NotRav && b.empty());
    CHECK(PlacedSpotOf("", true) == PlacedSpot::NotRav);
    CHECK(PlacedSpotOf(base, true, &b) == PlacedSpot::OnRavTrack && b == base);
    CHECK(PlacedSpotOf(base, false, &b) == PlacedSpot::MovedByUser && b == base);
    CHECK(PlacedSpotOf(LaneMark(base, 2), true, &b) == PlacedSpot::OnRavTrack && b == base);
    CHECK(PlacedSpotOf(LaneMark(GuidTrackMark("{G}"), 1), false, &b) == PlacedSpot::MovedByUser && b == "#{G}");
}

// ---- Story 13-17 ----------------------------------------------------------------------------

static void TestSeparator()
{
    SoundStore s;
    CHECK(TrackSeparatorOf(s) == "_");  // no token: "_" (Default row)
    CHECK(!SetTrackSeparator(s, "_"));
    CHECK(!SetTrackSeparator(s, "/"));  // not offered
    s.kept = {"zz=1", "trk=flat"};  // an old 13-13 token: kept as read, never used
    CHECK(SetTrackSeparator(s, "-"));
    CHECK(TrackSeparatorOf(s) == "-");
    CHECK(s.kept.size() == 3 && s.kept[0] == "zz=1" && s.kept[1] == "trk=flat" && s.kept[2] == "sep=dash");
    CHECK(!SetTrackSeparator(s, "-"));
    CHECK(SetTrackSeparator(s, " ") && TrackSeparatorOf(s) == " " && s.kept[2] == "sep=space");
    CHECK(SetTrackSeparator(s, ".") && TrackSeparatorOf(s) == ".");
    CHECK(SetTrackSeparator(s, "_") && s.kept.size() == 2 && TrackSeparatorOf(s) == "_");
    s.kept = {"sep=tilde"};
    CHECK(TrackSeparatorOf(s) == "_");
    CHECK(TrackSeparators().size() == 4 && TrackSeparators()[0] == "_");
    // Round trip through the store's text.
    SoundStore r = NestedStore();
    CHECK(SetTrackSeparator(r, "."));
    SoundStore back;
    CHECK(ParseSoundStore(SerializeSoundStore(r), &back));
    CHECK(TrackSeparatorOf(back) == ".");
    CHECK(NumberedName("Heel", 1) == "Heel01" && NumberedName("Thud", 3) == "Thud03" && NumberedName("Heel", 100) == "Heel100");
}

// ---- Story 13-39: the Track template ------------------------------------------------------------

// The spec's library Footstep: Switch SurfaceMaterial (Concrete, Wood) > LocomotionType (Walk, Run); Concrete >
// Walk = Blend Step (Heel, Toe); Concrete > Run = Random "Run concrete" (one Sound, no layer); Wood > Walk and
// Wood > Run = a Sound each.
static SoundStore Footstep()
{
    SoundStore s;
    s.groups.push_back(Group("gSurf", "SurfaceMaterial", {{"vConc", "Concrete"}, {"vWood", "Wood"}}));
    s.groups.push_back(Group("gLoco", "LocomotionType", {{"vWalk", "Walk"}, {"vRun", "Run"}}));
    SoundLibrary lib;
    lib.uid = "fs";
    lib.name = "Footstep";
    lib.root = "surf";
    lib.nodes.push_back(Switch("surf", "", "gSurf", {{"vConc", "cloc", {}}, {"vWood", "wloc", {}}}));
    lib.nodes.push_back(Switch("cloc", "surf", "gLoco", {{"vWalk", "step", {}}, {"vRun", "runc", {}}}));
    lib.nodes.push_back(Named("step", "cloc", SoundNodeType::Blend, "Step"));
    lib.nodes.push_back(Named("heel", "step", SoundNodeType::Sound, "Heel"));
    lib.nodes.push_back(Named("toe", "step", SoundNodeType::Sound, "Toe"));
    lib.nodes.push_back(Named("runc", "cloc", SoundNodeType::Random, "Run concrete"));
    lib.nodes.push_back(Named("rc1", "runc", SoundNodeType::Sound, "rc1"));
    lib.nodes.push_back(Switch("wloc", "surf", "gLoco", {{"vWalk", "walkw", {}}, {"vRun", "runw", {}}}));
    lib.nodes.push_back(Named("walkw", "wloc", SoundNodeType::Sound, "Walk wood"));
    lib.nodes.push_back(Named("runw", "wloc", SoundNodeType::Sound, "Run wood"));
    s.libraries.push_back(lib);
    return s;
}

// ---- Story 13-39d: Overlaps (Inside / Beside) -------------------------------------------------

// 13-39d: SiblingAfterDepths applied to `depths` (the depths after the insert).
static std::vector<int> WithSibling(std::vector<int> depths, const SiblingInsert& s)
{
    if (s.at < 0) return depths;
    if (s.changed >= 0) depths[static_cast<size_t>(s.changed)] = s.changed_depth;
    depths.insert(depths.begin() + s.at, s.new_depth);
    return depths;
}

static int DepthSum(const std::vector<int>& d)
{
    int n = 0;
    for (int x : d) n += x;
    return n;
}

static void TestSiblingDepths()
{
    // A plain anchor closing no folder: right after it, same parent, nothing else changes.
    {
        const std::vector<int> d = {1, 0, 0, -1};
        const SiblingInsert    s = SiblingAfterDepths(d, 1);
        CHECK(s.at == 2 && s.new_depth == 0 && s.changed == 1 && s.changed_depth == 0);
        const std::vector<int> r = WithSibling(d, s);
        CHECK((r == std::vector<int>{1, 0, 0, 0, -1}) && ParentOfDepth(r, 2) == ParentOfDepth(d, 1));
    }
    // A plain anchor closing 2 folders: the new one closes them, the anchor 0.
    {
        const std::vector<int> d = {1, 1, 0, -2, 0};
        const SiblingInsert    s = SiblingAfterDepths(d, 3);
        CHECK(s.at == 4 && s.new_depth == -2 && s.changed == 3 && s.changed_depth == 0);
        const std::vector<int> r = WithSibling(d, s);
        CHECK(ParentOfDepth(r, 4) == 1 && ParentOfDepth(r, 5) == -1 && DepthSum(r) == DepthSum(d));
    }
    // A folder anchor whose last descendant closes a nested folder, the anchor and one folder beyond: after it, the
    // last descendant closes up to the anchor only (the nested folder kept), the new one closes the one beyond.
    {
        const std::vector<int> d = {1, 1, 1, 0, -3, 0};  // Lands > Heel > inner > (3, 4)
        const SiblingInsert    s = SiblingAfterDepths(d, 1);
        CHECK(s.at == 5 && s.new_depth == -1 && s.changed == 4 && s.changed_depth == -2);
        const std::vector<int> r = WithSibling(d, s);
        CHECK(ParentOfDepth(r, 5) == 0 && ParentOfDepth(r, 4) == 2 && ParentOfDepth(r, 3) == 2);
        CHECK(ParentOfDepth(r, 6) == -1 && DepthSum(r) == DepthSum(d));
    }
    // A folder with nothing after it (the last track): it becomes a plain track, the new one its sibling.
    {
        const std::vector<int> d = {1, 1};
        const SiblingInsert    s = SiblingAfterDepths(d, 1);
        CHECK(s.at == 2 && s.changed == 1 && s.changed_depth == 0 && s.new_depth == 0);
        const std::vector<int> r = WithSibling(d, s);
        CHECK(ParentOfDepth(r, 2) == 0 && ParentOfDepth(r, 2) == ParentOfDepth(d, 1));
    }
    // The base is the last child of its parent: the new track closes the parent, the track after stays outside.
    {
        const std::vector<int> d = {1, 0, 0, -1, 0};
        const SiblingInsert    s = SiblingAfterDepths(d, 3);
        CHECK(s.at == 4 && s.new_depth == -1 && s.changed == 3 && s.changed_depth == 0);
        const std::vector<int> r = WithSibling(d, s);
        CHECK(ParentOfDepth(r, 4) == 0 && ParentOfDepth(r, 5) == -1);
    }
    // An Inside lane is the base's child (another parent); a Beside lane, after it, shares the base's parent.
    {
        const std::vector<int> d = {1, 1, -2};  // Lands > Heel > Heel01 (Inside)
        CHECK(ParentOfDepth(d, 1) == 0 && ParentOfDepth(d, 2) == 1);
        const SiblingInsert    s = SiblingAfterDepths(d, 1);
        const std::vector<int> r = WithSibling(d, s);
        CHECK(s.at == 3 && (r == std::vector<int>{1, 1, -1, -1}));
        CHECK(ParentOfDepth(r, 3) == ParentOfDepth(r, 1) && ParentOfDepth(r, 2) == 1);
    }
    // Out of range: nothing.
    CHECK(SiblingAfterDepths({0}, 3).at == -1 && SiblingAfterDepths({}, 0).at == -1);
    CHECK(ParentOfDepth({}, 0) == -1 && ParentOfDepth({0, 0}, 1) == -1);
    // The pile-child base (shared with NameForMark).
    CHECK(PileChildBase("T|a|L|l>|K|{G}") == "T|a|L|l>" && PileChildBase("T|a|L|l>").empty());
    CHECK(PileChildBase("T|a|L|l>|K|{G}|S|1").empty());
}

int main()
{
    TestSpans();
    TestCrossfadeButted();
    TestSeparator();
    TestPlacedSpot();
    TestLayerKinds();
    TestBlendAboveSwitch();
    TestMarks();
    TestSwitchPath();
    TestRandomBlend();
    TestOddTrees();
    TestSiblingDepths();
    if (g_fail) {
        std::printf("%d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("sound_tracks_plan: all passed\n");
    return 0;
}
