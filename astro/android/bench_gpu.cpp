// Standalone GPU stacking benchmark / self-test for host and Android (adb shell).
// Usage: astro-gpu-bench [workDir] [frames] [width height]
// Defaults: /data/local/tmp/astro_bench on Android, ./astro_bench on host; 8 frames; 6024x4024.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "astro/canvas.h"
#include "astro/stack.h"
#include "astro/types.h"

using namespace astro;

static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static uint32_t xorshift(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static bool ensureFrame(const std::string& path, int W, int H) {
    struct stat st;
    const size_t need = static_cast<size_t>(W) * H * 2;
    if (stat(path.c_str(), &st) == 0 && static_cast<size_t>(st.st_size) == need) return true;
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const int nStars = 700;
    std::vector<int> sx(nStars), sy(nStars), sa(nStars);
    uint32_t rng = 0x12345678u;
    for (int i = 0; i < nStars; ++i) {
        sx[i] = static_cast<int>(xorshift(rng) % static_cast<uint32_t>(W));
        sy[i] = static_cast<int>(xorshift(rng) % static_cast<uint32_t>(H));
        sa[i] = 2000 + static_cast<int>(xorshift(rng) % 50000u);
    }
    std::vector<uint16_t> row(W);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            double v = 1400.0 + 0.25 * x + 0.18 * y;
            for (int i = 0; i < nStars; ++i) {
                const int dx = x - sx[i], dy = y - sy[i];
                if (dx > -6 && dx < 6 && dy > -6 && dy < 6) {
                    const double d2 = dx * dx + dy * dy;
                    v += sa[i] * std::exp(-d2 / 5.0);
                }
            }
            v += static_cast<int>(xorshift(rng) & 0xFF) - 128;
            long iv = std::lround(v);
            if (iv < 0) iv = 0;
            if (iv > 65534) iv = 65534;
            row[x] = static_cast<uint16_t>(iv);
        }
        if (fwrite(row.data(), 2, static_cast<size_t>(W), f) != static_cast<size_t>(W)) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

static Warp simWarp(int cw, int ch, int fw, int fh, double tx, double ty, double angDeg) {
    // Canvas -> frame mapping: scale to frame size, rotate around centre, translate.
    Warp w = Warp::make(1, cw, ch);
    const double sx = static_cast<double>(fw) / cw;
    const double sy = static_cast<double>(fh) / ch;
    const double a = angDeg * M_PI / 180.0;
    const double c = std::cos(a), s = std::sin(a);
    // x = cx + tx + c*sx*(u-cx) - s*sy*(v-cy)
    // y = cy + ty + s*sx*(u-cx) + c*sy*(v-cy)
    w.ax[0] = w.cx + tx;
    w.ax[1] = c * sx * w.scale;
    w.ax[2] = -s * sy * w.scale;
    w.ay[0] = w.cy + ty;
    w.ay[1] = s * sx * w.scale;
    w.ay[2] = c * sy * w.scale;
    return w;
}

static void compare(const char* name, const StackResult& ref, const StackResult& got) {
    if (ref.master.size() != got.master.size()) {
        printf("  %s: SIZE MISMATCH\n", name);
        return;
    }
    size_t nanMis = 0, cntMis = 0;
    double maxD = 0, sumD = 0;
    size_t nD = 0, nValid = 0;
    for (size_t i = 0; i < ref.master.size(); ++i) {
        const bool rn = std::isnan(ref.master[i]), gn = std::isnan(got.master[i]);
        if (rn != gn) { ++nanMis; continue; }
        if (ref.counts[i] != got.counts[i]) ++cntMis;
        if (rn) continue;
        ++nValid;
        const double d = std::fabs(static_cast<double>(ref.master[i]) - static_cast<double>(got.master[i]));
        if (d > 0) { sumD += d; ++nD; }
        if (d > maxD) maxD = d;
    }
    printf("  %s: valid=%zu nanMismatch=%zu countMismatch=%zu maxDiff=%.3g meanDiff=%.3g\n", name, nValid,
           nanMis, cntMis, maxD, nD ? sumD / nD : 0.0);
}

int main(int argc, char** argv) {
    std::string dir = "/data/local/tmp/astro_bench";
    int nFrames = 8;
    int W = 6024, H = 4024;
    if (argc > 1) dir = argv[1];
    if (argc > 2) nFrames = std::atoi(argv[2]);
#ifdef __ANDROID__
    dir = "/data/local/tmp/astro_bench";
#endif
    if (argc > 3) W = std::atoi(argv[3]);
    if (argc > 4) H = std::atoi(argv[4]);
    mkdir(dir.c_str(), 0755);
    const std::string framePath = dir + "/frame_" + std::to_string(W) + "x" + std::to_string(H) + ".u16";
    if (!ensureFrame(framePath, W, H)) {
        printf("cannot create synthetic frame at %s\n", framePath.c_str());
        return 1;
    }
    printf("astro-gpu-bench: canvas %dx%d, %d frames, frame=%s\n", W, H, nFrames, framePath.c_str());
    for (auto b : {ComputeBackend::Auto, ComputeBackend::Vulkan, ComputeBackend::OpenGLES, ComputeBackend::CPU}) {
        std::string info;
        const bool av = backendAvailable(b, &info);
        printf("backendAvailable(%s)=%d info=%s\n", backendToString(b), static_cast<int>(av), info.c_str());
    }

    std::vector<StackFrame> frames;
    for (int i = 0; i < nFrames; ++i) {
        StackFrame sf;
        sf.calibratedPath = framePath;
        sf.frameWidth = W;
        sf.frameHeight = H;
        if (i == 0) {
            sf.warp = Warp::identity();
        } else {
            const double tx = 0.8 * ((i % 3) - 1);
            const double ty = 0.7 * (((i / 3) % 3) - 1);
            const double ang = 0.15 * ((i % 5) - 2);
            sf.warp = simWarp(W, H, W, H, tx, ty, ang);
        }
        frames.push_back(sf);
    }
    CfaPattern cfa;
    bool allOk = true;
    const StackMethod methods[3] = {StackMethod::Mean, StackMethod::SigmaClip, StackMethod::Median};
    const char* methodNames[3] = {"mean", "sigma", "median"};
    for (int methodIdx = 0; methodIdx < 3; ++methodIdx) {
        StackParams p;
        p.method = methods[methodIdx];
        p.kappa = 2.5;
        p.iterations = 1;
        p.backend = ComputeBackend::CPU;
        StackResult cpu;
        std::string err;
        double t0 = now();
        if (!stackFrames(frames, W, H, cfa, p, cpu, err)) {
            printf("CPU stack failed: %s\n", err.c_str());
            return 1;
        }
        const double cpuTime = now() - t0;
        printf("== method=%s: CPU %.4f s (%s)\n", methodNames[methodIdx], cpuTime, cpu.backendInfo.c_str());
        if (methodIdx == 2) {
            // Median is currently implemented only on the CPU backend; check
            // the Auto fallback and explicit GPU rejection.
            p.backend = ComputeBackend::Auto;
            StackResult r;
            err.clear();
            t0 = now();
            if (!stackFrames(frames, W, H, cfa, p, r, err)) {
                printf("  auto FAILED: %s\n", err.c_str());
                allOk = false;
            } else {
                printf("  auto %.4f s -> backend=%s (%s)\n", now() - t0, r.backendUsed.c_str(), r.backendInfo.c_str());
                compare("auto-median", cpu, r);
            }
            for (auto b : {ComputeBackend::Vulkan, ComputeBackend::OpenGLES}) {
                p.backend = b;
                err.clear();
                t0 = now();
                StackResult rr;
                const bool ok = stackFrames(frames, W, H, cfa, p, rr, err);
                printf("  %s median support: %s (%s)\n", backendToString(b), ok ? "YES" : "NO",
                       ok ? rr.backendInfo.c_str() : err.c_str());
            }
            continue;
        }
        for (auto b : {ComputeBackend::Vulkan, ComputeBackend::OpenGLES}) {
            p.backend = b;
            StackResult r;
            err.clear();
            t0 = now();
            if (!stackFrames(frames, W, H, cfa, p, r, err)) {
                printf("  %s FAILED: %s\n", backendToString(b), err.c_str());
                // GLES/Vulkan failure on a platform is reported but does not abort the whole run.
                continue;
            }
            const double dt = now() - t0;
            printf("  %s %.4f s (%s) [%.2fx vs CPU]\n", r.backendUsed.c_str(), dt, r.backendInfo.c_str(),
                   dt > 0 ? cpuTime / dt : 0.0);
            compare(r.backendUsed.c_str(), cpu, r);
        }
    }
    return allOk ? 0 : 1;
}
