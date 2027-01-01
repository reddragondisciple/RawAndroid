#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "astro/canvas.h"
#include "astro/types.h"

namespace astro {

enum class StackMethod { Mean, Median, SigmaClip };

// Compute backend for stacking. Vulkan Compute is the primary GPU path,
// OpenGL ES 3.1 Compute is the reserve path, CPU is always available.
enum class ComputeBackend { Auto, CPU, Vulkan, OpenGLES };

const char* backendToString(ComputeBackend b);
const char* backendDisplayName(ComputeBackend b);

struct StackParams {
    StackMethod method = StackMethod::SigmaClip;
    double kappa = 2.5;
    int iterations = 1;
    int stripHeight = 0; // 0 = auto
    int threads = 0;     // 0 = hardware concurrency
    int pauseMs = 0;     // optional pause between frames/strips (thermal throttling)
    const std::atomic<bool>* cancel = nullptr; // optional cooperative cancellation
    ComputeBackend backend = ComputeBackend::Auto;
};

struct StackFrame {
    std::string calibratedPath; // headerless uint16 cache frame
    int frameWidth = 0;
    int frameHeight = 0;
    Warp warp; // canvas -> frame
    float weight = 1.0f; // per-frame quality weight (used by drizzle)
};

struct StackResult {
    Canvas canvas;
    CfaPattern cfa;
    std::vector<float> master;    // linear, 1.0 = white; NaN where count == 0
    std::vector<uint16_t> counts; // number of valid samples per canvas pixel
    std::string backendUsed;      // cpu | vulkan | gles
    std::string backendInfo;      // device/driver or fallback note
};

struct StackProgress {
    int strip = 0;
    int strips = 0;
    double elapsedSec = 0.0;
};

// Canvas-first tiled stacking: every frame is warped directly onto the shared
// canvas (Bayer same-colour bilinear sampling), accumulated per strip and
// combined with mean / median / Winsorized sigma-clipping.
bool stackFrames(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                 const CfaPattern& cfa, const StackParams& params, StackResult& out,
                 std::string& err, const std::function<void(const StackProgress&)>& progress = {});

// Individual backends (exposed for tests and explicit selection).
bool stackFramesCpu(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                    const CfaPattern& cfa, const StackParams& params, StackResult& out,
                    std::string& err, const std::function<void(const StackProgress&)>& progress = {});
bool stackFramesVulkan(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                       const CfaPattern& cfa, const StackParams& params, StackResult& out,
                       std::string& err, const std::function<void(const StackProgress&)>& progress = {});
bool stackFramesGles(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                     const CfaPattern& cfa, const StackParams& params, StackResult& out,
                     std::string& err, const std::function<void(const StackProgress&)>& progress = {});

// Returns true when the backend is compiled in and its device/context can be
// initialized; info receives a human-readable device description or the
// reason of unavailability.
bool backendAvailable(ComputeBackend backend, std::string* info = nullptr);

}  // namespace astro
