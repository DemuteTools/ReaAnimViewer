// SPDX-License-Identifier: MIT
//
// See sound_generate.h.

#include "sound_generate.h"

#ifdef _WIN32

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

#include <onnxruntime_c_api.h>

#include "busy_progress_ui.h"
#include "footstep_synth.h"
#include "sound_place.h"

namespace rav {

namespace {

namespace fs = std::filesystem;

fs::path ModelFolder()
{
    const char* p = GetResourcePath();
    return fs::u8path(p ? p : "") / "ReaAnimViewer" / "Models" / "Footsteps";
}

// The network, loaded at the first generated sound and kept until RAV quits. It runs on the graphics card (DirectML) or on the
// processor, whichever is faster here: the same sound either way.
struct Network {
    HMODULE        dll = nullptr;
    const OrtApi*  api = nullptr;
    OrtEnv*        env = nullptr;
    OrtSession*    session = nullptr;
    OrtMemoryInfo* memory = nullptr;
    bool           on_card = false;
    FootstepModel  model;
    bool           ready = false;

    // True when `st` is no error; else its text goes to `why`.
    bool Ok(OrtStatus* st, std::string* why)
    {
        if (!st) return true;
        if (why) *why = std::string("Footstep model: ") + api->GetErrorMessage(st);
        api->ReleaseStatus(st);
        return false;
    }

    void Close()
    {
        if (api) {
            if (memory) api->ReleaseMemoryInfo(memory);
            if (session) api->ReleaseSession(session);
            if (env) api->ReleaseEnv(env);
        }
        if (dll) FreeLibrary(dll);
        *this = Network{};
    }

