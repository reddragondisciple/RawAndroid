#include "astro/image_io.h"

#include <cstdio>
#include <cstring>
#include <fstream>

namespace astro {

bool writePpm8(const std::string& path, const uint8_t* rgb, int w, int h, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for writing";
        return false;
    }
    f << "P6\n" << w << " " << h << "\n255\n";
    f.write(reinterpret_cast<const char*>(rgb), static_cast<std::streamsize>(w) * h * 3);
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool writePgm16(const std::string& path, const uint16_t* gray, int w, int h, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for writing";
        return false;
    }
    f << "P5\n" << w << " " << h << "\n65535\n";
    // PGM is big-endian by specification.
    std::vector<uint8_t> row(static_cast<size_t>(w) * 2);
    for (int y = 0; y < h; ++y) {
        const uint16_t* src = gray + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            row[x * 2] = static_cast<uint8_t>(src[x] >> 8);
            row[x * 2 + 1] = static_cast<uint8_t>(src[x] & 0xff);
        }
        f.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
    }
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

namespace {

struct TiffEntry {
    uint16_t tag;
    uint16_t type;   // 3 = SHORT, 4 = LONG, 5 = RATIONAL
    uint32_t count;
    uint32_t value;  // inline value or offset
};

void put16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xff));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
}

}  // namespace

bool writeTiff16(const std::string& path, const uint16_t* rgb, int w, int h, std::string& err) {
    if (w <= 0 || h <= 0) {
        err = "invalid image size";
        return false;
    }
    const uint32_t dataBytes = static_cast<uint32_t>(w) * static_cast<uint32_t>(h) * 6u;
    const uint16_t kEntries = 14;
    const uint32_t ifdOffset = 8;
    const uint32_t ifdSize = 2 + static_cast<uint32_t>(kEntries) * 12 + 4;
    uint32_t extra = ifdOffset + ifdSize; // 182

    // Extra blocks.
    const uint32_t bitsOffset = extra;        extra += 6;  // 3 shorts
    const uint32_t sampleFmtOffset = extra;   extra += 6;  // 3 shorts
    const uint32_t xResOffset = extra;        extra += 8;  // rational
    const uint32_t yResOffset = extra;        extra += 8;  // rational
    if (extra & 3u) extra += 4 - (extra & 3u);
    const uint32_t dataOffset = extra;

    std::vector<uint8_t> head;
    head.reserve(dataOffset);
    head.push_back('I'); head.push_back('I');
    put16(head, 42);
    put32(head, ifdOffset);
    put16(head, kEntries);

    auto entry = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t value) {
        put16(head, tag);
        put16(head, type);
        put32(head, count);
        put32(head, value);
    };
    entry(256, 4, 1, static_cast<uint32_t>(w));            // ImageWidth
    entry(257, 4, 1, static_cast<uint32_t>(h));            // ImageLength
    entry(258, 3, 3, bitsOffset);                          // BitsPerSample
    entry(259, 3, 1, 1);                                   // Compression = none
    entry(262, 3, 1, 2);                                   // RGB
    entry(273, 4, 1, dataOffset);                          // StripOffsets
    entry(277, 3, 1, 3);                                   // SamplesPerPixel
    entry(278, 4, 1, static_cast<uint32_t>(h));            // RowsPerStrip
    entry(279, 4, 1, dataBytes);                           // StripByteCounts
    entry(282, 5, 1, xResOffset);                          // XResolution
    entry(283, 5, 1, yResOffset);                          // YResolution
    entry(284, 3, 1, 1);                                   // PlanarConfiguration
    entry(296, 3, 1, 2);                                   // ResolutionUnit = inch
    entry(339, 3, 3, sampleFmtOffset);                     // SampleFormat = uint
    put32(head, 0);                                        // next IFD

    // Extra data.
    put16(head, 16); put16(head, 16); put16(head, 16);
    put16(head, 1); put16(head, 1); put16(head, 1);
    put32(head, 72); put32(head, 1);
    put32(head, 72); put32(head, 1);
    while (head.size() < dataOffset) head.push_back(0);

    std::ofstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for writing";
        return false;
    }
    f.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    // Little-endian 16-bit samples directly from memory.
    const size_t totalSamples = static_cast<size_t>(w) * h * 3;
    f.write(reinterpret_cast<const char*>(rgb), static_cast<std::streamsize>(totalSamples * 2));
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool writeFloat32(const std::string& path, const float* data, size_t count, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for writing";
        return false;
    }
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count * sizeof(float)));
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool readFloat32(const std::string& path, std::vector<float>& data, size_t count, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for reading";
        return false;
    }
    data.resize(count);
    f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(count * sizeof(float)));
    if (static_cast<size_t>(f.gcount()) != count * sizeof(float)) {
        err = "file truncated: " + path;
        return false;
    }
    return true;
}

bool writeUint16(const std::string& path, const uint16_t* data, size_t count, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for writing";
        return false;
    }
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count * sizeof(uint16_t)));
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool readUint16(const std::string& path, std::vector<uint16_t>& data, size_t count, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open " + path + " for reading";
        return false;
    }
    data.resize(count);
    f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(count * sizeof(uint16_t)));
    if (static_cast<size_t>(f.gcount()) != count * sizeof(uint16_t)) {
        err = "file truncated: " + path;
        return false;
    }
    return true;
}

}  // namespace astro
