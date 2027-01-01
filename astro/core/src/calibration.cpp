#include "astro/calibration.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "astro/image_io.h"

namespace fs = std::filesystem;

namespace astro {

namespace {

bool isoEqual(float a, float b) {
    if (a <= 0 || b <= 0) return true;
    return std::fabs(a - b) <= std::max(1.0f, 0.01f * std::max(a, b));
}

bool exposureEqual(float a, float b) {
    if (a <= 0 || b <= 0) return false;
    return std::fabs(a - b) <= std::max(0.02f, 0.02f * std::max(a, b));
}

bool closeRelative(float a, float b, float tol) {
    if (a <= 0 || b <= 0) return true;
    return std::fabs(a - b) <= tol * std::max(a, b);
}

struct MasterFrame {
    std::vector<float> data; // normalized (1.0 = white)
    bool valid = false;
};

// Loads one normalized calibration frame into v (optionally subtracting a
// master), validating dimensions and white level.
bool loadCalibFrame(const Session& session, int idx, int W, int H, float white,
                    const std::vector<float>* subtract, std::vector<float>& v,
                    std::string& err, const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) {
        err = "cancelled";
        return false;
    }
    CfaFrame f;
    std::string e;
    if (!loadCfaFrame(session.frames[idx].path, f, e)) {
        err = "calibration frame failed: " + session.frames[idx].path + ": " + e;
        return false;
    }
    if (f.width != W || f.height != H) {
        err = "calibration frame has different dimensions: " + session.frames[idx].path;
        return false;
    }
    if (std::fabs(f.white - white) > 0.01f * std::max(f.white, white)) {
        err = "calibration frame has different white level: " + session.frames[idx].path;
        return false;
    }
    const size_t N = static_cast<size_t>(W) * H;
    v.resize(N);
    const float inv = 1.0f / f.white;
    if (subtract) {
        for (size_t i = 0; i < N; ++i) v[i] = f.data[i] * inv - (*subtract)[i];
    } else {
        for (size_t i = 0; i < N; ++i) v[i] = f.data[i] * inv;
    }
    return true;
}

// Builds the mean of normalized frames, optionally with per-pixel sigma
// clipping (two passes; used for Ultra calibration masters).
bool buildMean(const std::vector<int>& indices, const Session& session, int W, int H, float white,
               const std::vector<float>* subtract, std::vector<float>& out, int& countUsed,
               std::string& err, const std::atomic<bool>* cancel = nullptr, bool clipped = false) {
    const size_t N = static_cast<size_t>(W) * H;
    out.assign(N, 0.0f);
    countUsed = 0;
    if (indices.empty()) return true;
    std::vector<float> v;
    if (clipped && indices.size() >= 3) {
        std::vector<float> sumsq(N, 0.0f);
        for (int idx : indices) {
            if (!loadCalibFrame(session, idx, W, H, white, subtract, v, err, cancel)) return false;
            for (size_t i = 0; i < N; ++i) {
                const float q = v[i];
                out[i] += q;
                sumsq[i] += q * q;
            }
            ++countUsed;
        }
        const float invN = 1.0f / static_cast<float>(countUsed);
        for (size_t i = 0; i < N; ++i) {
            const float m = out[i] * invN;
            out[i] = m;
            if (countUsed > 1) {
                const float sampleVar = std::max(
                    0.0f, (sumsq[i] - static_cast<float>(countUsed) * m * m) /
                              static_cast<float>(countUsed - 1));
                sumsq[i] = 2.5f * std::sqrt(sampleVar);
            } else {
                sumsq[i] = 0.0f;
            }
        }
        std::vector<float> sum2(N, 0.0f);
        std::vector<uint16_t> cnt(N, 0);
        for (int idx : indices) {
            if (!loadCalibFrame(session, idx, W, H, white, subtract, v, err, cancel)) return false;
            for (size_t i = 0; i < N; ++i) {
                if (sumsq[i] <= 1e-9f || std::fabs(v[i] - out[i]) <= sumsq[i]) {
                    sum2[i] += v[i];
                    ++cnt[i];
                }
            }
        }
        for (size_t i = 0; i < N; ++i) {
            if (cnt[i] > 0) out[i] = sum2[i] / static_cast<float>(cnt[i]);
        }
        return true;
    }
    for (int idx : indices) {
        if (!loadCalibFrame(session, idx, W, H, white, subtract, v, err, cancel)) return false;
        for (size_t i = 0; i < N; ++i) out[i] += v[i];
        ++countUsed;
    }
    if (countUsed > 0) {
        const float invN = 1.0f / static_cast<float>(countUsed);
        for (float& x : out) x *= invN;
    }
    return true;
}

void channelMedianMad(const std::vector<float>& img, int W, int H, const CfaPattern& cfa,
                      double median[4], double mad[4]) {
    for (int ch = 0; ch < 4; ++ch) {
        median[ch] = 0;
        mad[ch] = 0;
    }
    std::vector<std::vector<float>> vals(4);
    const size_t N = static_cast<size_t>(W) * H;
    for (size_t i = 0; i < N; i += 11) {
        const int x = static_cast<int>(i % W), y = static_cast<int>(i / W);
        vals[cfa.channel(x, y)].push_back(img[i]);
    }
    for (int ch = 0; ch < 4; ++ch) {
        auto& v = vals[ch];
        if (v.empty()) continue;
        size_t mid = v.size() / 2;
        std::nth_element(v.begin(), v.begin() + mid, v.end());
        const double m = v[mid];
        median[ch] = m;
        std::vector<float> dev(v.size());
        for (size_t i = 0; i < v.size(); ++i) dev[i] = static_cast<float>(std::fabs(v[i] - m));
        size_t mid2 = dev.size() / 2;
        std::nth_element(dev.begin(), dev.begin() + mid2, dev.end());
        mad[ch] = 1.4826 * dev[mid2];
    }
}

// Bayer-preserving 2x binning: each output pixel keeps the CFA channel of the
// input pattern at (x,y) and averages 4 same-colour source samples.
void downsampleCfa2x(const uint16_t* src, int W, int H, const CfaPattern& cfa, uint16_t* dst) {
    const int W2 = W / 2, H2 = H / 2;
    for (int y2 = 0; y2 < H2; ++y2) {
        for (int x2 = 0; x2 < W2; ++x2) {
            const int ch = cfa.channel(x2, y2);
            int px = 0, py = 0;
            cfa.parityForChannel(ch, px, py);
            const int sx0 = 2 * x2 - px;
            const int sy0 = 2 * y2 - py;
            int sum = 0, cnt = 0;
            for (int dy = 0; dy <= 2; dy += 2) {
                const int yy = sy0 + dy;
                if (yy < 0 || yy >= H) continue;
                for (int dx = 0; dx <= 2; dx += 2) {
                    const int xx = sx0 + dx;
                    if (xx < 0 || xx >= W) continue;
                    const uint16_t v = src[static_cast<size_t>(yy) * W + xx];
                    if (v == kInvalidU16) continue;
                    sum += v;
                    ++cnt;
                }
            }
            dst[static_cast<size_t>(y2) * W2 + x2] =
                cnt == 0 ? kInvalidU16
                         : static_cast<uint16_t>(std::clamp<long>(std::lround(static_cast<double>(sum) / cnt), 0, 65534));
        }
    }
}

}  // namespace

