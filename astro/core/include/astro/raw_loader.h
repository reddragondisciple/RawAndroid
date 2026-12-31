#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "astro/types.h"

namespace astro {

// Metadata for one RAW file.
struct RawInfo {
    std::string path;
    std::string make, model, lens;
    float iso = 0;
    float exposure = 0;   // seconds
    float aperture = 0;
    float focal = 0;      // mm
    long long timestamp = 0;

    int width = 0, height = 0;       // visible frame after LibRaw crop (Bayer plane size)
    int rawWidth = 0, rawHeight = 0; // full raw frame (before crop)
    int flip = 0;                    // LibRaw orientation flags

    float whiteLevel = 0;   // white level after black subtraction (ADU)
    float baseBlack = 0;    // info only
    float preMul[4] = {1, 1, 1, 1}; // LibRaw pre_mul (as-shot WB)
    float camMul[4] = {1, 1, 1, 1};
    float rgbCam[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}; // camera RGB -> linear sRGB

    CfaPattern cfa;
    bool bayer = false;   // true for a 2x2 CFA we can process
    std::string error;
};

// Full Bayer CFA frame: raw sensor values with black level already subtracted
// (LibRaw raw2image + subtract_black), stored as uint16 in ADU.
struct CfaFrame {
    int width = 0, height = 0;
    CfaPattern cfa;
    float white = 1.0f; // ADU above black corresponding to nominal white
    std::vector<uint16_t> data; // row-major, width*height
    RawInfo info;
};

// Robust sampled statistics on normalized values (data / white).
struct FrameStats {
    double median = 0;
    double mean = 0;
    double p90 = 0;
    double p99 = 0;
    double p999 = 0;
    double mad = 0;
};

// Fast metadata read (LibRaw open_file only, no raw decode).
bool readRawInfoFast(const std::string& path, RawInfo& out, std::string& err);

// Full load of a Bayer CFA frame (open_file + unpack + raw2image + subtract_black).
bool loadCfaFrame(const std::string& path, CfaFrame& out, std::string& err);

FrameStats computeFrameStats(const CfaFrame& frame);

// Camera-style name: make + model (model kept as-is if it already starts with make).
std::string cameraName(const std::string& make, const std::string& model);

}  // namespace astro
