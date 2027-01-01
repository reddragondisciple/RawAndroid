#pragma once

#include <string>
#include <vector>

#include "astro/canvas.h"
#include "astro/types.h"

namespace astro {

struct Star {
    double x = 0;     // full-res frame coordinates (pixel centers at integers)
    double y = 0;
    double flux = 0;  // background-subtracted flux in detection window
    double peak = 0;  // peak value in smoothed green image
    bool saturated = false; // clipped core: centroid may be biased, prefer unsaturated stars
    float rawPeak = 0;      // max raw green sample in centroid window (normalized to 1.0 = white)
};

struct StarDetectParams {
    int maxStars = 4000;
    double sigmaThreshold = 5.0;
    int border = 6; // in half-resolution pixels
};

// Detects stars on the green CFA channels of a calibrated frame (uint16 with
// kInvalidU16 sentinel, normalized so 1.0 = kNormScale).
std::vector<Star> detectStars(const uint16_t* cfa, int width, int height,
                              const CfaPattern& pattern,
                              const StarDetectParams& params = StarDetectParams{});

struct RegistrationResult {
    bool ok = false;
    std::string method = "none"; // "similarity", "poly2", "poly3"
    Warp warp;                   // canvas (reference) -> frame
    int inliers = 0;
    int checked = 0;
    double rms = 0.0;
    std::string message;
};

// Registers a frame to the reference (canvas) using star triangles + RANSAC
// and least-squares fitting. degreeRequested: 1 = similarity only (default),
// 2 or 3 additionally try a polynomial warp fitted on inlier star pairs.
RegistrationResult registerStars(const std::vector<Star>& refStars,
                                 const std::vector<Star>& frameStars,
                                 int canvasW, int canvasH,
                                 int degreeRequested = 1,
                                 double tolPx = 3.0);

// Frame quality scoring used by the Ultra profile:
// weight in [0.05, 1.0] from inlier fraction and registration RMS (before
// normalization to mean 1 within a light group), and an outlier gate relative
// to the group's median inlier count / RMS.
double frameQualityWeight(int inliers, int checked, double rms);
bool frameQualityOutlier(int inliers, int checked, double rms,
                         double medianInliers, double medianRms);

}  // namespace astro
