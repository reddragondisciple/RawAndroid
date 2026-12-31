// Generated from astro/core/shaders/stack_gles.comp — do not edit.
#pragma once
static const char* const kStackGlesSrc = R"GLSL(
#version 310 es
// astro-core GPU stacking kernel (OpenGL ES 3.1 Compute, reserve backend).
// Mirrors shaders/stack.comp (Vulkan); keep both files in sync.
precision highp float;
precision highp int;
layout(local_size_x = 16, local_size_y = 16) in;

layout(std430, binding = 0) readonly buffer FrameBuf { uint v[]; } frameB;
layout(std430, binding = 1) buffer SumBuf { float v[]; } sumB;
layout(std430, binding = 2) buffer SumSqBuf { float v[]; } sumSqB;
layout(std430, binding = 3) buffer CountBuf { uint v[]; } countB;
layout(std430, binding = 4) buffer MeanBuf { float v[]; } meanB;
layout(std430, binding = 5) buffer SdBuf { float v[]; } sdB;
layout(std430, binding = 6) readonly buffer ParamsBuf {
    int canvasW, canvasH, frameW, frameH, degree, mode, doReset;
    float cx, cy, scale, kappa;
    float ax[10];
    float ay[10];
    int parityMap[4];
    int px[4];
    int py[4];
} P;

const uint INVALID_U16 = 65535u;
const float NORM_SCALE = 65534.0;

uint readU16(uint idx) {
    uint w = frameB.v[idx >> 1u];
    return (idx & 1u) == 0u ? (w & 0xFFFFu) : (w >> 16u);
}

// Same-colour Bayer bilinear sampling at full-res frame coordinates (sx, sy).
bool sampleAt(int x, int y, out float outVal) {
    outVal = 0.0;
    float sx, sy;
    if (P.degree == 0 && P.frameW == P.canvasW && P.frameH == P.canvasH) {
        // Identity fast path: copy the exact CFA sample (matches CPU memcpy,
        // including border pixels and isolated valid pixels near gaps).
        uint raw = readU16(uint(y) * uint(P.frameW) + uint(x));
        if (raw == INVALID_U16) return false;
        outVal = float(raw) * (1.0 / NORM_SCALE);
        return true;
    }
    if (P.degree == 0) {
        sx = float(x);
        sy = float(y);
    } else {
        float nx = (float(x) - P.cx) / P.scale;
        float ny = (float(y) - P.cy) / P.scale;
        float nx2 = nx * nx, ny2 = ny * ny, nxy = nx * ny;
        float t[10];
        t[0] = 1.0; t[1] = nx; t[2] = ny; t[3] = nx2; t[4] = nxy; t[5] = ny2;
        t[6] = nx2 * nx; t[7] = nx2 * ny; t[8] = nx * ny2; t[9] = ny2 * ny;
        int n = (P.degree == 1) ? 3 : ((P.degree == 2) ? 6 : 10);
        sx = 0.0; sy = 0.0;
        for (int i = 0; i < n; ++i) {
            sx += P.ax[i] * t[i];
            sy += P.ay[i] * t[i];
        }
    }
    if (!(sx == sx) || !(sy == sy)) return false;

    int ch = P.parityMap[((y & 1) << 1) | (x & 1)];
    int pxx = P.px[ch];
    int pyy = P.py[ch];
    float gx = (sx - float(pxx)) * 0.5;
    float gy = (sy - float(pyy)) * 0.5;
    float flx = floor(gx), fly = floor(gy);
    float fx = gx - flx, fy = gy - fly;
    int x0 = 2 * int(flx) + pxx;
    int x1 = x0 + 2;
    int y0 = 2 * int(fly) + pyy;
    int y1 = y0 + 2;
    if (x0 < 0 || y0 < 0 || x1 >= P.frameW || y1 >= P.frameH) return false;

    uint fw = uint(P.frameW);
    uint i00 = uint(y0) * fw + uint(x0);
    uint i10 = i00 + 2u;
    uint i01 = uint(y1) * fw + uint(x0);
    uint i11 = i01 + 2u;
    uint r00 = readU16(i00);
    uint r10 = readU16(i10);
    uint r01 = readU16(i01);
    uint r11 = readU16(i11);
    if (r00 == INVALID_U16 || r10 == INVALID_U16 || r01 == INVALID_U16 || r11 == INVALID_U16)
        return false;
    float top = float(r00) * (1.0 - fx) + float(r10) * fx;
    float bot = float(r01) * (1.0 - fx) + float(r11) * fx;
    float v = top * (1.0 - fy) + bot * fy;
    v = clamp(v, 0.0, NORM_SCALE);
    v = floor(v + 0.5);
    outVal = v * (1.0 / NORM_SCALE);
    return true;
}

void main() {
    int x = int(gl_GlobalInvocationID.x);
    int y = int(gl_GlobalInvocationID.y);
    if (x >= P.canvasW || y >= P.canvasH) return;
    uint idx = uint(y) * uint(P.canvasW) + uint(x);
    int mode = P.mode;

    if (mode == 0 || mode == 2) {
        float v;
        if (!sampleAt(x, y, v)) return;
        if (mode == 2) {
            float m = meanB.v[idx];
            float s = sdB.v[idx];
            if (s <= 1.0e8) {
                float d = v - m;
                if (d < -P.kappa * s || d > P.kappa * s) return;
            }
        }
        sumB.v[idx] += v;
        sumSqB.v[idx] += v * v;
        countB.v[idx] += 1u;
    } else if (mode == 1) {
        // Finalize raw statistics and reset accumulators for the clipped pass.
        uint n = countB.v[idx];
        if (n == 0u) {
            meanB.v[idx] = uintBitsToFloat(0x7fc00000u);
            sdB.v[idx] = 1.0e9;
        } else {
            float s = sumB.v[idx];
            float m = s / float(n);
            float sdv = 1.0e9;
            if (n >= 3u) {
                float var = (sumSqB.v[idx] - s * m) / float(n - 1u);
                if (var > 0.0) {
                    sdv = sqrt(var);
                    if (sdv <= 1.0e-9) sdv = 1.0e9;
                }
            }
            meanB.v[idx] = m;
            sdB.v[idx] = sdv;
        }
        sumB.v[idx] = 0.0;
        sumSqB.v[idx] = 0.0;
        countB.v[idx] = 0u;
    } else if (mode == 3) {
        // Finalize clipped statistics (keeps new mean/sd for the next
        // iteration or for the final master).
        uint n = countB.v[idx];
        if (n > 0u) {
            float s = sumB.v[idx];
            float m = s / float(n);
            float sdv = 1.0e9;
            if (n >= 3u) {
                float var = (sumSqB.v[idx] - s * m) / float(n - 1u);
                if (var > 0.0) {
                    sdv = sqrt(var);
                    if (sdv <= 1.0e-9) sdv = 1.0e9;
                }
            }
            meanB.v[idx] = m;
            sdB.v[idx] = sdv;
        }
        // If n == 0: leave the previous mean/sd untouched (raw mean when all
        // samples were clipped, NaN when there were no valid samples).
        if (P.doReset != 0) {
            sumB.v[idx] = 0.0;
            sumSqB.v[idx] = 0.0;
            countB.v[idx] = 0u;
        }
    } else if (mode == 4) {
        uint n = countB.v[idx];
        if (n == 0u) meanB.v[idx] = uintBitsToFloat(0x7fc00000u);
        else meanB.v[idx] = sumB.v[idx] / float(n);
    }
}

)GLSL";
