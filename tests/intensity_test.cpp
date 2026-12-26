// SPDX-License-Identifier: MIT
//
// The Built-in Parameter Intensity (src/intensity.h, src/level_curve.h): the scale of each type, Start and Stop paired, the
// envelope of a movement, the item chunk, a volume that follows it, a Switch Group that follows it, what is saved, what is
// behind, a hand-made volume curve.

#include "auto_detect.h"
#include "auto_types.h"
#include "event_list.h"
#include "footstep_synth.h"
#include "intensity.h"
#include "level_curve.h"
#include "library_tree_edit.h"
#include "sound_record.h"
#include "sound_switch.h"
#include "sound_sync_plan.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace rav;

static int g_fails = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);        \
            ++g_fails;                                              \
        }                                                           \
    } while (0)
static bool Near(double a, double b, double tol = 1e-6) { return std::fabs(a - b) <= tol; }

static Block Auto(AutoKind k, char side)
{
    return MakeAutoBlock(k, side, 50.0, 0.0);
}
static ShownEvent Ev(double t, int block, double strength = 1.0, ShownKind kind = ShownKind::Detected)
{
    ShownEvent e;
    e.t = t;
    e.block = block;
    e.strength = strength;
    e.kind = kind;
    return e;
}

static void TestScale()
{
    for (int i = 0; i < kAutoTypeCount; ++i) {
        const AutoType          t = static_cast<AutoType>(i);
        const AutoStrengthCuts& c = AutoStrengthRow(t);
        CHECK(AutoIntensity(t, 0.0) == 0.0 && AutoIntensity(t, 1e6) == 100.0);
        CHECK(AutoIntensity(t, c.medium) < AutoIntensity(t, c.hard));  // both on the scale
        CHECK(AutoIntensity(t, c.medium) > 0.0 && AutoIntensity(t, c.hard) < 100.0);
    }
    // Every run harder than every walk (walks 1 to 2.7 leg/s, runs 6 to 10).
    CHECK(AutoIntensity(AutoType::Step, 6.0) > AutoIntensity(AutoType::Step, 2.7) + 20.0);
    // The generated footsteps sound as they did: their force was this, a landing counting double.
    auto was = [](double s, bool land) { return std::clamp(0.05 + 0.9 * std::log(s * (land ? 2.0 : 1.0) / 0.5) / std::log(20.0), 0.05, 0.95); };
    for (double s : {0.3, 0.8, 1.5, 2.7, 6.0, 9.0, 20.0}) {
        CHECK(Near(FootstepForce(AutoIntensity(AutoType::Step, s)), was(s, false)));
        CHECK(Near(FootstepForce(AutoIntensity(AutoType::Land, s)), was(s, true)));
    }
    CHECK(Near(EventIntensity(Auto(AutoKind::Step, 'L'), 2.0), AutoIntensity(AutoType::Step, 2.0)));
    CHECK(EventIntensity(Auto(AutoKind::Step, 'L'), 0.0) == kNoIntensity && EventIntensity(Auto(AutoKind::Step, 'L'), NAN) == kNoIntensity);
    Block rule;  // a rule: its bone's speed; none in degrees
    rule.conditions.resize(1);
    rule.conditions[0].signal.bones = {0};
    CHECK(EventIntensity(rule, 4.0) > EventIntensity(rule, 1.0) && EventIntensity(rule, 1.0) > 0.0);
    rule.conditions[0].signal.quantity = Quantity::Rotation;
    CHECK(EventIntensity(rule, 400.0) == kNoIntensity);
}