    bool Open(std::string* why)
    {
        if (ready) return true;
        const fs::path  dir = ModelFolder();
        std::error_code ec;
        if (!fs::exists(dir / "footsteps.onnx", ec)) {
            *why = "The footstep model is not installed";
            return false;
        }
        std::ifstream in(dir / "footsteps.dat", std::ios::binary);
        if (!ParseFootstepModel(std::string(std::istreambuf_iterator<char>(in), {}), &model)) {
            *why = "The footstep model cannot be read (footsteps.dat)";
            return false;
        }
        // Their full paths: Windows has an onnxruntime.dll of its own, too old.
        LoadLibraryExW((dir / "DirectML.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);  // absent: the processor only
        dll = LoadLibraryExW((dir / "onnxruntime.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const auto base = dll ? reinterpret_cast<const OrtApiBase*(ORT_API_CALL*)()>(
                                    reinterpret_cast<void*>(GetProcAddress(dll, "OrtGetApiBase")))
                              : nullptr;
        api = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
        if (!api) {
            *why = "The footstep model cannot start: onnxruntime.dll did not load";
            Close();
            return false;
        }
        if (!Ok(api->CreateEnv(ORT_LOGGING_LEVEL_FATAL, "RAV", &env), why) ||
            !Ok(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory), why) ||
            !Load(dir, kProcessor, &session, why)) {
            Close();
            return false;
        }
        double best = Speed(session);
        for (int card = 0; card < 3; ++card) {  // a computer often has two: the fast one is not always the first
            OrtSession* s = nullptr;
            if (!Load(dir, card, &s, nullptr)) break;
            const double t = Speed(s);
            if (t < best) {
                best = t;
                std::swap(session, s);
                on_card = true;
            }
            api->ReleaseSession(s);
        }
        ready = true;
        return true;
    }

    static constexpr int kProcessor = -1;

    // The network opened for the processor, or for graphics card `card` (0, 1...). One sound at a time, said beforehand: a
    // card then prepares the whole network at once, about twice as fast.
    bool Load(const fs::path& dir, int card, OrtSession** out, std::string* why)
    {
        using AddCardFn = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, int);
        const auto add_card =
            reinterpret_cast<AddCardFn>(reinterpret_cast<void*>(GetProcAddress(dll, "OrtSessionOptionsAppendExecutionProvider_DML")));
        if (card != kProcessor && !add_card) return false;
        OrtSessionOptions* opt = nullptr;
        const bool ok = Ok(api->CreateSessionOptions(&opt), why) && Ok(api->SetSessionGraphOptimizationLevel(opt, ORT_ENABLE_ALL), why) &&
                        Ok(api->AddFreeDimensionOverrideByName(opt, "batch", 1), why) &&
                        (card == kProcessor || (Ok(api->DisableMemPattern(opt), why) && Ok(add_card(opt, card), why))) &&
                        Ok(api->CreateSession(env, (dir / "footsteps.onnx").c_str(), opt, out), why);
        if (opt) api->ReleaseSessionOptions(opt);
        return ok;
    }

    // The seconds one run takes: the best of a few, a graphics card being slow at first (it prepares). It fails: never chosen.
    double Speed(OrtSession* s)
    {
        const std::vector<float> x = FootstepNoise(1);
        std::vector<float>       clean(x.size()), which(model.materials.size(), 0.0f);
        which[0] = 1.0f;
        double     best = 1e9;
        const auto start = std::chrono::steady_clock::now();
        for (auto t = start; t - start < std::chrono::milliseconds(400);) {
            if (!RunOnce(s, x.data(), 1.0f, 0.5f, which, clean.data(), nullptr)) return 1e9;
            const auto now = std::chrono::steady_clock::now();
            best = std::min(best, std::chrono::duration<double>(now - t).count());
            t = now;
        }
        return best;
    }

    // One run; when the graphics card gives up (its memory is full, its driver restarted), the processor takes over.
    bool Run(const float* x, float sigma, float force, std::vector<float>& material, float* clean, std::string* why)
    {
        if (RunOnce(session, x, sigma, force, material, clean, on_card ? nullptr : why)) return true;
        if (!on_card) return false;
        on_card = false;
        api->ReleaseSession(session);
        session = nullptr;
        if (!Load(ModelFolder(), kProcessor, &session, why)) {
            Close();  // opened again by the next sound
            return false;
        }
        return RunOnce(session, x, sigma, force, material, clean, why);
    }

    // False for the silence or the garbage a graphics card short of memory gives without an error.
    static bool Sounds(const float* clean)
    {
        double e = 0.0;
        for (int i = 0; i < kFootstepSamples; ++i) e += static_cast<double>(clean[i]) * clean[i];
        return std::isfinite(e) && e > 0.0;
    }

    bool RunOnce(OrtSession* s, const float* x, float sigma, float force, std::vector<float>& material, float* clean, std::string* why)
    {
        const int64_t signal[2] = {1, kFootstepSamples}, one[1] = {1}, mat[2] = {1, static_cast<int64_t>(material.size())};
        const char*   names[4] = {"x", "sigma", "force", "material"};
        const char*   out_name[1] = {"clean"};
        OrtValue*     in[4] = {};
        OrtValue*     out[1] = {};
        auto tensor = [&](float* data, size_t n, const int64_t* shape, size_t rank, OrtValue** v) {
            return Ok(api->CreateTensorWithDataAsOrtValue(memory, data, n * sizeof(float), shape, rank,
                                                          ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, v),
                      why);
        };
        const bool ok = tensor(const_cast<float*>(x), kFootstepSamples, signal, 2, &in[0]) && tensor(&sigma, 1, one, 1, &in[1]) &&
                        tensor(&force, 1, one, 1, &in[2]) && tensor(material.data(), material.size(), mat, 2, &in[3]) &&
                        tensor(clean, kFootstepSamples, signal, 2, &out[0]) &&
                        Ok(api->Run(s, nullptr, names, in, 4, out_name, 1, out), why);
        for (OrtValue* v : in)
            if (v) api->ReleaseValue(v);
        if (out[0]) api->ReleaseValue(out[0]);
        return ok && Sounds(clean);
    }
};
Network g_net;

}  // namespace

std::string GeneratedExamplePath(const std::string& gen)
{
    return (ModelFolder() / fs::u8path(gen + ".wav")).u8string();
}

bool GenerateSound(ReaProject* proj, const std::string& gen, double force, const std::function<void()>& tick, std::string* path,
                   std::string* why)
{
    static unsigned long long stopped = 0;  // the gesture the user stopped (Esc)
    std::string               none;
    if (!why) why = &none;
    if (BusyActive() && stopped == BusyGestureId()) {
        *why = "Stopped (Esc): Populate again makes the missing sounds";
        return false;
    }
    if (!g_net.Open(why)) return false;
    const int material = g_net.model.MaterialIndex(gen);
    if (material < 0) {
        *why = "The footstep model has no sound named " + gen;
        return false;
    }
    std::vector<float> which(g_net.model.materials.size(), 0.0f), sound;
    which[static_cast<size_t>(material)] = 1.0f;
    std::random_device rd;
    const uint64_t     seed = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    why->clear();
    const bool made = MakeFootstep(
        g_net.model, material, force, FootstepNoise(seed),
        [&](const float* x, float sigma, float* clean) { return g_net.Run(x, sigma, static_cast<float>(force), which, clean, why); },
        [&] {
            if (tick) tick();
            if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) == 0) return true;
            if (BusyActive()) stopped = BusyGestureId();
            *why = "Stopped (Esc): Populate again makes the missing sounds";
            return false;
        },
        &sound);
    if (!made) {
        if (why->empty()) *why = "The footstep could not be made";
        return false;
    }
    try {
        const std::string media = ProjectMediaFolder(proj);
        if (media.empty()) throw std::runtime_error("no media folder");
        const fs::path dir = fs::u8path(media);
        fs::create_directories(dir);
        char name[64];
        std::snprintf(name, sizeof name, "_%03d_%08x.wav", static_cast<int>(force * 100.0 + 0.5), static_cast<unsigned>(seed));
        const fs::path    file = dir / fs::u8path("Footstep_" + gen + name);
        const std::string bytes = FootstepWav(sound);
        std::ofstream     out(file, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (out.good()) {
            if (path) *path = file.u8string();
            return true;
        }
    } catch (...) {
    }
    *why = "Could not write the generated sound in the project's media folder";
    return false;
}

void QuitSoundGenerate() { g_net.Close(); }

}  // namespace rav

#endif  // _WIN32
