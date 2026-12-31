#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace astro {

// 8-bit binary PPM (P6), interleaved RGB.
bool writePpm8(const std::string& path, const uint8_t* rgb, int width, int height, std::string& err);

// 16-bit binary PGM (P5), single channel (useful for CFA masters).
bool writePgm16(const std::string& path, const uint16_t* gray, int width, int height, std::string& err);

// Uncompressed little-endian RGB TIFF, 16 bits per sample.
bool writeTiff16(const std::string& path, const uint16_t* rgb, int width, int height, std::string& err);

// Raw headerless float32 raster (row-major).
bool writeFloat32(const std::string& path, const float* data, size_t count, std::string& err);
bool readFloat32(const std::string& path, std::vector<float>& data, size_t count, std::string& err);

// Raw headerless uint16 raster (row-major).
bool writeUint16(const std::string& path, const uint16_t* data, size_t count, std::string& err);
bool readUint16(const std::string& path, std::vector<uint16_t>& data, size_t count, std::string& err);

}  // namespace astro