static void TestStops()
{
    const AutoKind stop = AutoStopKindOf(AutoKind::Slide);
    CHECK(stop != AutoKind::Slide);
    std::vector<Block>      b = {Auto(AutoKind::Slide, 'L'), Auto(stop, 'L'), Auto(AutoKind::Slide, 'R'), Auto(stop, 'R'), Auto(AutoKind::Step, 'L')};
    std::vector<ShownEvent> e = {Ev(1.0, 0), Ev(1.2, 2), Ev(1.3, 3), Ev(1.5, 1), Ev(2.0, 0), Ev(3.0, 0), Ev(3.4, 1), Ev(3.5, 4)};
    bool                    at = true;
    CHECK(Near(StopTimeOf(e, b, 0, &at), 1.5) && !at);  // its own side's
    CHECK(Near(StopTimeOf(e, b, 1, &at), 1.3));
    CHECK(StopTimeOf(e, b, 2, &at) < 0.0 && at);        // a Stop itself
    CHECK(StopTimeOf(e, b, 4, &at) < 0.0 && !at);       // the next Stop is the next Start's
    CHECK(Near(StopTimeOf(e, b, 5, &at), 3.4));
    CHECK(StopTimeOf(e, b, 7, &at) < 0.0 && !at);       // a type without one
    b[1].enabled = false;
    CHECK(StopTimeOf(e, b, 0, &at) < 0.0);
    // An event moved by hand keeps the strength of the detection it stands for.
    const std::vector<ShownEvent> m = {Ev(1.0, 4, 6.0, ShownKind::Suppressed), Ev(1.1, 4, 0.0, ShownKind::User), Ev(5.0, 4, 0.0, ShownKind::User)};
    CHECK(Near(ShownIntensity(m, b, m[1]), AutoIntensity(AutoType::Step, 6.0)) && ShownIntensity(m, b, m[2]) == kNoIntensity);
}

static void TestEnvelope()
{
    std::vector<double> lane;  // 100 Hz, one bump from 1 s to 2 s
    for (int i = 0; i <= 300; ++i) {
        const double u = i / 100.0 - 1.0;
        lane.push_back(u > 0.0 && u < 1.0 ? 8.0 * std::sin(3.14159265358979 * u) : 0.0);
    }
    const std::vector<TimedValue> span = SpanIntensity(lane, 100.0, 1.0, 2.0, 70.0);
    double                        top = 0.0;
    for (const TimedValue& p : span) top = std::max(top, p.v);
    CHECK(Near(top, 70.0, 0.1) && span.front().v == 0.0 && span.back().v < 1.0 && Near(span.back().t, 1.0));
    std::vector<LevelPoint> curve = {{0.0, -48.0, CurveShape::Log}, {100.0, 0.0, CurveShape::Linear}};
    auto                    db = [&](double v) { return LevelDb(curve, v); };
    const std::vector<EnvPoint> env = SpanEnvelope(span, db, 2.0);
    CHECK(env.size() >= 3 && env.size() < 40 && env.front().t == 0.0 && Near(env.back().t, 2.0));
    for (const TimedValue& p : span) {  // the drawn line within half a dB of the curve
        const double t = p.t * 2.0;
        size_t       i = 0;
        while (i + 2 < env.size() && env[i + 1].t < t) ++i;
        const double a = env[i].amp + (env[i + 1].amp - env[i].amp) * (t - env[i].t) / (env[i + 1].t - env[i].t);
        CHECK(std::fabs(20.0 * std::log10(a) - db(p.v)) <= 0.5);
    }
    CHECK(EnvelopeHash({}) == 0 && EnvelopeHash(env) != 0);
    std::vector<EnvPoint> text = env;  // as the project file gives it back
    for (EnvPoint& p : text) {
        p.t += 1e-8;
        p.amp -= 1e-9;
    }
    CHECK(EnvelopeHash(text) == EnvelopeHash(env));
    text[1].amp *= 1.02;
    CHECK(EnvelopeHash(text) != EnvelopeHash(env) && Near(StretchEnvelope(env, 0.5).back().t, 1.0));
}

