#include "astro/stack.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include "astro/mmap_file.h"
#include "gpu_params.h"

namespace astro {

namespace {

int resolveThreads(int requested) {
    if (requested > 0) return requested;
    unsigned hc = std::thread::hardware_concurrency();
    if (hc == 0) hc = 1;
    return static_cast<int>(std::min<unsigned>(hc, 16u));
}

// Catmull-Rom cubic interpolation on the same-colour Bayer grid of the source
// frame. Bilinear sampling on the sparse 2-pixel Bayer grid adds up to ~1 px
// of blur per axis; cubic keeps resampled stars and galaxy detail sharp while
// staying close to the identity for sub-pixel shifts.
inline float cubicWeight(float t, int tap) {
    // taps: 0=-1, 1=0, 2=1, 3=2 (Catmull-Rom, a = -0.5)
    const float t2 = t * t, t3 = t2 * t;
    switch (tap) {
        case 0: return -0.5f * t + t2 - 0.5f * t3;
        case 1: return 1.0f - 2.5f * t2 + 1.5f * t3;
        case 2: return 0.5f * t + 2.0f * t2 - 1.5f * t3;
        default: return -0.5f * t2 + 0.5f * t3;
    }
}

inline float sampleBayerSameColor(const uint16_t* src, int fw, int fh,
                                  double sx, double sy, int px, int py) {
    const double gx = (sx - px) * 0.5;
    const double gy = (sy - py) * 0.5;
    const double flx = std::floor(gx);
    const double fly = std::floor(gy);
    const int ix0 = static_cast<int>(flx);
    const int iy0 = static_cast<int>(fly);
    const float fx = static_cast<float>(gx - flx);
    const float fy = static_cast<float>(gy - fly);
    const int x0 = 2 * ix0 + px;
    const int y0 = 2 * iy0 + py;
    if (x0 < 0 || y0 < 0 || x0 + 2 >= fw || y0 + 2 >= fh)
        return std::numeric_limits<float>::quiet_NaN();

    auto at = [&](int i, int j) -> float {
        // Clamp cubic taps to the valid same-colour grid (borders).
        const int maxIx = (fw - 1 - px) / 2;
        const int maxIy = (fh - 1 - py) / 2;
        i = std::clamp(i, 0, maxIx);
        j = std::clamp(j, 0, maxIy);
        const uint16_t v = src[static_cast<size_t>(2 * j + py) * fw + (2 * i + px)];
        if (v == kInvalidU16) return std::numeric_limits<float>::quiet_NaN();
        return static_cast<float>(v);
    };

    float wx[4], wy[4];
    for (int k = 0; k < 4; ++k) {
        wx[k] = cubicWeight(fx, k);
        wy[k] = cubicWeight(fy, k);
    }
    float sum = 0.0f;
    bool cubicOk = true;
    for (int j = 0; j < 4 && cubicOk; ++j) {
        const int jj = iy0 + j - 1;
        float rowSum = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const float v = at(ix0 + i - 1, jj);
            if (std::isnan(v)) { cubicOk = false; break; }
            rowSum += wx[i] * v;
        }
        sum += wy[j] * rowSum;
    }
    if (!cubicOk) {
        // Border / masked neighbours: fall back to the central bilinear taps.
        const float v00 = at(ix0, iy0);
        const float v10 = at(ix0 + 1, iy0);
        const float v01 = at(ix0, iy0 + 1);
        const float v11 = at(ix0 + 1, iy0 + 1);
        if (std::isnan(v00) || std::isnan(v10) || std::isnan(v01) || std::isnan(v11))
            return std::numeric_limits<float>::quiet_NaN();
        const float top = v00 * (1.0f - fx) + v10 * fx;
        const float bot = v01 * (1.0f - fx) + v11 * fx;
        sum = top * (1.0f - fy) + bot * fy;
    }
    if (sum < 0.0f) sum = 0.0f;
    if (sum > 65534.0f) sum = 65534.0f;
    return sum;
}

// Combines valid samples of one pixel; `buf` must hold at least n floats.
// Returns the combined value in [0, 65534] units or NaN when no sample is valid.
inline float combineValues(const float* const* vals, int n, const StackParams& p, float* buf) {
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const float v = *vals[i];
        if (!std::isnan(v)) buf[m++] = v;
    }
    if (m == 0) return std::numeric_limits<float>::quiet_NaN();

