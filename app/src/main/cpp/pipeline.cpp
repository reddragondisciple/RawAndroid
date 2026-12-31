#include "pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float clamp01(float v) { return clampf(v, 0.0f, 1.0f); }
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------------------------------------------------------------------------
// Colour space helpers
// ---------------------------------------------------------------------------

// Black-body approximation (Tanner Helland) in [0,1] RGB, used for the
// temperature slider. The neutral point is 5500 K.
void blackbodyRgb(float kelvin, float rgb[3]) {
    const float t = clampf(kelvin, 1000.0f, 40000.0f) / 100.0f;
    float r, g, b;
    if (t <= 66.0f) {
        r = 255.0f;
        g = 99.4708025861f * std::log(t) - 161.1195681661f;
    } else {
        r = 329.698727446f * std::pow(t - 60.0f, -0.1332047592f);
        g = 288.1221695283f * std::pow(t - 60.0f, -0.0755148492f);
    }
    if (t >= 66.0f) {
        b = 255.0f;
    } else if (t <= 19.0f) {
        b = 0.0f;
    } else {
        b = 138.5177312231f * std::log(t - 10.0f) - 305.0447927307f;
    }
    rgb[0] = clampf(r, 0.0f, 255.0f) / 255.0f;
    rgb[1] = clampf(g, 0.0f, 255.0f) / 255.0f;
    rgb[2] = clampf(b, 0.0f, 255.0f) / 255.0f;
}

const std::array<float, 16385>& srgbLut() {
    static const std::array<float, 16385> lut = [] {
        std::array<float, 16385> a{};
        for (int i = 0; i <= 16384; ++i) {
            const float x = static_cast<float>(i) / 16384.0f;
            a[i] = (x <= 0.0031308f) ? 12.92f * x : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
        }
        return a;
    }();
    return lut;
}

inline float srgbEncode(float x, const std::array<float, 16385>& lut) {
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    const float f = x * 16384.0f;
    const int idx = static_cast<int>(f);
    const float frac = f - static_cast<float>(idx);
    return lut[idx] + (lut[idx + 1] - lut[idx]) * frac;
}

// Soft highlight shoulder: values up to 0.8 stay linear, above that they roll
// off smoothly towards 1.0 instead of hard-clipping.
inline float softClip(float x) {
    if (x <= 0.0f) return 0.0f;
    constexpr float knee = 0.8f;
    if (x <= knee) return x;
    return knee + (1.0f - knee) * (1.0f - std::exp(-(x - knee) / (1.0f - knee)));
}

// ---------------------------------------------------------------------------
// Pixel access
// ---------------------------------------------------------------------------

inline void storedPixel(const LinearSource& s, int sx, int sy, uint16_t& r, uint16_t& g, uint16_t& b) {
    const uint16_t* p = s.data + (static_cast<size_t>(sy) * s.w + sx) * s.channels;
    r = p[0];
    g = p[1];
    b = p[2];
}

// Maps oriented output coordinates to stored coordinates and reads the pixel.
inline void orientedPixel(const LinearSource& s, int ox, int oy, uint16_t& r, uint16_t& g, uint16_t& b) {
    int sx, sy;
    if (s.flip & 4) {
        sx = oy;
        sy = ox;
    } else {
        sx = ox;
        sy = oy;
    }
    if (s.flip & 2) sy = s.h - 1 - sy;
    if (s.flip & 1) sx = s.w - 1 - sx;
    storedPixel(s, sx, sy, r, g, b);
}

// ---------------------------------------------------------------------------
// Filtering helpers
// ---------------------------------------------------------------------------

// Separable box blur, radius 1..3, in place. `tmp` must have the same size.
void boxBlurInPlace(float* src, float* tmp, int w, int h, int radius) {
    const float inv = 1.0f / static_cast<float>(2 * radius + 1);
    // horizontal pass: src -> tmp
    for (int y = 0; y < h; ++y) {
        const float* s = src + static_cast<size_t>(y) * w;
        float* t = tmp + static_cast<size_t>(y) * w;
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k) sum += s[clampi(k, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            t[x] = sum * inv;
            sum += s[std::min(w - 1, x + radius + 1)] - s[std::max(0, x - radius)];
        }
    }
    // vertical pass: tmp -> src
    for (int x = 0; x < w; ++x) {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k) sum += tmp[static_cast<size_t>(clampi(k, 0, h - 1)) * w + x];
        for (int y = 0; y < h; ++y) {
            src[static_cast<size_t>(y) * w + x] = sum * inv;
            sum += tmp[static_cast<size_t>(std::min(h - 1, y + radius + 1)) * w + x] -
                   tmp[static_cast<size_t>(std::max(0, y - radius)) * w + x];
        }
    }
}

