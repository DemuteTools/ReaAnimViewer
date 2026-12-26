// SPDX-License-Identifier: MIT
//
// Generated Sounds: a File Sound whose source names a generated sound (SoundSource::gen, "hollow") is not played from its
// file. Populate makes a new WAV for each event, from the event's strength, in the project's media folder. The Sound's own
// file is an example, heard in the Library. Everything else (Switches, tracks, follow) is any File Sound's.
//
// The model is optional: <REAPER resource folder>/ReaAnimViewer/Models/Footsteps holds footsteps.onnx (the network),
// footsteps.dat (footstep_synth.h), onnxruntime.dll and DirectML.dll (run it, on the graphics card or the processor) and
// <gen>.wav (the examples).

#pragma once

#ifdef _WIN32

#include <cstdint>
#include <functional>
#include <string>

#include "reaper_api.h"

namespace rav {

// The example file of a generated sound (it may not exist: the model is not installed).
std::string GeneratedExamplePath(const std::string& gen);

// One new sound, written to the project's media folder: its path. `force`: FootstepForce; `transient_db`: ShapeTransient's;
// `seed`: another one gives another step (0 = a random one). About a second on a graphics card, 3 or 4 on a
// processor: `tick` is called along the way (the busy card), Esc stops it and every later one of the same gesture. False: `why`.
bool GenerateSound(ReaProject* proj, const std::string& gen, double force, double transient_db, uint32_t seed,
                   const std::function<void()>& tick, std::string* path, std::string* why);

// Unload: the network and its DLL are let go.
void QuitSoundGenerate();

}  // namespace rav

#endif  // _WIN32
