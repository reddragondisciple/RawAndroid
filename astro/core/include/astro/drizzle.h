#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "astro/stack.h"
#include "astro/types.h"

namespace astro {

// Pull-based Bayer drizzle (scale 1x, square drop kernel of side pixfrac).
// Every frame contributes its raw R/G/B samples directly to a linear RGB
// master, preserving sub-pixel dithering info without a separate debayer step.
struct DrizzleParams {
    double pixfrac = 0.8;     // drop size in output pixels (0.1..0.95)
    double sigmaClip = 2.5;   // per-channel outlier clipping kappa (<=0 disables the second pass)
    int threads = 0;          // 0 = hardware concurrency (capped at 12)
    int stripHeight = 24;     // rows per worker accumulation buffer
    const std::atomic<bool>* cancel = nullptr;
};

struct DrizzleStats {
    int frames = 0;
    double holeFractionR = 0.0;
    double holeFractionG = 0.0;
    double holeFractionB = 0.0;
    double meanWeightR = 0.0;
    double meanWeightG = 0.0;
    double meanWeightB = 0.0;
    long long holesFilled = 0;
    long long clippedSamples = 0;
};

struct DrizzleResult {
    int width = 0;
    int height = 0;
    std::vector<float> rgb; // interleaved raw linear R,G,B, 1.0 = white
    DrizzleStats stats;
    std::string backend = "cpu-drizzle";
};

struct DrizzleProgress {
    int done = 0;
    int total = 0;
    double elapsedSec = 0.0;
};

bool stackFramesDrizzleCpu(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                           const CfaPattern& cfa, const DrizzleParams& params,
                           DrizzleResult& out, std::string& err,
                           const std::function<void(const DrizzleProgress&)>& progress = {});

}  // namespace astro