// Chroma noise reduction: blur the colour-difference channels, keep luminance.
void applyChromaNr(float* R, float* G, float* B, int w, int h, float strength,
                   std::vector<float>& Y, std::vector<float>& Cb, std::vector<float>& Cr,
                   std::vector<float>& tmp) {
    const int radius = clampi(1 + static_cast<int>(std::lround(strength * 2.0f)), 1, 3);
    const size_t n = static_cast<size_t>(w) * h;
    Y.resize(n);
    Cb.resize(n);
    Cr.resize(n);
    tmp.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float y = 0.2126f * R[i] + 0.7152f * G[i] + 0.0722f * B[i];
        Y[i] = y;
        Cb[i] = B[i] - y;
        Cr[i] = R[i] - y;
    }
    boxBlurInPlace(Cb.data(), tmp.data(), w, h, radius);
    boxBlurInPlace(Cr.data(), tmp.data(), w, h, radius);
    for (size_t i = 0; i < n; ++i) {
        const float y = Y[i];
        const float r = y + Cr[i];
        const float b = y + Cb[i];
        const float g = (y - 0.2126f * r - 0.0722f * b) * (1.0f / 0.7152f);
        R[i] = r;
        G[i] = g;
        B[i] = b;
    }
}

// Edge-preserving luminance noise reduction (bilateral filter on luma).
void applyLumaNr(float* R, float* G, float* B, int w, int h, float strength,
                 std::vector<float>& Y) {
    const size_t n = static_cast<size_t>(w) * h;
    Y.resize(n);
    for (size_t i = 0; i < n; ++i) Y[i] = 0.2126f * R[i] + 0.7152f * G[i] + 0.0722f * B[i];

    const int rad = strength < 0.55f ? 1 : 2;
    const float sigma = 0.012f + 0.09f * strength;
    const float inv2s2 = 1.0f / (2.0f * sigma * sigma);
    constexpr int LUTN = 1024;
    float rangeLut[LUTN + 1];
    for (int k = 0; k <= LUTN; ++k) {
        const float d = static_cast<float>(k) / LUTN;
        rangeLut[k] = std::exp(-d * d * inv2s2);
    }
    float spatial[5][5];
    const float sigS = (rad == 1) ? 0.8f : 1.2f;
    float ssum = 0.0f;
    for (int dy = -rad; dy <= rad; ++dy) {
        for (int dx = -rad; dx <= rad; ++dx) {
            const float wgt = std::exp(-static_cast<float>(dx * dx + dy * dy) / (2.0f * sigS * sigS));
            spatial[dy + rad][dx + rad] = wgt;
            ssum += wgt;
        }
    }
    const float invS = 1.0f / ssum;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * w + x;
            const float yc = Y[i];
            float sum = 0.0f, wsum = 0.0f;
            for (int dy = -rad; dy <= rad; ++dy) {
                const int yy = clampi(y + dy, 0, h - 1);
                const float* row = Y.data() + static_cast<size_t>(yy) * w;
                const float* sp = spatial[dy + rad];
                for (int dx = -rad; dx <= rad; ++dx) {
                    const int xx = clampi(x + dx, 0, w - 1);
                    const float yn = row[xx];
                    const float d = std::fabs(yn - yc);
                    int idx = static_cast<int>(d * LUTN);
                    if (idx > LUTN) idx = LUTN;
                    const float wgt = sp[dx + rad] * invS * rangeLut[idx];
                    sum += yn * wgt;
                    wsum += wgt;
                }
            }
            const float delta = sum / wsum - yc;
            R[i] += delta;
            G[i] += delta;
            B[i] += delta;
        }
    }
}

