// Host-side harness to exercise the native pipeline on real RAW files.
// Build (host): g++ -O3 -std=c++17 tools/host_test.cpp app/src/main/cpp/pipeline.cpp -Ithird_party/libraw -lraw -o /tmp/opencode/host_test
// Usage: host_test <raw> <out.ppm> <preview|full> [maxSize] [14 params...]
#include <libraw/libraw.h>

#include "../app/src/main/cpp/pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

static void writePpm(const char* path, const uint8_t* rgb, int w, int h) {
    FILE* f = fopen(path, "wb");
    if (!f) { perror("fopen"); return; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    fwrite(rgb, 1, static_cast<size_t>(w) * h * 3, f);
    fclose(f);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <raw> <out.ppm> <preview|full> [maxSize] [params...]\n", argv[0]);
        return 1;
    }
    const char* path = argv[1];
    const char* out = argv[2];
    const bool full = std::strcmp(argv[3], "full") == 0;
    int maxSize = argc > 4 ? std::atoi(argv[4]) : 0;
    EditParams p;
    if (argc > 5) {
        float v[14] = {0};
        for (int i = 0; i < 14 && 5 + i < argc; ++i) v[i] = std::strtof(argv[5 + i], nullptr);
        p.exposure = v[0]; p.temperature = v[1] > 1 ? v[1] : 5500; p.tint = v[2]; p.contrast = v[3];
        p.highlights = v[4]; p.shadows = v[5]; p.whites = v[6]; p.blacks = v[7];
        p.saturation = v[8]; p.vibrance = v[9]; p.sharpen = v[10]; p.nrLuma = v[11];
        p.nrChroma = v[12]; p.wbMode = static_cast<int>(std::lround(v[13]));
    }

    auto tAll = std::chrono::steady_clock::now();
    LibRaw raw;
    auto t0 = std::chrono::steady_clock::now();
    int ret = raw.open_file(path);
    if (ret != LIBRAW_SUCCESS) { fprintf(stderr, "open: %s\n", libraw_strerror(ret)); return 2; }
    ret = raw.unpack();
    if (ret != LIBRAW_SUCCESS) { fprintf(stderr, "unpack: %s\n", libraw_strerror(ret)); return 3; }
    printf("camera: %s %s | lens: %s | ISO %.0f | %.4f s | f/%.1f | %.0f mm\n",
           raw.imgdata.idata.make, raw.imgdata.idata.model, raw.imgdata.lens.Lens,
           raw.imgdata.other.iso_speed, raw.imgdata.other.shutter, raw.imgdata.other.aperture, raw.imgdata.other.focal_len);
    printf("raw %dx%d filters=%u flip=%d  unpack: %.0f ms\n", raw.imgdata.sizes.raw_width, raw.imgdata.sizes.raw_height,
           raw.imgdata.idata.filters, raw.imgdata.sizes.flip, msSince(t0));

    auto& P = raw.imgdata.params;
    P.output_color = 1; P.output_bps = 16; P.no_auto_bright = 1; P.use_camera_wb = 1;
    P.user_qual = 3; P.highlight = 2; P.use_fuji_rotate = 1; P.no_auto_scale = 0;
    if (!full && raw.imgdata.idata.filters == 9) P.user_qual = 1; // fast X-Trans preview
    bool bayer = raw.imgdata.idata.filters > 1000;
    if (const char* flipEnv = std::getenv("HOST_FLIP")) {
        P.user_flip = std::atoi(flipEnv);
        printf("user_flip=%d\n", P.user_flip);
    }
    raw.adjust_sizes_info_only();
    int fullW = raw.imgdata.sizes.iwidth, fullH = raw.imgdata.sizes.iheight;
    if (!full) {
        int pm = maxSize > 0 ? maxSize : 1600;
        P.half_size = (bayer && std::max(fullW, fullH) > pm * 2) ? 1 : 0;
    }
    t0 = std::chrono::steady_clock::now();
    ret = raw.dcraw_process();
    if (ret != LIBRAW_SUCCESS) { fprintf(stderr, "process: %s\n", libraw_strerror(ret)); return 4; }
    const double tProcess = msSince(t0);
    auto& S = raw.imgdata.sizes;
    LinearSource src{reinterpret_cast<const uint16_t*>(raw.imgdata.image), S.width, S.height, 4, S.flip};
    int fw, fh;
    orientedSize(src, fw, fh);
    printf("processed %dx%d (oriented %dx%d, full %dx%d, half=%d) in %.0f ms\n", S.width, S.height, fw, fh, fullW, fullH, P.half_size, tProcess);
    if (full) { fw = fullW; fh = fullH; }

    // preview extraction + auto info
    const int pm = 1600;
    const float pscale = std::min(1.0f, static_cast<float>(pm) / std::max(fullW, fullH));
    int pw = std::max(1, static_cast<int>(std::lround(fullW * pscale)));
    int ph = std::max(1, static_cast<int>(std::lround(fullH * pscale)));
    std::vector<uint16_t> preview(static_cast<size_t>(pw) * ph * 3);
    t0 = std::chrono::steady_clock::now();
    extractOrientedRgb(src, pw, ph, preview.data());
    float autoWb[3], autoEv;
    computeAutoWb(preview.data(), pw, ph, autoWb);
    const float baseGain = computeBaseGain(preview.data(), pw, ph);
    autoEv = std::clamp(computeAutoExposure(preview.data(), pw, ph) - std::log2(baseGain), -2.5f, 3.5f);
    printf("extract preview %dx%d: %.0f ms | autoWb %.3f %.3f %.3f | autoEv %.2f | baseGain %.2f\n", pw, ph, msSince(t0),
           autoWb[0], autoWb[1], autoWb[2], autoEv, baseGain);

    // render
    int outW = fw, outH = fh;
    if (!full) { outW = pw; outH = ph; }
    else if (maxSize > 0 && std::max(fw, fh) > maxSize) {
        float s = static_cast<float>(maxSize) / std::max(fw, fh);
        outW = std::max(1, static_cast<int>(std::lround(fw * s)));
        outH = std::max(1, static_cast<int>(std::lround(fh * s)));
    }
    std::vector<uint8_t> rgb(static_cast<size_t>(outW) * outH * 3);
    std::vector<int> hist(1024);
    t0 = std::chrono::steady_clock::now();
    if (full) {
        renderImage(src, outW, outH, p, autoWb, baseGain, rgb.data(), outW * 3, 3, nullptr);
    } else {
        LinearSource psrc{preview.data(), pw, ph, 3, 0};
        renderImage(psrc, outW, outH, p, autoWb, baseGain, rgb.data(), outW * 3, 3, hist.data());
    }
    const double tRender = msSince(t0);
    writePpm(out, rgb.data(), outW, outH);
    printf("rendered %dx%d in %.0f ms -> %s | total %.0f ms\n", outW, outH, tRender, out, msSince(tAll));
    if (!full) {
        long long r = 0, g = 0, b = 0;
        for (int i = 0; i < 256; ++i) { r += hist[i]; g += hist[256 + i]; b += hist[512 + i]; }
        printf("hist total r=%lld g=%lld b=%lld\n", r, g, b);
    }
    return 0;
}
