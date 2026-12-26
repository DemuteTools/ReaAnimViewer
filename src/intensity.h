// SPDX-License-Identifier: MIT
//
// The Built-in Parameter Intensity: how strong an event's own movement is, 0..100. It is the strength RAV already measures
// for the event (its foot's approach, its hand's speed, its jolt...), on a fixed scale per type. Over an event with a Start
// and a Stop it is a curve, which becomes the take volume envelope of a "Start to Stop" layer. It knows nothing of what
// reads it (volumes, Switches, generated sounds). Pure, host-tested.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "bone_events.h"

namespace rav {

struct ShownEvent;

// An event with no strength of its own (added by hand, a rule in a unit without a scale): the middle.
constexpr double kNoIntensity = 50.0;

// The Intensity of an event of rule `b` with this strength.
double EventIntensity(const Block& b, double strength);

// The Intensity of an event of the list Populate places on. One moved by hand keeps the strength of the detection it stands
// for (suppressed near it).
double ShownIntensity(const std::vector<ShownEvent>& shown, const std::vector<Block>& blocks, const ShownEvent& e);

// Where the motion of a Start event ends: the time of its Stop event (the next one of its stop kind, same side, before the
// next Start of that rule); < 0 = it has none. `at_stop` = the event is itself such a Stop.
double StopTimeOf(const std::vector<ShownEvent>& shown, const std::vector<Block>& blocks, size_t event, bool* at_stop);

// ---- A movement from Start to Stop ---------------------------------------------------------------------------------

struct TimedValue {
    double t = 0.0;  // s from the start
    double v = 0.0;
};
// The Intensity from `t0` to `t1` (clip s): the type's own signal (`lane`, one value per sample from clip time 0), its peak
// at the event's Intensity `peak`, down to 0 at a twentieth of it.
std::vector<TimedValue> SpanIntensity(const std::vector<double>& lane, double rate_hz, double t0, double t1, double peak);

// A take volume envelope: seconds from the item's start, linear gain, straight lines between points.
struct EnvPoint {
    double t = 0.0;
    double amp = 1.0;
};
// The envelope of `span` through `db_at` (Intensity -> dB), over `length` item seconds: as few points as keep it within
// half a dB, so it stays easy to edit by hand.
std::vector<EnvPoint> SpanEnvelope(const std::vector<TimedValue>& span, const std::function<double(double)>& db_at, double length);
// The same shape over another length.
std::vector<EnvPoint> StretchEnvelope(std::vector<EnvPoint> env, double k);
// 0 = no envelope.
uint32_t EnvelopeHash(const std::vector<EnvPoint>& env);

// ---- An item's state chunk -----------------------------------------------------------------------------------------

// The volume envelope of take `take` in an item chunk (empty: none, or switched off). `fader` = its values use REAPER's
// fader scaling.
std::vector<EnvPoint> ChunkTakeVolume(const std::string& chunk, int take, bool* fader);
// The chunk with that envelope written (empty = removed).
std::string ChunkWithTakeVolume(const std::string& chunk, int take, const std::vector<EnvPoint>& env);
// The chunk with the take's source narrowed to `length` seconds from `start`, which loop with a short crossfade. "" when the
// take has no source.
std::string ChunkWithLoopedPart(const std::string& chunk, int take, double start, double length);

}  // namespace rav
