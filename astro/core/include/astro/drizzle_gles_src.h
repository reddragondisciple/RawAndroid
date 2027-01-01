// Generated from astro/core/shaders/drizzle_gles.comp — do not edit.
#pragma once
static const char* const kDrizzleGlesSrc = R"GLSL(
#version 310 es
// astro-core GPU Bayer drizzle kernel (OpenGL ES 3.1 Compute): mirrored from
// drizzle.comp; one invocation per output pixel accumulates one frame's raw
// R/G/B deposits into 12 float planes (pass 1 sums/weights/squares, pass 2
// clipped sums/weights). Scale 1x or 2x, square drop with pixfrac.
precision highp float;
precision highp int;
layout(local_size_x = 16, local_size_y = 16) in;

layout(std430, binding = 0) readonly buffer FrameBuf { uint v[]; } frameB;
layout(std430, binding = 1) buffer P0 { float v[]; } p0;
layout(std430, binding = 2) buffer P1 { float v[]; } p1;
layout(std430, binding = 3) buffer P2 { float v[]; } p2;
layout(std430, binding = 4) buffer P3 { float v[]; } p3;
layout(std430, binding = 5) buffer P4 { float v[]; } p4;
layout(std430, binding = 7) buffer P5 { float v[]; } p5;
layout(std430, binding = 8) buffer P6 { float v[]; } p6;
layout(std430, binding = 9) buffer P7 { float v[]; } p7;
layout(std430, binding = 10) buffer P8 { float v[]; } p8;
layout(std430, binding = 11) buffer P9 { float v[]; } p9;
layout(std430, binding = 12) buffer P10 { float v[]; } p10;
layout(std430, binding = 13) buffer P11 { float v[]; } p11;
layout(std430, binding = 6) readonly buffer ParamsBuf {
    int canvasW, canvasH, frameW, frameH, degree, mode, doReset;
    float cx, cy, scale, kappa;
    float ax[10];
    float ay[10];
    int parityMap[4];
    int px[4];
    int py[4];
    float pixfrac;
    int drizzleScale;
    int rowOffset;
    int stripRows;
    float frameWeight;
} P;

const uint INVALID_U16 = 65535u;
const float NORM_SCALE = 65534.0;

uint readU16(uint idx) {
    uint w = frameB.v[idx >> 1u];
    return (idx & 1u) == 0u ? (w & 0xFFFFu) : (w >> 16u);
}

// Pass 1 (P.mode == 0): p0..p2 sums, p3..p5 weights, p6..p8 sum(w*v^2).
void addSamplePass1(int channel, int idx, float wgt, float val) {
    if (channel == 0) {
        p0.v[idx] += wgt * val;
        p3.v[idx] += wgt;
        p6.v[idx] += wgt * val * val;
    } else if (channel == 1) {
        p1.v[idx] += wgt * val;
        p4.v[idx] += wgt;
        p7.v[idx] += wgt * val * val;
    } else {
        p2.v[idx] += wgt * val;
        p5.v[idx] += wgt;
        p8.v[idx] += wgt * val * val;
    }
}

bool passesClip(int channel, int idx, float val) {
    float mu;
    float th;
    if (channel == 0) { mu = p0.v[idx]; th = p3.v[idx]; }
    else if (channel == 1) { mu = p1.v[idx]; th = p4.v[idx]; }
    else { mu = p2.v[idx]; th = p5.v[idx]; }
    if (!(mu == mu)) return false;
    if (th > 0.0 && abs(val - mu) > th) return false;
    return true;
}

// Pass 2 (P.mode == 1): p0..p2 means, p3..p5 thresholds; p6..p8 clipped sums,
// p9..p11 clipped weights.
void addSamplePass2(int channel, int idx, float wgt, float val) {
    if (channel == 0) {
        p6.v[idx] += wgt * val;
        p9.v[idx] += wgt;
    } else if (channel == 1) {
        p7.v[idx] += wgt * val;
        p10.v[idx] += wgt;
    } else {
        p8.v[idx] += wgt * val;
        p11.v[idx] += wgt;
    }
}

