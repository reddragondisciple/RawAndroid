#pragma once

#include <string>
#include <vector>

#include "astro/types.h"

namespace astro {

struct DevelopOptions {
    std::string wb = "neutral";         // camera | neutral | none
    std::string demosaic = "bilinear"; // bilinear (MHC planned)
    std::string stretch = "auto";      // auto (asinh) | asinh | linear | mtf | ghs
    double asinhK = 15.0;
    double mtfMidtone = 0.35;          // midtone balance for stretch = "mtf" (0.02..0.95)
    double blackPoint = -1.0; // < 0: auto
    double whitePoint = -1.0; // < 0: auto
    int maxEdge = 0;          // 0 = full resolution; >0 downscale output to this long edge
    int finishThreads = 0;    // 0 = auto (parallel finishing bands; 1 = single-thread)
    bool removeGradient = false; // subtract smooth CFA background model (DBE) before levels
    // Finishing defaults tuned on M31 (calibrated astro stacks): edge-preserving
    // sky denoise, chroma denoise, masked galaxy detail enhancement and a mild
    // saturation lift. Set amounts to 0 (or saturation to 1) to disable.
    double sharpen = 2.0;        // fine unsharp mask amount on galaxy luminance (0 = off)
    double chromaDenoise = 1.0;  // chroma Gaussian denoise strength 0..1
    double lumaDenoise = 1.0;    // edge-preserving luma bilateral strength 0..1
    double sharpenWide = 0.35;   // medium-scale (2.5 px) unsharp amount
    double localContrast = 0.28; // large-scale local contrast amount
    double saturation = 1.15;    // chroma multiplier on the finished image
    double starSharpen = 0.4;    // fine unsharp amount on the star mask (sky)
    double maskSensitivity = 1.0; // galaxy mask sensitivity (thresholds scale by 1/sens)
    // Output pixels per pixel of the logical 1x master canvas. Used to keep
    // the physical scale of the chroma denoise independent of calibration
    // binning / drizzle scale / preview downscaling (1 = full-res 1x canvas,
    // 2 = full-res 2x drizzle canvas, ~0.27 = 1600 px preview of a 6024 px
    // canvas, 0.5 = 2x-binned fast master).
    double finishScale = 1.0;
    // Physical sigma (in logical 1x master pixels) of the gamma-space chroma
    // Gaussian; strong enough to suppress colour fringes/coloured star halos.
    double chromaSigma = 15.0;
    bool showMasks = false;      // render a mask overlay preview (green galaxy, blue stars)

    // Generalized Hyperbolic Stretch parameters (stretch == "ghs").
    // ghsD matches the PixInsight GHS "stretch factor" parameter (internal
    // hyperbolic D = exp(ghsD) - 1); ghsB > 0 is the local intensity/power.
    double ghsD = 1.5;
    double ghsB = 2.0;
    double ghsSp = 0.025; // symmetry point (0..1)
    double ghsLp = 0.0;  // shadow protection (<= SP)
    double ghsHp = 1.0;  // highlight protection (>= SP)

    // Spatial scale of the finishing kernels/masks relative to the default
    // 1x CFA master pixel grid. Set to 2 for full-resolution 2x drizzle
    // masters so denoise/detail/mask radii cover the same physical area.
    int kernelScale = 1;
};

struct DevelopResult {
    int width = 0, height = 0; // oriented dimensions
    std::vector<uint16_t> rgb16; // sRGB-encoded, interleaved RGB
    std::vector<uint8_t> rgb8;   // sRGB-encoded preview, interleaved RGB
    double blackPoint = 0;
    double whitePoint = 1;
    double asinhK = 15;
    double wbGains[3] = {1, 1, 1};
    double autoMedian = 0; // median luminance used for auto levels
    double autoSigma = 0;  // MAD-based sigma of luminance
};

// Develops a linear CFA master (float32, 1.0 = white, NaN = no data) into an
// sRGB image: white balance, MHC demosaic (with highlight recovery), colour
// matrix, optional DBE, background neutralization / auto levels, stretch
// (Asinh / MTF / GHS / linear), finishing (denoise + masked detail) and sRGB
// encoding.
bool developMaster(const std::vector<float>& master, int width, int height,
                   const CfaPattern& cfa, const float preMul[4], const float rgbCam[3][4],
                   int flip, const DevelopOptions& opts, DevelopResult& out, std::string& err);

// Develops a linear RGB drizzle master (interleaved raw linear R,G,B, 1.0 =
// white, no CFA) into sRGB using the same colour pipeline, DBE, stretches and
// finishing as developMaster; bypasses the demosaic step.
bool developMasterRgb(const std::vector<float>& rgbMaster, int width, int height,
                      const float preMul[4], const float rgbCam[3][4], int flip,
                      const DevelopOptions& opts, DevelopResult& out, std::string& err);

// Low-memory streaming develop directly into RGBA8 (interleaved R,G,B,A,
// top-left origin, orientation flip applied). Demosaics on the fly from the
// CFA master without allocating full-resolution RGB planes; honours
// opts.maxEdge for downscaled preview/export. Used by the Android JNI layer.
bool developMasterToRgba8(const std::vector<float>& master, int width, int height,
                          const CfaPattern& cfa, const float preMul[4], const float rgbCam[3][4],
                          int flip, const DevelopOptions& opts, std::vector<uint8_t>& rgba,
                          int& outWidth, int& outHeight, DevelopResult& info, std::string& err);

// Streaming 16-bit RGB develop (for 16-bit TIFF export in the app): same
// on-the-fly demosaic / DBE / stretch as developMasterToRgba8, output is
// interleaved RGB16 (sRGB encoded), row-major.
bool developMasterToRgb16(const std::vector<float>& master, int width, int height,
                          const CfaPattern& cfa, const float preMul[4], const float rgbCam[3][4],
                          int flip, const DevelopOptions& opts, std::vector<uint16_t>& rgb16,
                          int& outWidth, int& outHeight, DevelopResult& info, std::string& err);

// Low-memory streaming variants for RGB drizzle masters (preview RGBA8 and
// 16-bit TIFF export). Process sensor rows in a sliding window for the linear
// chroma denoise instead of allocating full-frame linear planes.
bool developMasterRgbToRgba8(const std::vector<float>& rgbMaster, int width, int height,
                             const float preMul[4], const float rgbCam[3][4], int flip,
                             const DevelopOptions& opts, std::vector<uint8_t>& rgba,
                             int& outWidth, int& outHeight, DevelopResult& info, std::string& err);
bool developMasterRgbToRgb16(const std::vector<float>& rgbMaster, int width, int height,
                             const float preMul[4], const float rgbCam[3][4], int flip,
                             const DevelopOptions& opts, std::vector<uint16_t>& rgb16,
                             int& outWidth, int& outHeight, DevelopResult& info, std::string& err);

}  // namespace astro