    switch (p.method) {
        case StackMethod::Mean: {
            double s = 0;
            for (int i = 0; i < m; ++i) s += buf[i];
            return static_cast<float>(s / m);
        }
        case StackMethod::Median: {
            if (m == 1) return buf[0];
            if (m == 2) return 0.5f * (buf[0] + buf[1]);
            const int mid = m / 2;
            std::nth_element(buf, buf + mid, buf + m);
            const float hi = buf[mid];
            if (m % 2 == 1) return hi;
            const float lo = *std::max_element(buf, buf + mid);
            return 0.5f * (lo + hi);
        }
        case StackMethod::SigmaClip: {
            if (m < 3) {
                double s = 0;
                for (int i = 0; i < m; ++i) s += buf[i];
                return static_cast<float>(s / std::max(1, m));
            }
            double mean = 0;
            for (int i = 0; i < m; ++i) mean += buf[i];
            mean /= m;
            double sd = 0;
            for (int i = 0; i < m; ++i) {
                const double d = buf[i] - mean;
                sd += d * d;
            }
            sd = std::sqrt(sd / (m - 1));
            const int iters = std::max(1, p.iterations);
            for (int it = 0; it < iters; ++it) {
                if (sd <= 1e-9) break;
                const double lo = mean - p.kappa * sd;
                const double hi = mean + p.kappa * sd;
                double s = 0;
                int k = 0;
                for (int i = 0; i < m; ++i) {
                    if (buf[i] >= lo && buf[i] <= hi) {
                        s += buf[i];
                        ++k;
                    }
                }
                if (k == 0) break;
                const double newMean = s / k;
                double var = 0;
                for (int i = 0; i < m; ++i) {
                    if (buf[i] >= lo && buf[i] <= hi) {
                        const double d = buf[i] - newMean;
                        var += d * d;
                    }
                }
                mean = newMean;
                sd = k > 1 ? std::sqrt(var / (k - 1)) : 0.0;
            }
            return static_cast<float>(mean);
        }
    }
    return buf[0];
}

}  // namespace

