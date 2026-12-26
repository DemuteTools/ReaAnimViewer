// SPDX-License-Identifier: MIT
//
// The Built-in Parameter Intensity in the Library view (mockup maquette-intensity-v4.html): the button beside a node's
// volume and the curve under it, and the panel of a Switch Group (column 3 while its row is the one picked).

#pragma once

#ifdef _WIN32

#include <string>

#include "sound_model.h"

namespace rav {

// What follows Intensity by a curve: a node's volume, or a generated sound's transient.
enum class IntensityCurve { Volume, Transient };

// The width of the "Built-in Parameter" button, for the room left to what is before it.
float IntensityButtonWidth();
// The button beside a value: its curve on or off.
void DrawIntensityButton(const SoundLibrary& lib, const SoundNode& n, IntensityCurve which);
// The curve of a value that follows Intensity (nothing for another).
void DrawIntensityCurve(const SoundLibrary& lib, const SoundNode& n, IntensityCurve which);
// The picked Switch Group's panel. False when no group is picked: the node's panel is drawn.
bool DrawSwitchGroupPanel();
// Runs what was picked above, once the panel is drawn (a gesture replaces the store it read).
void RunIntensityGestures();

}  // namespace rav

#endif  // _WIN32