static void TestChunk()
{
    const std::string item =
        "<ITEM\nPOSITION 0\nIGUID {A}\nNAME a\nSOFFS 0\n<SOURCE WAVE\nFILE \"a.wav\"\n>\nTAKE SEL\nNAME b\n<SOURCE MP3\nFILE \"TAKE.mp3\"\n>\n>\n";
    const std::vector<EnvPoint> env = {{0.0, 0.1}, {1.5, 1.0}};
    const std::string           one = ChunkWithTakeVolume(item, 1, env);
    bool                        fader = true;
    CHECK(ChunkTakeVolume(item, 1, &fader).empty() && !fader && ChunkTakeVolume(one, 0, &fader).empty());
    CHECK(EnvelopeHash(ChunkTakeVolume(one, 1, &fader)) == EnvelopeHash(env));
    CHECK(ChunkWithTakeVolume(one, 1, {}) == item);  // removed: as it was
    const std::string two = ChunkWithTakeVolume(one, 0, env);
    CHECK(EnvelopeHash(ChunkTakeVolume(two, 0, &fader)) == EnvelopeHash(env) && ChunkWithTakeVolume(two, 0, {}) == one);
    std::string off = one;
    off.replace(off.find("ACT 1"), 5, "ACT 0");
    CHECK(ChunkTakeVolume(off, 1, &fader).empty());
    const std::string loop = ChunkWithLoopedPart(item, 0, 0.25, 2.0);
    CHECK(loop.find("<SOURCE SECTION\nLENGTH 2\nSTARTPOS 0.25\nOVERLAP 0.01\n<SOURCE WAVE\nFILE \"a.wav\"\n>\n>\nTAKE SEL") != std::string::npos);
    CHECK(ChunkWithLoopedPart(loop, 0, 0.5, 1.0).find("<SOURCE SECTION\nLENGTH 1\nSTARTPOS 0.75\n") != std::string::npos);
    CHECK(ChunkWithLoopedPart(item, 5, 0.0, 1.0).empty());
}

static SoundNode Node(const std::string& uid, const std::string& parent, SoundNodeType t, double vol)
{
    SoundNode n;
    n.uid = n.name = uid;
    n.parent = parent;
    n.type = t;
    n.volume_db = vol;
    return n;
}

// sw (Switch on Force) -> soft, hard (Sounds); bl (Blend) -> loop, whoosh.
static SoundStore Store()
{
    SoundStore  s;
    SwitchGroup g;
    g.uid = g.name = "force";
    for (const char* v : {"soft", "hard"}) {
        SwitchValue x;
        x.uid = x.name = v;
        g.values.push_back(x);
    }
    s.groups.push_back(g);
    SoundLibrary a;
    a.uid = "A";
    a.root = "sw";
    a.nodes = {Node("sw", "", SoundNodeType::Switch, -2.0), Node("s", "sw", SoundNodeType::Sound, 0.0), Node("h", "sw", SoundNodeType::Sound, -1.0)};
    a.nodes[0].group_uid = "force";
    a.nodes[0].cases = {{"soft", "s", {}}, {"hard", "h", {}}};
    SoundLibrary b;
    b.uid = "B";
    b.root = "bl";
    b.nodes = {Node("bl", "", SoundNodeType::Blend, -3.0), Node("loop", "bl", SoundNodeType::Sound, 0.0), Node("whoosh", "bl", SoundNodeType::Sound, 0.0)};
    s.libraries = {a, b};
    return s;
}