bool stackFramesCpu(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                    const CfaPattern& cfa, const StackParams& params, StackResult& out,
                    std::string& err, const std::function<void(const StackProgress&)>& progress) {
    out.backendUsed = "cpu";
    out.backendInfo = "CPU";
    if (frames.empty()) {
        err = "no frames to stack";
        return false;
    }
    if (canvasW <= 0 || canvasH <= 0) {
        err = "invalid canvas size";
        return false;
    }
    const int nFrames = static_cast<int>(frames.size());
    const int nThreads = resolveThreads(params.threads);

    // Open all calibrated frames via mmap.
    std::vector<MappedU16> maps(nFrames);
    for (int i = 0; i < nFrames; ++i) {
        const size_t count = static_cast<size_t>(frames[i].frameWidth) * frames[i].frameHeight;
        if (!maps[i].open(frames[i].calibratedPath, count, err)) return false;
    }

    int px[4] = {0, 0, 0, 0}, py[4] = {0, 0, 0, 0};
    for (int ch = 0; ch < 4; ++ch) cfa.parityForChannel(ch, px[ch], py[ch]);

    int stripH = params.stripHeight;
    if (stripH <= 0) {
        const double budget = 192.0 * 1024.0 * 1024.0;
        stripH = static_cast<int>(budget / (static_cast<double>(nFrames) * canvasW * sizeof(uint16_t)));
        stripH = std::clamp(stripH, 16, 256);
    }
    stripH = std::clamp(stripH, 1, canvasH);

    const size_t N = static_cast<size_t>(canvasW) * canvasH;
    out.canvas.width = canvasW;
    out.canvas.height = canvasH;
    out.cfa = cfa;
    out.master.assign(N, std::numeric_limits<float>::quiet_NaN());
    out.counts.assign(N, 0);

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> stripStack;
    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const int nStrips = (canvasH + stripH - 1) / stripH;

    for (int strip = 0, y0 = 0; y0 < canvasH; ++strip, y0 += stripH) {
        if (params.cancel && params.cancel->load()) {
            err = "cancelled";
            return false;
        }
        const int y1 = std::min(canvasH, y0 + stripH);
        const int rows = y1 - y0;
        stripStack.resize(static_cast<size_t>(nFrames) * rows * canvasW);

        // Warp every frame for this strip (parallel over frame-row tasks).
        {
            const int totalTasks = nFrames * rows;
            auto worker = [&](int begin, int end) {
                for (int task = begin; task < end; ++task) {
                    const int f = task / rows;
                    const int r = task % rows;
                    const int cy = y0 + r;
                    const StackFrame& sf = frames[f];
                    const uint16_t* src = maps[f].data();
                    float* dst = stripStack.data() + (static_cast<size_t>(f) * rows + r) * canvasW;
                    const int fw = sf.frameWidth, fh = sf.frameHeight;
                    if (sf.warp.isIdentity() && fw == canvasW && fh == canvasH) {
                        const uint16_t* srow = src + static_cast<size_t>(cy) * fw;
                        for (int x = 0; x < canvasW; ++x)
                            dst[x] = srow[x] == kInvalidU16 ? nanF : static_cast<float>(srow[x]);
                        continue;
                    }
                    for (int x = 0; x < canvasW; ++x) {
                        const int ch = cfa.channel(x, cy);
                        double sx, sy;
                        sf.warp.map(x, cy, sx, sy);
                        if (!(sx == sx) || !(sy == sy)) { // NaN
                            dst[x] = nanF;
                            continue;
                        }
                        dst[x] = sampleBayerSameColor(src, fw, fh, sx, sy, px[ch], py[ch]);
                    }
                }
            };
            if (nThreads <= 1 || totalTasks < 4) {
                worker(0, totalTasks);
            } else {
                std::vector<std::thread> threads;
                threads.reserve(nThreads);
                const int chunk = (totalTasks + nThreads - 1) / nThreads;
                for (int t = 0; t < nThreads; ++t) {
                    const int b = t * chunk, e = std::min(totalTasks, b + chunk);
                    if (b >= e) break;
                    threads.emplace_back(worker, b, e);
                }
                for (auto& th : threads) th.join();
            }
        }

        // Combine pixels for this strip.
        {
            auto worker = [&](int rBegin, int rEnd) {
                std::vector<float> buf(static_cast<size_t>(nFrames));
                std::vector<const float*> cv(static_cast<size_t>(nFrames));
                for (int r = rBegin; r < rEnd; ++r) {
                    const int cy = y0 + r;
                    const size_t base = static_cast<size_t>(cy) * canvasW;
                    for (int x = 0; x < canvasW; ++x) {
                        for (int f = 0; f < nFrames; ++f)
                            cv[f] = stripStack.data() + (static_cast<size_t>(f) * rows + r) * canvasW + x;
                        const float val = combineValues(cv.data(), nFrames, params, buf.data());
                        const size_t idx = base + x;
                        if (std::isnan(val)) {
                            out.master[idx] = std::numeric_limits<float>::quiet_NaN();
                            out.counts[idx] = 0;
                        } else {
                            out.master[idx] = val * (1.0f / kNormScale);
                            int cnt = 0;
                            for (int f = 0; f < nFrames; ++f)
                                if (!std::isnan(*cv[f])) ++cnt;
                            out.counts[idx] = static_cast<uint16_t>(std::min(cnt, 65535));
                        }
                    }
                }
            };
            if (nThreads <= 1 || rows < 2) {
                worker(0, rows);
            } else {
                std::vector<std::thread> threads;
                threads.reserve(nThreads);
                const int chunk = (rows + nThreads - 1) / nThreads;
                for (int t = 0; t < nThreads; ++t) {
                    const int b = t * chunk, e = std::min(rows, b + chunk);
                    if (b >= e) break;
                    threads.emplace_back(worker, b, e);
                }
                for (auto& th : threads) th.join();
            }
        }

        if (progress) {
            StackProgress pr;
            pr.strip = strip + 1;
            pr.strips = nStrips;
            pr.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            progress(pr);
        }
        if (params.pauseMs > 0 && strip + 1 < nStrips)
            std::this_thread::sleep_for(std::chrono::milliseconds(params.pauseMs));
    }
    return true;
}