bool calibrateLights(const Session& session, const std::vector<int>& lightIndices,
                     const CalibrationOptions& opts, CalibratedSet& out, std::string& err,
                     const std::function<void(int, int)>& progress) {
    out = CalibratedSet{};
    if (lightIndices.empty()) {
        err = "no light frames selected";
        return false;
    }
    const int firstIdx = lightIndices.front();
    CfaFrame first;
    if (!loadCfaFrame(session.frames[firstIdx].path, first, err)) return false;
    const int W = first.width, H = first.height;
    const int ds = (opts.downsample == 2) ? 2 : 1;
    if (ds == 2 && ((W & 1) != 0 || (H & 1) != 0)) {
        err = "cannot downsample a frame with odd dimensions";
        return false;
    }
    const int Wout = ds == 2 ? W / 2 : W;
    const int Hout = ds == 2 ? H / 2 : H;
    const float white = first.white;
    const CfaPattern cfa = first.cfa;
    const size_t N = static_cast<size_t>(W) * H;
    out.width = Wout;
    out.height = Hout;
    out.cfa = cfa;
    out.refInfo = first.info;
    out.lightFrameIndices = lightIndices;

    // Reference settings for matching calibration frames.
    const float refIso = session.frames[firstIdx].iso > 0 ? session.frames[firstIdx].iso : first.info.iso;
    const float refExp = session.frames[firstIdx].exposure > 0 ? session.frames[firstIdx].exposure : first.info.exposure;
    const float refAperture = session.frames[firstIdx].aperture;
    const float refFocal = session.frames[firstIdx].focal;

    // Select calibration frames.
    auto selectRole = [&](Role role, const std::string& mode, bool matchDark) {
        std::vector<int> all = session.framesByRole(role);
        std::vector<int> sel;
        if (mode == "none") return sel;
        if (mode == "all") {
            sel = all;
        } else {
            for (int idx : all) {
                const FrameEntry& f = session.frames[idx];
                const float iso = f.iso > 0 ? f.iso : 0;
                const float exp = f.exposure;
                if (matchDark) {
                    if (!isoEqual(iso, refIso)) continue;
                    if (!exposureEqual(exp, refExp)) continue;
                } else {
                    if (!isoEqual(iso, refIso)) continue;
                    if (!closeRelative(f.aperture, refAperture, 0.05f)) continue;
                    if (!closeRelative(f.focal, refFocal, 0.10f)) continue;
                }
                sel.push_back(idx);
            }
        }
        if (opts.maxCalibFrames > 0 && static_cast<int>(sel.size()) > opts.maxCalibFrames)
            sel.resize(static_cast<size_t>(opts.maxCalibFrames));
        return sel;
    };

    std::vector<int> biasIdx = selectRole(Role::Bias, opts.biasMode, false);
    std::vector<int> darkIdx = selectRole(Role::Darks, opts.darkMode, true);
    std::vector<int> flatIdx = selectRole(Role::Flats, opts.flatMode, false);
    const bool didClip = opts.clippedMasters &&
                         (biasIdx.size() >= 3 || darkIdx.size() >= 3 || flatIdx.size() >= 3);

    std::vector<float> masterBias, masterDark, masterFlat;
    int usedBias = 0, usedDark = 0, usedFlat = 0;

    if (!biasIdx.empty()) {
        if (!buildMean(biasIdx, session, W, H, white, nullptr, masterBias, usedBias, err, opts.cancel, opts.clippedMasters)) return false;
        out.usedBias = usedBias > 0;
    }
    if (!darkIdx.empty()) {
        const std::vector<float>* sub = out.usedBias ? &masterBias : nullptr;
        if (!buildMean(darkIdx, session, W, H, white, sub, masterDark, usedDark, err, opts.cancel, opts.clippedMasters)) return false;
        out.usedDark = usedDark > 0;
    }
    if (!flatIdx.empty()) {
        const std::vector<float>* sub = out.usedBias ? &masterBias : nullptr;
        if (!buildMean(flatIdx, session, W, H, white, sub, masterFlat, usedFlat, err, opts.cancel, opts.clippedMasters)) return false;
        if (usedFlat > 0) {
            double med[4], mad[4];
            channelMedianMad(masterFlat, W, H, cfa, med, mad);
            size_t i = 0;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x, ++i) {
                    const int ch = cfa.channel(x, y);
                    const double m = med[ch] > 1e-6 ? med[ch] : 1.0;
                    double v = masterFlat[i] / m;
                    // Avoid amplifying noise in extreme dust shadows.
                    if (v < 0.05) v = 0.05;
                    masterFlat[i] = static_cast<float>(v);
                }
            }
            out.usedFlat = true;
        }
    }

    // Hot pixel map from master dark.
    std::vector<uint8_t> hot(N, 0);
    if (out.usedDark && opts.hotPixels) {
        double med[4], mad[4];
        channelMedianMad(masterDark, W, H, cfa, med, mad);
        int countHot = 0;
        size_t i = 0;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x, ++i) {
                const int ch = cfa.channel(x, y);
                const double sigma = std::max(mad[ch], 1e-4);
                const double thr = std::max(med[ch] + 8.0 * sigma, med[ch] + 0.02);
                if (masterDark[i] > thr) {
                    hot[i] = 1;
                    ++countHot;
                }
            }
        }
        out.nHotPixels = countHot;
    }

    // If darks are used, lights don't need the bias master anymore.
    const std::vector<float>* lightsSub = nullptr;
    if (out.usedDark) lightsSub = &masterDark;
    else if (out.usedBias) lightsSub = &masterBias;

    std::error_code ec;
    fs::create_directories(opts.cacheDir, ec);
    if (ec) {
        err = "cannot create cache dir: " + opts.cacheDir + ": " + ec.message();
        return false;
    }

    out.files.clear();
    out.files.reserve(lightIndices.size());
    std::vector<uint16_t> q(N);
    for (size_t li = 0; li < lightIndices.size(); ++li) {
        if (opts.cancel && opts.cancel->load()) {
            err = "cancelled";
            return false;
        }
        const int idx = lightIndices[li];
        CfaFrame f;
        if (!loadCfaFrame(session.frames[idx].path, f, err)) return false;
        if (f.width != W || f.height != H) {
            err = "light frame has different dimensions: " + session.frames[idx].path;
            return false;
        }
        const float invW = 1.0f / f.white;
        // Normalized calibrated float buffer (reused for hot-pixel neighbour median).
        std::vector<float> v(N);
        for (size_t i = 0; i < N; ++i) {
            float val = f.data[i] * invW;
            if (lightsSub) val -= (*lightsSub)[i];
            v[i] = val;
        }
        if (out.usedDark && opts.hotPixels && out.nHotPixels > 0) {
            for (int y = 2; y < H - 2; ++y) {
                for (int x = 2; x < W - 2; ++x) {
                    const size_t i = static_cast<size_t>(y) * W + x;
                    if (!hot[i]) continue;
                    // Median of 4 same-CFA-phase neighbours (step 2).
                    float nb[4] = {v[i - 2], v[i + 2], v[i - 2 * static_cast<size_t>(W)], v[i + 2 * static_cast<size_t>(W)]};
                    std::sort(nb, nb + 4);
                    v[i] = 0.5f * (nb[1] + nb[2]);
                }
            }
        }
        size_t i = 0;
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x, ++i) {
                float val = v[i];
                if (out.usedFlat) val /= masterFlat[i];
                if (!(val >= 0.0f)) val = 0.0f;
                float qf = val * kNormScale;
                if (qf > kNormScale) qf = kNormScale;
                q[i] = static_cast<uint16_t>(std::lround(qf));
            }
        }
        std::string outPath = (fs::path(opts.cacheDir) / ("cal_" + std::to_string(idx) + ".u16")).string();
        if (ds == 2) {
            std::vector<uint16_t> qout(static_cast<size_t>(Wout) * Hout, kInvalidU16);
            downsampleCfa2x(q.data(), W, H, cfa, qout.data());
            if (!writeUint16(outPath, qout.data(), qout.size(), err)) return false;
        } else {
            if (!writeUint16(outPath, q.data(), static_cast<size_t>(Wout) * Hout, err)) return false;
        }
        out.files.push_back(outPath);
        if (progress) progress(static_cast<int>(li + 1), static_cast<int>(lightIndices.size()));
    }

    out.nBias = out.usedBias ? usedBias : 0;
    out.nDark = out.usedDark ? usedDark : 0;
    out.nFlat = out.usedFlat ? usedFlat : 0;
    out.summary = "bias frames: " + std::to_string(out.nBias) +
                  ", dark frames: " + std::to_string(out.nDark) +
                  ", flat frames: " + std::to_string(out.nFlat) +
                  (out.usedDark ? ", hot pixels: " + std::to_string(out.nHotPixels) : "") +
                  (ds == 2 ? ", downsample: 2x" : "") +
                  (didClip ? ", sigma-clipped masters" : "");
    return true;
}

}  // namespace astro