static void TestLibrary()
{
    std::vector<LevelPoint> c = NewLevelCurve();
    CHECK(Near(LevelDb(c, 0.0), -12.0) && Near(LevelDb(c, 50.0), -6.0) && Near(LevelDb(c, 100.0), 0.0) && LevelDb({}, 50.0) == 0.0);
    c.insert(c.begin() + 1, LevelPoint{40.0, 6.0, CurveShape::Constant});
    CHECK(Near(LevelDb(c, 40.0), 6.0) && Near(LevelDb(c, 99.0), 6.0) && Near(LevelDb(c, 100.0), 0.0));
    std::vector<LevelPoint> back;
    CHECK(ReadLevelCurve(LevelCurveText(c), &back) && back == c);
    for (const char* bad : {"", "0/0/0", "0/0/0,50/0/0", "0/0/9,100/0/0", "0/0/0,60/0/0,60/1/0,100/0/0", "0/0", "x"})
        CHECK(!ReadLevelCurve(bad, &back));

    // Equal shares, own limits, limits that no longer fit the values.
    SwitchGroup g;
    for (int i = 0; i < 10; ++i) {
        SwitchValue v;
        v.uid = std::to_string(i);
        g.values.push_back(v);
    }
    CHECK(IntensityCuts(g).size() == 9 && Near(IntensityCuts(g)[0], 10.0) && IntensityValue(g, 0.0) == "0" && IntensityValue(g, 35.0) == "3" &&
          IntensityValue(g, 100.0) == "9");
    g.values.resize(2);
    CHECK(Near(IntensityCuts(g)[0], 50.0));
    g.cuts = {80.0};
    CHECK(IntensityValue(g, 79.0) == "0" && IntensityValue(g, 80.0) == "1");
    g.cuts = {80.0, 20.0};
    CHECK(Near(IntensityCuts(g)[0], 50.0));

    SoundStore s = Store();
    ResolveHooks hooks;
    hooks.variation = [](const SoundNode&) { return 0; };
    ValueLayers l;
    l.intensity = 90.0;
    CHECK(ResolveEvent(s, s.libraries[0], l, hooks).sounds[0].node == "s");  // nothing follows it
    const std::string saved = SerializeSoundStore(s);
    CHECK(saved.find("curve=") == std::string::npos && saved.find("driven=") == std::string::npos && saved.find("span=") == std::string::npos);
    s.groups[0].by_intensity = true;
    s.libraries[0].nodes[0].level_curve = NewLevelCurve();
    s.libraries[0].nodes[2].level_curve = {{0.0, 0.0, CurveShape::Linear}, {100.0, -10.0, CurveShape::Linear}};
    Resolution r = ResolveEvent(s, s.libraries[0], l, hooks);
    CHECK(r.sounds.size() == 1 && r.sounds[0].node == "h" && Near(r.sounds[0].gain_db, -3.0 - 1.2 - 9.0));
    CHECK(Near(PathLevelDb(s.libraries[0], "h", 90.0), -1.2 - 9.0));
    l.rule = {{"force", "soft", {}}};  // a value set by hand wins
    CHECK(ResolveEvent(s, s.libraries[0], l, hooks).sounds[0].node == "s");
    l.rule.clear();
    s.libraries[0].nodes[0].cases[1].child_uid.clear();  // no sound for it: the default's
    CHECK(ResolveEvent(s, s.libraries[0], l, hooks).sounds[0].node == "s");
    l.intensity = -1.0;  // no event: volumes as set
    CHECK(Near(ResolveEvent(s, s.libraries[0], l, hooks).sounds[0].gain_db, -2.0));

    // A layer from Start to Stop: apart from the event's level, no offset, silent on the Stop, once without one.
    SoundLibrary& b = s.libraries[1];
    b.nodes[0].level_curve = NewLevelCurve();
    b.nodes[1].layer_span = true;
    b.nodes[1].offset_ms = 40.0;
    l.intensity = 0.0;
    l.has_stop = true;
    r = ResolveEvent(s, b, l, hooks);
    CHECK(r.sounds.size() == 2 && r.sounds[0].span && !r.sounds[1].span && Near(r.sounds[0].gain_db, -3.0) && Near(r.sounds[1].gain_db, -15.0) &&
          r.sounds[0].offset_ms == 0.0);
    l.has_stop = false;
    r = ResolveEvent(s, b, l, hooks);
    CHECK(r.sounds.size() == 2 && !r.sounds[0].span && Near(r.sounds[0].gain_db, -15.0));
    l.at_stop = true;
    r = ResolveEvent(s, b, l, hooks);
    CHECK(r.sounds.size() == 1 && r.sounds[0].node == "whoosh");
    b.nodes[2].layer_span = true;
    r = ResolveEvent(s, b, l, hooks);
    CHECK(r.sounds.empty() && r.gap.empty());  // nothing to say: it is meant to

    // Saved and read back.
    s.groups[0].cuts = {62.5};
    SoundStore again;
    CHECK(ParseSoundStore(SerializeSoundStore(s), &again));
    CHECK(again.groups[0].by_intensity && again.groups[0].cuts == s.groups[0].cuts && again.libraries[0].nodes[2].level_curve == s.libraries[0].nodes[2].level_curve &&
          again.libraries[1].nodes[1].layer_span && SerializeSoundStore(again) == SerializeSoundStore(s));
}

static void TestGroupEdits()
{
    SoundStore s = Store();
    CHECK(SetGroupIntensity(s, "force", true, {30.0}) && !SetGroupIntensity(s, "force", true, {30.0}));
    std::string uid;
    CHECK(AddValue(s, "force", "harder", &uid) && s.groups[0].cuts == (std::vector<double>{30.0, 65.0}));
    CHECK(MoveValue(s, "force", uid, -1) && s.groups[0].values[1].uid == uid && !MoveValue(s, "force", "soft", -1));
    CHECK(GroupDefaultValue(s.groups[0]) == "soft");
    CHECK(MoveValue(s, "force", "soft", 1) && GroupDefaultValue(s.groups[0]) == "soft");  // the default stays the one it was
    CHECK(DeleteValue(s, "force", s.groups[0].values[0].uid) && s.groups[0].cuts == (std::vector<double>{65.0}));
}