const char* backendToString(ComputeBackend b) {
    switch (b) {
        case ComputeBackend::Auto: return "auto";
        case ComputeBackend::CPU: return "cpu";
        case ComputeBackend::Vulkan: return "vulkan";
        case ComputeBackend::OpenGLES: return "gles";
    }
    return "?";
}

const char* backendDisplayName(ComputeBackend b) {
    switch (b) {
        case ComputeBackend::Auto: return "Auto";
        case ComputeBackend::CPU: return "CPU";
        case ComputeBackend::Vulkan: return "Vulkan Compute";
        case ComputeBackend::OpenGLES: return "OpenGL ES 3.1 Compute";
    }
    return "?";
}

bool backendAvailable(ComputeBackend backend, std::string* info) {
    switch (backend) {
        case ComputeBackend::CPU:
            if (info) *info = "CPU";
            return true;
        case ComputeBackend::Vulkan:
            return vulkanBackendProbe(info);
        case ComputeBackend::OpenGLES:
            return glesBackendProbe(info);
        case ComputeBackend::Auto: {
            std::string i;
            if (vulkanBackendProbe(&i)) {
                if (info) *info = "Vulkan: " + i;
                return true;
            }
            if (glesBackendProbe(&i)) {
                if (info) *info = "GLES: " + i;
                return true;
            }
            if (info) *info = "CPU";
            return true;
        }
    }
    return false;
}

bool stackFrames(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                 const CfaPattern& cfa, const StackParams& params, StackResult& out,
                 std::string& err, const std::function<void(const StackProgress&)>& progress) {
    const bool gpuSupportsMethod = params.method != StackMethod::Median;
    switch (params.backend) {
        case ComputeBackend::CPU:
            return stackFramesCpu(frames, canvasW, canvasH, cfa, params, out, err, progress);
        case ComputeBackend::Vulkan: {
            if (!gpuSupportsMethod) {
                err = "median stacking is not supported by the Vulkan backend; use mean/sigma or --backend cpu";
                return false;
            }
            StackResult tmp;
            std::string e;
            if (stackFramesVulkan(frames, canvasW, canvasH, cfa, params, tmp, e, progress)) {
                out = std::move(tmp);
                return true;
            }
            err = "Vulkan backend failed: " + e;
            return false;
        }
        case ComputeBackend::OpenGLES: {
            if (!gpuSupportsMethod) {
                err = "median stacking is not supported by the GLES backend; use mean/sigma or --backend cpu";
                return false;
            }
            StackResult tmp;
            std::string e;
            if (stackFramesGles(frames, canvasW, canvasH, cfa, params, tmp, e, progress)) {
                out = std::move(tmp);
                return true;
            }
            err = "GLES backend failed: " + e;
            return false;
        }
        case ComputeBackend::Auto: {
            std::string fallbackNotes;
            if (gpuSupportsMethod) {
                {
                    StackResult tmp;
                    std::string e;
                    if (stackFramesVulkan(frames, canvasW, canvasH, cfa, params, tmp, e, progress)) {
                        out = std::move(tmp);
                        return true;
                    }
                    if (!e.empty()) fallbackNotes += "Vulkan: " + e + "; ";
                }
                {
                    StackResult tmp;
                    std::string e;
                    if (stackFramesGles(frames, canvasW, canvasH, cfa, params, tmp, e, progress)) {
                        out = std::move(tmp);
                        return true;
                    }
                    if (!e.empty()) fallbackNotes += "GLES: " + e + "; ";
                }
            } else {
                fallbackNotes = "median uses CPU; ";
            }
            if (!stackFramesCpu(frames, canvasW, canvasH, cfa, params, out, err, progress))
                return false;
            if (!fallbackNotes.empty()) out.backendInfo = "CPU fallback (" + fallbackNotes + ")";
            return true;
        }
    }
    err = "unknown compute backend";
    return false;
}

}  // namespace astro