// Tone mapping + saturation/vibrance in the perceptual domain.
void applyToneAndColor(float* R, float* G, float* B, int w, int h, const EditParams& p) {
    const float blackPoint = -clampf(p.blacks / 100.0f, -1.0f, 1.0f) * 0.2f;
    const float whitePoint = 1.0f - clampf(p.whites / 100.0f, -1.0f, 1.0f) * 0.2f;
    const float range = 1.0f / (whitePoint - blackPoint);
    const float shadowsAmt = clampf(p.shadows / 100.0f, -1.0f, 1.0f) * 0.25f;
    const float highlightsAmt = clampf(p.highlights / 100.0f, -1.0f, 1.0f) * 0.25f;
    const float contrastAmt = clampf(p.contrast / 100.0f, -1.0f, 1.0f) * 0.9f;
    const float satFactor = 1.0f + clampf(p.saturation / 100.0f, -1.0f, 1.0f);
    const float vib = clampf(p.vibrance / 100.0f, -1.0f, 1.0f);

    const bool hasTone = std::fabs(p.blacks) > 0.01f || std::fabs(p.whites) > 0.01f ||
                         std::fabs(p.shadows) > 0.01f || std::fabs(p.highlights) > 0.01f ||
                         std::fabs(p.contrast) > 0.01f;
    const bool hasColor = std::fabs(p.saturation) > 0.01f || std::fabs(p.vibrance) > 0.01f;
    if (!hasTone && !hasColor) {
        for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
            R[i] = clamp01(R[i]);
            G[i] = clamp01(G[i]);
            B[i] = clamp01(B[i]);
        }
        return;
    }

    for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
        float r = clamp01(R[i]);
        float g = clamp01(G[i]);
        float b = clamp01(B[i]);
        float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;

        if (hasTone) {
            float t = clamp01((lum - blackPoint) * range);
            const float omt = 1.0f - t;
            t += shadowsAmt * omt * omt * omt;
            t += highlightsAmt * t * t * t;
            t = clamp01(t);
            t += contrastAmt * t * (1.0f - t) * (2.0f * t - 1.0f);
            t = clamp01(t);
            if (lum < 1e-4f) {
                r = g = b = t;
            } else {
                const float ratio = t / lum;
                r *= ratio;
                g *= ratio;
                b *= ratio;
            }
            lum = t;
        }

        if (hasColor) {
            r = lum + (r - lum) * satFactor;
            g = lum + (g - lum) * satFactor;
            b = lum + (b - lum) * satFactor;
            if (std::fabs(vib) > 0.01f) {
                const float mx = std::max(r, std::max(g, b));
                const float mn = std::min(r, std::min(g, b));
                const float chroma = mx > 1e-4f ? clamp01((mx - mn) / mx) : 0.0f;
                float vf;
                if (vib > 0.0f) {
                    const float k = 1.0f - chroma;
                    vf = 1.0f + vib * k * k * 1.2f;
                } else {
                    vf = 1.0f + vib * 0.8f;
                }
                r = lum + (r - lum) * vf;
                g = lum + (g - lum) * vf;
                b = lum + (b - lum) * vf;
            }
        }

        R[i] = clamp01(r);
        G[i] = clamp01(g);
        B[i] = clamp01(b);
    }
}

