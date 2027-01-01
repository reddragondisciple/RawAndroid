#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "astro/raw_loader.h"
#include "astro/session.h"

namespace astro {

struct CalibrationOptions {
    std::string darkMode = "match"; // match | all | none
    std::string flatMode = "match"; // match | all | none
    std::string biasMode = "all";   // all | none
    bool hotPixels = true;
    int downsample = 1;             // 1 = full resolution, 2 = Bayer-preserving 2x bin
    int maxCalibFrames = 0;         // 0 = use all matching frames; >0 caps bias/dark/flat
    bool clippedMasters = false;    // two-pass sigma-clipped bias/dark/flat masters (Ultra)
    const std::atomic<bool>* cancel = nullptr; // optional cooperative cancellation
    std::string cacheDir;           // directory for calibrated u16 frames
};

struct CalibratedSet {
    int width = 0, height = 0;
    CfaPattern cfa;
    RawInfo refInfo;                    // metadata of the first light frame
    std::vector<int> lightFrameIndices; // indices into Session::frames
    std::vector<std::string> files;     // calibrated u16 cache file per light frame
    bool usedBias = false, usedDark = false, usedFlat = false;
    int nBias = 0, nDark = 0, nFlat = 0;
    int nHotPixels = 0;
    std::string summary;
};

// Calibrates light frames at CFA level:
//   master bias/dark/flat -> (light - dark [or bias]) / flat -> hot-pixel fix
// Results are written to cacheDir as headerless uint16 normalized frames
// (1.0 = kNormScale, kInvalidU16 = no data).
bool calibrateLights(const Session& session, const std::vector<int>& lightIndices,
                     const CalibrationOptions& opts, CalibratedSet& out, std::string& err,
                     const std::function<void(int, int)>& progress = {});

}  // namespace astro
