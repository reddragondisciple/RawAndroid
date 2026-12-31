// Post-processing pipeline for decoded linear RAW data.
// All adjustments are applied on a linear-sRGB 16-bit image produced by LibRaw
// (camera white balance + sRGB colour matrix, no gamma).
#pragma once

#include <cstddef>
#include <cstdint>

struct EditParams {
    float exposure = 0.0f;     // EV, -4..+4
    float temperature = 5500;  // Kelvin, 2000..12000 (5500 = neutral)
    float tint = 0.0f;         // -100..100 (positive = magenta)
    float contrast = 0.0f;     // -100..100
    float highlights = 0.0f;   // -100..100
    float shadows = 0.0f;      // -100..100
    float whites = 0.0f;       // -100..100
    float blacks = 0.0f;       // -100..100
    float saturation = 0.0f;   // -100..100
    float vibrance = 0.0f;     // -100..100
    float sharpen = 0.0f;      // 0..100
    float nrLuma = 0.0f;       // 0..100
    float nrChroma = 0.0f;     // 0..100
    int wbMode = 2;            // 0 = manual (temperature/tint), 1 = auto, 2 = as shot
};

// A view over linear 16-bit RGB(A) data. `w`/`h` are the stored (un-oriented)
// dimensions; `flip` follows LibRaw's sizes.flip convention (bit 2 = swap axes,
// bit 1 = vertical mirror, bit 0 = horizontal mirror).
struct LinearSource {
    const uint16_t* data = nullptr;
    int w = 0;
    int h = 0;
    int channels = 3;
    int flip = 0;
};

void orientedSize(const LinearSource& src, int& outW, int& outH);

// Relative RGB gains for the requested white-balance mode. `autoWb` is used
// when params.wbMode == 1.
void computeWbGains(const EditParams& params, const float autoWb[3], float outGains[3]);

// Gray-world white balance estimate for a linear RGB image (interleaved, 16-bit).
void computeAutoWb(const uint16_t* rgb, int w, int h, float outGains[3]);

// Exposure suggestion (EV) that moves the median luminance towards mid-grey.
float computeAutoExposure(const uint16_t* rgb, int w, int h);

// Baseline gain that maps the brightest `clipFraction` of pixels to white
// (dcraw-style auto-bright). Keeps default renderings properly exposed and is
// shared between preview and full-size export.
float computeBaseGain(const uint16_t* rgb, int w, int h, float clipFraction = 0.01f);

// Renders the source to packed 8-bit pixels with `dstChannels` = 3 (RGB) or
// 4 (RGBA with opaque alpha). `outW`/`outH` are oriented output dimensions and
// must not exceed the oriented source dimensions.
// `histogram`, when non-null, receives 4 x 256 counters (R, G, B, luminance).
void renderImage(const LinearSource& src, int outW, int outH, const EditParams& params,
                 const float autoWb[3], float baseGain, uint8_t* dst, int dstStride,
                 int dstChannels, int* histogram);

// Area-averaged extraction of an oriented RGB image (16-bit) from a source.
void extractOrientedRgb(const LinearSource& src, int outW, int outH, uint16_t* dstRgb);