static void TestTransient()
{
    SoundStore s = Store();
    SoundNode& n = s.libraries[0].nodes[1];
    CHECK(PathTransientDb(s.libraries[0], "s", 0.0) == 0.0);
    const NodePrint was = PrintOf(n, 0);
    n.transient_db = -2.0;
    n.transient_curve = NewLevelCurve();
    CHECK(Near(PathTransientDb(s.libraries[0], "s", 0.0), -14.0) && Near(PathTransientDb(s.libraries[0], "s", 100.0), -2.0));
    const NodePrint sw_was = PrintOf(s.libraries[0].nodes[0], -1);
    s.libraries[0].nodes[0].transient_db = -3.0;  // on the Switch above it
    CHECK(Near(PathTransientDb(s.libraries[0], "s", 100.0), -5.0) && PrintOf(s.libraries[0].nodes[0], -1) != sw_was);
    CHECK(PrintOf(n, 0) != was && PrintOf(n, 0).vol == was.vol);
    SoundStore again;
    CHECK(ParseSoundStore(SerializeSoundStore(s), &again));
    CHECK(again.libraries[0].nodes[1].transient_db == -2.0 && again.libraries[0].nodes[1].transient_curve == n.transient_curve);
    CHECK(again.libraries[0].nodes[1].level_curve.empty());
}

static void TestPlaced()
{
    SoundStore s = Store();
    PlacedTag  t;
    t.owner = "{O}";
    t.node = "s";
    t.va = 0;
    t.lib = PathPrints(s, s.libraries[0], "s", 0);
    CHECK(BehindNodes(t, s).empty() && ReshapeOf(t, s).kind == Reshape::None);
    s.libraries[0].nodes[0].level_curve = NewLevelCurve();  // a curve: its level is behind, the sound stays
    CHECK(BehindNodes(t, s) == std::vector<std::string>{"sw"} && ReshapeOf(t, s).kind == Reshape::None);
    CHECK(DescribeChange(t.lib[1], PathPrints(s, s.libraries[0], "s", 0)[1], -1) == "volume curve");
    CHECK(AdoptVolumes(t.lib, PathPrints(s, s.libraries[0], "s", 0)) && BehindNodes(t, s).empty());
    s.groups[0].cuts = {20.0};
    CHECK(ReshapeOf(t, s).kind == Reshape::None);  // the group does not follow Intensity
    s.groups[0].by_intensity = true;
    CHECK(ReshapeOf(t, s).kind == Reshape::Content);
    t.lib = PathPrints(s, s.libraries[0], "s", 0);
    s.groups[0].cuts = {25.0};
    CHECK(ReshapeOf(t, s).kind == Reshape::Content);

    // The envelope RAV wrote, in the tag; the user's change of it.
    t.has_wr = t.wr.has_env = t.span = true;
    t.wr.env = 0x1234u;
    PlacedTag u;
    CHECK(ParsePlacedTag(SerializePlacedTag(t), &u) && u.wr.has_env && u.wr.env == 0x1234u && u.span && u.lib == t.lib && u.lib[1].curve == t.lib[1].curve);
    PlacedWrite now = t.wr;
    CHECK(!HandEdits(t.wr, now, 0.0).Any());
    now.env = 7;
    const HandEdit h = HandEdits(t.wr, now, 0.0);
    CHECK(h.Any() && h.curve && h.text == "volume curve");
    PlacedWrite old = t.wr;  // an older tag never knew: no edit
    old.has_env = false;
    CHECK(!HandEdits(old, now, 0.0).Any());
}

int main()
{
    TestScale();
    TestStops();
    TestEnvelope();
    TestChunk();
    TestLibrary();
    TestGroupEdits();
    TestTransient();
    TestPlaced();
    std::printf(g_fails ? "intensity_test: %d failure(s)\n" : "intensity_test: all passed\n", g_fails);
    return g_fails ? 1 : 0;
}
