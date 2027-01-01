#pragma once

#include <cstdint>
#include <cstring>

#include "astro/stack.h"

namespace astro {
namespace gpu {

constexpr int kLocalSizeX = 16;
constexpr int kLocalSizeY = 16;

// Layout must match the ParamsBuf block in shaders/stack.comp and
// shaders/stack_gles.comp (std430: all members 4-byte aligned).
struct StackParamsGpu {
    int32_t canvasW, canvasH, frameW, frameH, degree, mode, doReset;
    float cx, cy, scale, kappa;
    float ax[10];
    float ay[10];
    int32_t parityMap[4];
    int32_t px[4];
    int32_t py[4];
    float pixfrac;
    int32_t drizzleScale;
    int32_t rowOffset;
    int32_t stripRows;
    float frameWeight;
};

static_assert(sizeof(StackParamsGpu) == 7 * 4 + 4 * 4 + 80 + 48 + 20, "unexpected StackParamsGpu layout");
static_assert(sizeof(StackParamsGpu) == 192, "StackParamsGpu must be tightly packed");

// Shader modes (see stack.comp).
enum : int {
    kModeAccumulateRaw = 0,
    kModeFinalizeRaw = 1,
    kModeAccumulateClipped = 2,
    kModeFinalizeClipped = 3,
    kModeFinalizeMean = 4,
};

inline void fillParams(StackParamsGpu& p, int canvasW, int canvasH, const StackFrame& sf,
                       const CfaPattern& cfa, int mode, int doReset, double kappa) {
    std::memset(&p, 0, sizeof(p));
    p.canvasW = canvasW;
    p.canvasH = canvasH;
    p.frameW = sf.frameWidth;
    p.frameH = sf.frameHeight;
    p.degree = sf.warp.degree;
    p.mode = mode;
    p.doReset = doReset;
    p.cx = static_cast<float>(sf.warp.cx);
    p.cy = static_cast<float>(sf.warp.cy);
    p.scale = static_cast<float>(sf.warp.scale);
    p.kappa = static_cast<float>(kappa);
    p.pixfrac = 0.0f;
    p.drizzleScale = 1;
    p.rowOffset = 0;
    p.stripRows = canvasH;
    p.frameWeight = 1.0f;
    for (int i = 0; i < 10; ++i) {
        p.ax[i] = static_cast<float>(sf.warp.ax[i]);
        p.ay[i] = static_cast<float>(sf.warp.ay[i]);
    }
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            p.parityMap[(y << 1) | x] = cfa.channel(x, y);
    for (int ch = 0; ch < 4; ++ch) {
        int px = 0, py = 0;
        cfa.parityForChannel(ch, px, py);
        p.px[ch] = px;
        p.py[ch] = py;
    }
}

inline size_t frameByteSize(int fw, int fh) {
    // uint16 samples, padded to a 4-byte boundary so the shader can read u16
    // values through a uint SSBO.
    const size_t bytes = static_cast<size_t>(fw) * static_cast<size_t>(fh) * 2u;
    return (bytes + 3u) & ~static_cast<size_t>(3u);
}

}  // namespace gpu

// Backend probes implemented in stack_vulkan.cpp / stack_gles.cpp (stubs when
// the backend is not compiled in).
bool vulkanBackendProbe(std::string* info);
bool glesBackendProbe(std::string* info);

}  // namespace astro
