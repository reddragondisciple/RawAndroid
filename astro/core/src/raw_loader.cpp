#include "astro/raw_loader.h"

#include <libraw/libraw.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

namespace astro {

namespace {

std::string trim(const char* s) {
    if (!s) return {};
    std::string str(s);
    size_t a = str.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = str.find_last_not_of(" \t\r\n");
    return str.substr(a, b - a + 1);
}

int channelFromCdesc(const char* cdesc, int cidx) {
    char ch = cdesc ? cdesc[cidx] : '?';
    if (ch == 'R') return kRed;
    if (ch == 'B') return kBlue;
    if (ch == 'G') return (cidx == 3) ? kGreen2 : kGreen1;
    return kRed;
}

void fillBasicInfo(LibRaw& raw, RawInfo& out) {
    auto& id = raw.imgdata.idata;
    auto& o = raw.imgdata.other;
    out.make = trim(id.make);
    out.model = trim(id.model);
    out.lens = trim(raw.imgdata.lens.Lens);
    out.iso = o.iso_speed;
    out.exposure = o.shutter;
    out.aperture = o.aperture;
    out.focal = o.focal_len;
    out.timestamp = static_cast<long long>(o.timestamp);
}

// Opens a RAW through LibRaw. Android SAF descriptors are exposed as
// /proc/self/fd/N paths without a file extension; LibRaw's open_file relies on
// the extension for some formats, so such paths are read into memory and
// opened via open_buffer instead.
bool openRawFile(LibRaw& raw, const std::string& path, std::vector<uint8_t>& buffer, std::string& err) {
    if (path.rfind("/proc/self/fd/", 0) == 0) {
        // Read directly from the existing descriptor with pread(): reopening
        // /proc/self/fd/N would re-resolve the underlying FUSE path, which an
        // Android app is not allowed to do under scoped storage.
        const int fd = std::atoi(path.c_str() + 14);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0) {
            err = "cannot stat fd for " + path;
            return false;
        }
        if (st.st_size <= 0) {
            err = "empty RAW file (fd): " + path;
            return false;
        }
        const size_t size = static_cast<size_t>(st.st_size);
        buffer.resize(size);
        size_t off = 0;
        while (off < size) {
            const ssize_t n = ::pread(fd, buffer.data() + off, size - off, static_cast<off_t>(off));
            if (n <= 0) {
                err = "pread failed for " + path;
                return false;
            }
            off += static_cast<size_t>(n);
        }
        const int r = raw.open_buffer(buffer.data(), buffer.size());
        if (r != LIBRAW_SUCCESS) {
            err = std::string("open_buffer: ") + libraw_strerror(r);
            return false;
        }
        return true;
    }
    const int r = raw.open_file(path.c_str());
    if (r != LIBRAW_SUCCESS) {
        err = std::string("open_file: ") + libraw_strerror(r);
        return false;
    }
    return true;
}

}  // namespace

std::string cameraName(const std::string& make, const std::string& model) {
    if (make.empty()) return model;
    if (model.empty()) return make;
    if (model.rfind(make, 0) == 0) return model;
    return make + " " + model;
}

bool readRawInfoFast(const std::string& path, RawInfo& out, std::string& err) {
    out = RawInfo{};
    out.path = path;
    LibRaw raw;
    std::vector<uint8_t> buffer;
    if (!openRawFile(raw, path, buffer, err)) return false;
    try {
        fillBasicInfo(raw, out);
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    } catch (...) {
        err = "unknown error while reading metadata";
        return false;
    }
    return true;
}

bool loadCfaFrame(const std::string& path, CfaFrame& out, std::string& err) {
    out = CfaFrame{};
    out.info = RawInfo{};
    out.info.path = path;
    LibRaw raw;
    std::vector<uint8_t> buffer;
    if (!openRawFile(raw, path, buffer, err)) return false;
    try {
        int r = raw.unpack();
        if (r != LIBRAW_SUCCESS) {
            err = std::string("unpack: ") + libraw_strerror(r);
            return false;
        }
        RawInfo& info = out.info;
        fillBasicInfo(raw, info);
        auto& id = raw.imgdata.idata;
        auto& s = raw.imgdata.sizes;
        auto& c = raw.imgdata.color;

        info.width = s.width;
        info.height = s.height;
        info.rawWidth = s.raw_width;
        info.rawHeight = s.raw_height;
        info.flip = s.flip;
        info.baseBlack = static_cast<float>(c.black);
        for (int i = 0; i < 4; ++i) {
            info.preMul[i] = c.pre_mul[i];
            info.camMul[i] = c.cam_mul[i];
        }
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x) info.rgbCam[y][x] = c.rgb_cam[y][x];

        // Bayer only: filters > 1000 and not X-Trans (filters == 9).
        info.bayer = id.filters > 1000 && id.colors == 3 && id.cdesc[0] != '\0';
        if (!info.bayer) {
            err = std::string("unsupported sensor layout (filters=") + std::to_string(id.filters) +
                  ", colors=" + std::to_string(id.colors) + "); only Bayer CFA is supported in v1";
            return false;
        }
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                int cidx = raw.COLOR(y, x); // LibRaw: FC(row=y, col=x)
                info.cfa.p[y][x] = channelFromCdesc(id.cdesc, cidx);
            }
        }

        if (raw.raw2image() != LIBRAW_SUCCESS) {
            err = "raw2image failed";
            return false;
        }
        if (raw.subtract_black() != LIBRAW_SUCCESS) {
            err = "subtract_black failed";
            return false;
        }

        const int W = s.width, H = s.height;
        if (W <= 0 || H <= 0 || !raw.imgdata.image) {
            err = "empty image after raw2image";
            return false;
        }
        info.whiteLevel = static_cast<float>(raw.imgdata.color.maximum);
        if (info.whiteLevel <= 0) {
            err = "invalid white level";
            return false;
        }

        out.width = W;
        out.height = H;
        out.cfa = info.cfa;
        out.white = info.whiteLevel;
        out.data.resize(static_cast<size_t>(W) * H);
        const auto* img = raw.imgdata.image;
        for (size_t i = 0, n = static_cast<size_t>(W) * H; i < n; ++i) {
            // In a Bayer CFA only one of the 4 channels is populated.
            out.data[i] = static_cast<uint16_t>(img[i][0] | img[i][1] | img[i][2] | img[i][3]);
        }
        return true;
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    } catch (...) {
        err = "unknown error while decoding raw";
        return false;
    }
}

FrameStats computeFrameStats(const CfaFrame& frame) {
    FrameStats st;
    const size_t n = static_cast<size_t>(frame.width) * frame.height;
    if (n == 0 || frame.white <= 0) return st;
    const size_t step = std::max<size_t>(1, n / 400000);
    std::vector<float> v;
    v.reserve(n / step + 1);
    for (size_t i = 0; i < n; i += step) v.push_back(frame.data[i] / frame.white);
    std::vector<float> sorted = v;
    std::sort(sorted.begin(), sorted.end());
    auto pct = [&](double p) {
        size_t idx = static_cast<size_t>(p * static_cast<double>(sorted.size() - 1));
        return static_cast<double>(sorted[idx]);
    };
    st.median = pct(0.50);
    st.p90 = pct(0.90);
    st.p99 = pct(0.99);
    st.p999 = pct(0.999);
    double sum = 0;
    for (float x : v) sum += x;
    st.mean = sum / static_cast<double>(v.size());
    for (float& x : v) x = static_cast<float>(std::fabs(x - st.median));
    size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + mid, v.end());
    st.mad = v[mid];
    return st;
}

}  // namespace astro