// Unsharp mask on luminance.
void applySharpen(float* R, float* G, float* B, int w, int h, float amountIn,
                  std::vector<float>& Y, std::vector<float>& tmp, std::vector<float>& blur) {
    const size_t n = static_cast<size_t>(w) * h;
    Y.resize(n);
    tmp.resize(n);
    blur.resize(n);
    for (size_t i = 0; i < n; ++i) Y[i] = 0.2126f * R[i] + 0.7152f * G[i] + 0.0722f * B[i];
    // horizontal 1-2-1
    for (int y = 0; y < h; ++y) {
        const float* s = Y.data() + static_cast<size_t>(y) * w;
        float* t = tmp.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            t[x] = 0.25f * (s[std::max(0, x - 1)] + 2.0f * s[x] + s[std::min(w - 1, x + 1)]);
        }
    }
    // vertical 1-2-1
    for (int y = 0; y < h; ++y) {
        const float* sm = tmp.data() + static_cast<size_t>(std::max(0, y - 1)) * w;
        const float* sc = tmp.data() + static_cast<size_t>(y) * w;
        const float* sp = tmp.data() + static_cast<size_t>(std::min(h - 1, y + 1)) * w;
        float* d = blur.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) d[x] = 0.25f * (sm[x] + 2.0f * sc[x] + sp[x]);
    }
    const float amount = clampf(amountIn / 100.0f, 0.0f, 1.0f) * 1.8f;
    constexpr float threshold = 0.003f;
    for (size_t i = 0; i < n; ++i) {
        float d = Y[i] - blur[i];
        const float ad = std::fabs(d);
        if (ad <= threshold) continue;
        d = std::copysign(ad - threshold, d) * amount;
        R[i] = clamp01(R[i] + d);
        G[i] = clamp01(G[i] + d);
        B[i] = clamp01(B[i] + d);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void orientedSize(const LinearSource& src, int& outW, int& outH) {
    if (src.flip & 4) {
        outW = src.h;
        outH = src.w;
    } else {
        outW = src.w;
        outH = src.h;
    }
}

void computeWbGains(const EditParams& p, const float autoWb[3], float outGains[3]) {
    if (p.wbMode == 2) {
        outGains[0] = outGains[1] = outGains[2] = 1.0f;
        return;
    }
    if (p.wbMode == 1) {
        outGains[0] = clampf(autoWb[0], 0.05f, 8.0f);
        outGains[1] = clampf(autoWb[1], 0.05f, 8.0f);
        outGains[2] = clampf(autoWb[2], 0.05f, 8.0f);
        return;
    }
    float ref[3], cur[3];
    blackbodyRgb(5500.0f, ref);
    blackbodyRgb(p.temperature, cur);
    const float greenNorm = ref[1] / std::max(cur[1], 1e-4f);
    float gr = (cur[0] / std::max(ref[0], 1e-4f)) * greenNorm;
    float gb = (cur[2] / std::max(ref[2], 1e-4f)) * greenNorm;
    const float tt = clampf(p.tint / 100.0f, -1.0f, 1.0f);
    const float tg = std::pow(2.0f, -tt * 0.5f);   // positive tint = magenta (less green)
    const float trb = std::pow(2.0f, tt * 0.12f);
    outGains[0] = clampf(gr * trb, 0.05f, 8.0f);
    outGains[1] = clampf(tg, 0.05f, 8.0f);
    outGains[2] = clampf(gb * trb, 0.05f, 8.0f);
}

void computeAutoWb(const uint16_t* rgb, int w, int h, float outGains[3]) {
    outGains[0] = outGains[1] = outGains[2] = 1.0f;
    if (!rgb || w <= 0 || h <= 0) return;
    const size_t total = static_cast<size_t>(w) * h;
    const size_t step = std::max<size_t>(1, total / 150000);
    double sum[3] = {0.0, 0.0, 0.0};
    long count = 0;
    for (size_t i = 0; i < total; i += step) {
        const uint16_t* px = rgb + i * 3;
        const float r = px[0] * (1.0f / 65535.0f);
        const float g = px[1] * (1.0f / 65535.0f);
        const float b = px[2] * (1.0f / 65535.0f);
        const float mx = std::max(r, std::max(g, b));
        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        if (mx > 0.95f || lum < 0.01f) continue;
        sum[0] += r;
        sum[1] += g;
        sum[2] += b;
        ++count;
    }
    if (count < 64) return;
    const double ar = sum[0] / count;
    const double ag = sum[1] / count;
    const double ab = sum[2] / count;
    if (ar < 1e-6 || ag < 1e-6 || ab < 1e-6) return;
    const double target = 0.2126 * ar + 0.7152 * ag + 0.0722 * ab;
    outGains[0] = static_cast<float>(clampf(static_cast<float>(target / ar), 0.25f, 4.0f));
    outGains[1] = static_cast<float>(clampf(static_cast<float>(target / ag), 0.25f, 4.0f));
    outGains[2] = static_cast<float>(clampf(static_cast<float>(target / ab), 0.25f, 4.0f));
}

float computeAutoExposure(const uint16_t* rgb, int w, int h) {
    if (!rgb || w <= 0 || h <= 0) return 0.0f;
    const size_t total = static_cast<size_t>(w) * h;
    const size_t step = std::max<size_t>(1, total / 100000);
    std::vector<float> lums;
    lums.reserve(total / step + 1);
    for (size_t i = 0; i < total; i += step) {
        const uint16_t* px = rgb + i * 3;
        const float r = px[0] * (1.0f / 65535.0f);
        const float g = px[1] * (1.0f / 65535.0f);
        const float b = px[2] * (1.0f / 65535.0f);
        const float mx = std::max(r, std::max(g, b));
        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        if (mx > 0.98f || lum < 0.003f) continue;
        lums.push_back(lum);
    }
    if (lums.size() < 64) return 0.0f;
    const size_t mid = lums.size() / 2;
    std::nth_element(lums.begin(), lums.begin() + mid, lums.end());
    const float median = std::max(lums[mid], 0.004f);
    return clampf(std::log2(0.18f / median), -2.5f, 3.5f);
}

float computeBaseGain(const uint16_t* rgb, int w, int h, float clipFraction) {
    if (!rgb || w <= 0 || h <= 0) return 1.0f;
    constexpr int BINS = 8192;
    std::vector<int> hist(3 * BINS, 0);
    const size_t total = static_cast<size_t>(w) * h;
    const size_t step = std::max<size_t>(1, total / 500000);
    long count = 0;
    for (size_t i = 0; i < total; i += step) {
        const uint16_t* px = rgb + i * 3;
        hist[px[0] >> 3] += 1;
        hist[BINS + (px[1] >> 3)] += 1;
        hist[2 * BINS + (px[2] >> 3)] += 1;
        ++count;
    }
    if (count < 64) return 1.0f;
    const long perc = std::max<long>(1, static_cast<long>(static_cast<float>(count) * clampf(clipFraction, 0.0001f, 0.2f)));
    int tWhite = 0;
    for (int c = 0; c < 3; ++c) {
        long cum = 0;
        int val = BINS;
        while (--val > 0) {
            cum += hist[c * BINS + val];
            if (cum > perc) break;
        }
        if (val > tWhite) tWhite = val;
    }
    if (tWhite < 64) tWhite = 64;  // avoid extreme amplification of nearly black frames
    // Linear value of bin `tWhite` is (tWhite * 8 + 4) in 16-bit units.
    const float white = static_cast<float>(tWhite * 8 + 4) / 65535.0f;
    return clampf(1.0f / white, 0.25f, 8.0f);
}

void extractOrientedRgb(const LinearSource& src, int outW, int outH, uint16_t* dstRgb) {
    int sw = 0, sh = 0;
    orientedSize(src, sw, sh);
    outW = std::min(outW, sw);
    outH = std::min(outH, sh);
    if (outW <= 0 || outH <= 0) return;

    const bool identity = (src.flip == 0 && outW == src.w && outH == src.h);
    if (identity) {
        for (int y = 0; y < outH; ++y) {
            const uint16_t* srow = src.data + static_cast<size_t>(y) * src.w * src.channels;
            uint16_t* drow = dstRgb + static_cast<size_t>(y) * outW * 3;
            if (src.channels == 3) {
                std::memcpy(drow, srow, static_cast<size_t>(outW) * 3 * sizeof(uint16_t));
            } else {
                for (int x = 0; x < outW; ++x) {
                    drow[x * 3 + 0] = srow[x * src.channels + 0];
                    drow[x * 3 + 1] = srow[x * src.channels + 1];
                    drow[x * 3 + 2] = srow[x * src.channels + 2];
                }
            }
        }
        return;
    }

    std::vector<int> xs0(outW), xs1(outW);
    for (int x = 0; x < outW; ++x) {
        int a = static_cast<int>(static_cast<int64_t>(x) * sw / outW);
        int b = static_cast<int>(static_cast<int64_t>(x + 1) * sw / outW);
        if (b <= a) b = a + 1;
        xs0[x] = a;
        xs1[x] = std::min(b, sw);
    }
    for (int y = 0; y < outH; ++y) {
        int a = static_cast<int>(static_cast<int64_t>(y) * sh / outH);
        int b = static_cast<int>(static_cast<int64_t>(y + 1) * sh / outH);
        if (b <= a) b = a + 1;
        b = std::min(b, sh);
        uint16_t* drow = dstRgb + static_cast<size_t>(y) * outW * 3;
        for (int x = 0; x < outW; ++x) {
            uint32_t ar = 0, ag = 0, ab = 0;
            int cnt = 0;
            for (int sy = a; sy < b; ++sy) {
                for (int sx = xs0[x]; sx < xs1[x]; ++sx) {
                    uint16_t r, g, bb;
                    orientedPixel(src, sx, sy, r, g, bb);
                    ar += r;
                    ag += g;
                    ab += bb;
                    ++cnt;
                }
            }
            if (cnt <= 0) cnt = 1;
            drow[x * 3 + 0] = static_cast<uint16_t>((ar + cnt / 2) / cnt);
            drow[x * 3 + 1] = static_cast<uint16_t>((ag + cnt / 2) / cnt);
            drow[x * 3 + 2] = static_cast<uint16_t>((ab + cnt / 2) / cnt);
        }
    }
}

void renderImage(const LinearSource& src, int outW, int outH, const EditParams& p,
                 const float autoWb[3], float baseGain, uint8_t* dst, int dstStride,
                 int dstChannels, int* histogram) {
    if (!src.data || !dst) return;
    int sw = 0, sh = 0;
    orientedSize(src, sw, sh);
    outW = std::min(outW, sw);
    outH = std::min(outH, sh);
    if (outW <= 0 || outH <= 0) return;

    float wb[3];
    computeWbGains(p, autoWb, wb);
    const float expGain = std::exp2(clampf(p.exposure, -6.0f, 6.0f)) * clampf(baseGain, 0.05f, 32.0f);
    const float gain[3] = {wb[0] * expGain, wb[1] * expGain, wb[2] * expGain};

    std::vector<int> xs0(outW), xs1(outW);
    const bool identity = (src.flip == 0 && outW == src.w && outH == src.h);
    if (!identity) {
        for (int x = 0; x < outW; ++x) {
            int a = static_cast<int>(static_cast<int64_t>(x) * sw / outW);
            int b = static_cast<int>(static_cast<int64_t>(x + 1) * sw / outW);
            if (b <= a) b = a + 1;
            xs0[x] = a;
            xs1[x] = std::min(b, sw);
        }
    }

    if (histogram) std::fill(histogram, histogram + 1024, 0);

    const auto& lut = srgbLut();
    constexpr int halo = 4;
    const int stripRows = (static_cast<int64_t>(outW) * outH <= 4000000) ? outH : 128;
    const int maxRows = std::min(outH, stripRows + 2 * halo);

    std::vector<float> R(static_cast<size_t>(maxRows) * outW);
    std::vector<float> G(static_cast<size_t>(maxRows) * outW);
    std::vector<float> B(static_cast<size_t>(maxRows) * outW);
    std::vector<float> T1, T2, T3, T4;

    const bool doChroma = p.nrChroma > 0.5f;
    const bool doLuma = p.nrLuma > 0.5f;
    const bool doSharpen = p.sharpen > 0.5f;

    auto loadRows = [&](int ys, int ye) {
        if (identity) {
            for (int y = ys; y < ye; ++y) {
                const uint16_t* row = src.data + static_cast<size_t>(y) * src.w * src.channels;
                const size_t base = static_cast<size_t>(y - ys) * outW;
                float* rp = R.data() + base;
                float* gp = G.data() + base;
                float* bp = B.data() + base;
                if (src.channels == 3) {
                    for (int x = 0; x < outW; ++x) {
                        rp[x] = row[x * 3 + 0] * (1.0f / 65535.0f);
                        gp[x] = row[x * 3 + 1] * (1.0f / 65535.0f);
                        bp[x] = row[x * 3 + 2] * (1.0f / 65535.0f);
                    }
                } else {
                    for (int x = 0; x < outW; ++x) {
                        const uint16_t* px = row + x * 4;
                        rp[x] = px[0] * (1.0f / 65535.0f);
                        gp[x] = px[1] * (1.0f / 65535.0f);
                        bp[x] = px[2] * (1.0f / 65535.0f);
                    }
                }
            }
            return;
        }
        for (int y = ys; y < ye; ++y) {
            int a = static_cast<int>(static_cast<int64_t>(y) * sh / outH);
            int b = static_cast<int>(static_cast<int64_t>(y + 1) * sh / outH);
            if (b <= a) b = a + 1;
            b = std::min(b, sh);
            const size_t base = static_cast<size_t>(y - ys) * outW;
            float* rp = R.data() + base;
            float* gp = G.data() + base;
            float* bp = B.data() + base;
            for (int x = 0; x < outW; ++x) {
                uint32_t ar = 0, ag = 0, ab = 0;
                int cnt = 0;
                for (int sy = a; sy < b; ++sy) {
                    for (int sx = xs0[x]; sx < xs1[x]; ++sx) {
                        uint16_t r, g, bb;
                        orientedPixel(src, sx, sy, r, g, bb);
                        ar += r;
                        ag += g;
                        ab += bb;
                        ++cnt;
                    }
                }
                const float inv = 1.0f / (static_cast<float>(cnt > 0 ? cnt : 1) * 65535.0f);
                rp[x] = ar * inv;
                gp[x] = ag * inv;
                bp[x] = ab * inv;
            }
        }
    };

    for (int y0 = 0; y0 < outH; y0 += stripRows) {
        const int y1 = std::min(outH, y0 + stripRows);
        const int ys = std::max(0, y0 - halo);
        const int ye = std::min(outH, y1 + halo);
        const int rows = ye - ys;
        const int w = outW;

        loadRows(ys, ye);

        // Stage A: white balance, exposure, highlight shoulder, sRGB encoding.
        for (size_t i = 0, n = static_cast<size_t>(rows) * w; i < n; ++i) {
            R[i] = srgbEncode(softClip(R[i] * gain[0]), lut);
            G[i] = srgbEncode(softClip(G[i] * gain[1]), lut);
            B[i] = srgbEncode(softClip(B[i] * gain[2]), lut);
        }

        // Stage B: noise reduction (perceptual domain).
        if (doChroma) {
            applyChromaNr(R.data(), G.data(), B.data(), w, rows, clamp01(p.nrChroma / 100.0f),
                          T1, T2, T3, T4);
        }
        if (doLuma) {
            applyLumaNr(R.data(), G.data(), B.data(), w, rows, clamp01(p.nrLuma / 100.0f), T1);
        }

        // Stage C: tone curve and colour adjustments.
        applyToneAndColor(R.data(), G.data(), B.data(), w, rows, p);

        // Stage D: sharpening.
        if (doSharpen) {
            applySharpen(R.data(), G.data(), B.data(), w, rows, p.sharpen, T1, T2, T3);
        }

        // Write the core rows.
        for (int y = y0; y < y1; ++y) {
            const size_t base = static_cast<size_t>(y - ys) * w;
            uint8_t* drow = dst + static_cast<size_t>(y) * dstStride;
            if (dstChannels == 4) {
                for (int x = 0; x < w; ++x) {
                    const size_t i = base + x;
                    int r8 = static_cast<int>(R[i] * 255.0f + 0.5f);
                    int g8 = static_cast<int>(G[i] * 255.0f + 0.5f);
                    int b8 = static_cast<int>(B[i] * 255.0f + 0.5f);
                    r8 = clampi(r8, 0, 255);
                    g8 = clampi(g8, 0, 255);
                    b8 = clampi(b8, 0, 255);
                    uint8_t* px = drow + x * 4;
                    px[0] = static_cast<uint8_t>(r8);
                    px[1] = static_cast<uint8_t>(g8);
                    px[2] = static_cast<uint8_t>(b8);
                    px[3] = 255;
                    if (histogram) {
                        const int l8 = (54 * r8 + 183 * g8 + 19 * b8) >> 8;
                        histogram[r8] += 1;
                        histogram[256 + g8] += 1;
                        histogram[512 + b8] += 1;
                        histogram[768 + l8] += 1;
                    }
                }
                continue;
            }
            for (int x = 0; x < w; ++x) {
                const size_t i = base + x;
                int r8 = static_cast<int>(R[i] * 255.0f + 0.5f);
                int g8 = static_cast<int>(G[i] * 255.0f + 0.5f);
                int b8 = static_cast<int>(B[i] * 255.0f + 0.5f);
                r8 = clampi(r8, 0, 255);
                g8 = clampi(g8, 0, 255);
                b8 = clampi(b8, 0, 255);
                drow[x * 3 + 0] = static_cast<uint8_t>(r8);
                drow[x * 3 + 1] = static_cast<uint8_t>(g8);
                drow[x * 3 + 2] = static_cast<uint8_t>(b8);
                if (histogram) {
                    const int l8 = (54 * r8 + 183 * g8 + 19 * b8) >> 8;
                    histogram[r8] += 1;
                    histogram[256 + g8] += 1;
                    histogram[512 + b8] += 1;
                    histogram[768 + l8] += 1;
                }
            }
        }
    }
}