void deposit(int channel, int pxx, int pyy, float u, float v, float sx, float sy,
             float i00, float i01, float i10, float i11, float hw, float halfOut,
             float invScale, int outW, int outH, int idx) {
    int i = pxx + 2 * int(round((sx - float(pxx)) * 0.5));
    int j = pyy + 2 * int(round((sy - float(pyy)) * 0.5));
    if (i < 0 || j < 0 || i >= P.frameW || j >= P.frameH) return;
    uint raw = readU16(uint(j) * uint(P.frameW) + uint(i));
    if (raw == INVALID_U16) return;
    float ddx = float(i) - sx;
    float ddy = float(j) - sy;
    float U = u + i00 * ddx + i01 * ddy;
    float V = v + i10 * ddx + i11 * ddy;
    float ox = min(u + halfOut, U + hw) - max(u - halfOut, U - hw);
    if (ox <= 0.0) return;
    float oy = min(v + halfOut, V + hw) - max(v - halfOut, V - hw);
    if (oy <= 0.0) return;
    float wgt = ox * oy * P.frameWeight;
    float val = float(raw) * invScale;
    if (P.mode == 0) {
        addSamplePass1(channel, idx, wgt, val);
    } else {
        if (!passesClip(channel, idx, val)) return;
        addSamplePass2(channel, idx, wgt, val);
    }
}

void main() {
    int x = int(gl_GlobalInvocationID.x);
    int ly = int(gl_GlobalInvocationID.y);
    int y = P.rowOffset + ly;
    if (x >= P.canvasW || ly >= P.stripRows || y >= P.canvasH) return;
    int idx = ly * P.canvasW + x;
    float s = float(P.drizzleScale);
    float u = (float(x) + 0.5) / s - 0.5;
    float v = (float(y) + 0.5) / s - 0.5;

    float sx, sy, i00, i01, i10, i11;
    if (P.degree == 0) {
        sx = u; sy = v;
        i00 = 1.0; i01 = 0.0; i10 = 0.0; i11 = 1.0;
    } else {
        float nx = (u - P.cx) / P.scale;
        float ny = (v - P.cy) / P.scale;
        float nx2 = nx * nx, ny2 = ny * ny, nxy = nx * ny;
        float t[10];
        t[0] = 1.0; t[1] = nx; t[2] = ny; t[3] = nx2; t[4] = nxy; t[5] = ny2;
        t[6] = nx2 * nx; t[7] = nx2 * ny; t[8] = nx * ny2; t[9] = ny2 * ny;
        float dnx[10];
        dnx[0] = 0.0; dnx[1] = 1.0; dnx[2] = 0.0; dnx[3] = 2.0 * nx; dnx[4] = ny;
        dnx[5] = 0.0; dnx[6] = 3.0 * nx2; dnx[7] = 2.0 * nxy; dnx[8] = ny2; dnx[9] = 0.0;
        float dny[10];
        dny[0] = 0.0; dny[1] = 0.0; dny[2] = 1.0; dny[3] = 0.0; dny[4] = nx;
        dny[5] = 2.0 * ny; dny[6] = 0.0; dny[7] = nx2; dny[8] = 2.0 * nxy; dny[9] = 3.0 * ny2;
        int n = (P.degree == 1) ? 3 : ((P.degree == 2) ? 6 : 10);
        sx = 0.0; sy = 0.0;
        float dxn = 0.0, dyn = 0.0, dxm = 0.0, dym = 0.0;
        for (int k = 0; k < n; ++k) {
            sx += P.ax[k] * t[k];
            sy += P.ay[k] * t[k];
            dxn += P.ax[k] * dnx[k];
            dyn += P.ay[k] * dnx[k];
            dxm += P.ax[k] * dny[k];
            dym += P.ay[k] * dny[k];
        }
        float invScale = 1.0 / P.scale;
        float j00 = dxn * invScale, j01 = dxm * invScale;
        float j10 = dyn * invScale, j11 = dym * invScale;
        float det = j00 * j11 - j01 * j10;
        if (abs(det) < 1e-12) {
            i00 = 1.0; i01 = 0.0; i10 = 0.0; i11 = 1.0;
        } else {
            float invDet = 1.0 / det;
            i00 = j11 * invDet;
            i01 = -j01 * invDet;
            i10 = -j10 * invDet;
            i11 = j00 * invDet;
        }
    }
    if (!(sx == sx) || !(sy == sy)) return;
    float hw = 0.5 * P.pixfrac;
    float halfOut = 0.5 / s;
    float normInv = 1.0 / NORM_SCALE;
    deposit(0, P.px[0], P.py[0], u, v, sx, sy, i00, i01, i10, i11, hw, halfOut, normInv, P.canvasW, P.canvasH, idx);
    deposit(1, P.px[1], P.py[1], u, v, sx, sy, i00, i01, i10, i11, hw, halfOut, normInv, P.canvasW, P.canvasH, idx);
    deposit(1, P.px[3], P.py[3], u, v, sx, sy, i00, i01, i10, i11, hw, halfOut, normInv, P.canvasW, P.canvasH, idx);
    deposit(2, P.px[2], P.py[2], u, v, sx, sy, i00, i01, i10, i11, hw, halfOut, normInv, P.canvasW, P.canvasH, idx);
}

)GLSL";
