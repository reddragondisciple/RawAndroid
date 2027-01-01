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
    int scale = 1;            // 1 = native canvas resolution, 2 = 2x super-resolution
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

// Normalizes GPU/CPU accumulation planes (sums and weights per channel) into
// a finished RGB drizzle result, fills holes and computes statistics.
void finalizeDrizzlePlanes(int outW, int outH, const float* sumR, const float* sumG, const float* sumB,
                           const float* wR, const float* wG, const float* wB, DrizzleResult& out);

// Strip-based accumulation support for backends limited by
// maxStorageBufferRange / GL_MAX_SHADER_STORAGE_BLOCK_SIZE: normalize one
// horizontal strip of sum/weight planes into out.rgb (allocated on first
// call) and accumulate hole/weight statistics; call finalizeDrizzleOutput once
// after all strips to compute fractions and diffuse-fill holes over the full
// image.
void normalizeDrizzleStrip(int outW, int outH, int y0, int stripH,
                           const float* sumR, const float* sumG, const float* sumB,
                           const float* wR, const float* wG, const float* wB,
                           DrizzleResult& out, long long& hR, long long& hG, long long& hB,
                           double& wsR, double& wsG, double& wsB);
void finalizeDrizzleOutput(int outW, int outH, DrizzleResult& out,
                           long long hR, long long hG, long long hB,
                           double wsR, double wsG, double wsB);

// Optional GPU backends (fall back to CPU when unavailable).
bool stackFramesDrizzleVulkan(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                              const CfaPattern& cfa, const DrizzleParams& params,
                              DrizzleResult& out, std::string& err,
                              const std::function<void(const DrizzleProgress&)>& progress = {});
bool stackFramesDrizzleGles(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                            const CfaPattern& cfa, const DrizzleParams& params,
                            DrizzleResult& out, std::string& err,
                            const std::function<void(const DrizzleProgress&)>& progress = {});

}  // namespace astro
