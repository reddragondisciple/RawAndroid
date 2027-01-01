#include "astro/drizzle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <thread>
#include <array>

#include "astro/mmap_file.h"

namespace astro {

namespace {

inline int nearestParity(double coord, int parity) {
    return parity + 2 * static_cast<int>(std::llround((coord - parity) * 0.5));
}

// Canvas -> frame polynomial warp plus its local Jacobian and inverse.
struct WarpLocal {
    const Warp* w = nullptr;
    bool identity = true;

    void init(const Warp& warp) {
        w = &warp;
        identity = warp.isIdentity();
    }

    void eval(double u, double v, double& sx, double& sy,
              double& i00, double& i01, double& i10, double& i11) const {
        if (identity) {
            sx = u;
            sy = v;
            i00 = 1.0; i01 = 0.0; i10 = 0.0; i11 = 1.0;
            return;
        }
        const double nx = (u - w->cx) / w->scale;
        const double ny = (v - w->cy) / w->scale;
        const double nx2 = nx * nx, ny2 = ny * ny, nxy = nx * ny;
        double t[10] = {1.0, nx, ny, nx2, nxy, ny2, nx2 * nx, nx2 * ny, nx * ny2, ny2 * ny};
        double dnx[10] = {0.0, 1.0, 0.0, 2.0 * nx, ny, 0.0, 3.0 * nx2, 2.0 * nxy, ny2, 0.0};
        double dny[10] = {0.0, 0.0, 1.0, 0.0, nx, 2.0 * ny, 0.0, nx2, 2.0 * nxy, 3.0 * ny2};
        const int n = (w->degree == 1) ? 3 : ((w->degree == 2) ? 6 : 10);
        double ax0 = 0.0, ay0 = 0.0, dxn = 0.0, dyn = 0.0, dxm = 0.0, dym = 0.0;
        for (int i = 0; i < n; ++i) {
            ax0 += w->ax[i] * t[i];
            ay0 += w->ay[i] * t[i];
            dxn += w->ax[i] * dnx[i];
            dyn += w->ay[i] * dnx[i];
            dxm += w->ax[i] * dny[i];
            dym += w->ay[i] * dny[i];
        }
        sx = ax0;
        sy = ay0;
        const double invScale = 1.0 / w->scale;
        const double j00 = dxn * invScale, j01 = dxm * invScale;
        const double j10 = dyn * invScale, j11 = dym * invScale;
        const double det = j00 * j11 - j01 * j10;
        if (std::fabs(det) < 1e-12) {
            i00 = 1.0; i01 = 0.0; i10 = 0.0; i11 = 1.0;
            return;
        }
        const double invDet = 1.0 / det;
        i00 = j11 * invDet;
        i01 = -j01 * invDet;
        i10 = -j10 * invDet;
        i11 = j00 * invDet;
    }
};

}  // namespace

bool stackFramesDrizzleCpu(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                           const CfaPattern& cfa, const DrizzleParams& params,
                           DrizzleResult& out, std::string& err,
                           const std::function<void(const DrizzleProgress&)>& progress) {
    out = DrizzleResult{};
    if (frames.empty()) { err = "no frames to drizzle"; return false; }
    if (canvasW <= 0 || canvasH <= 0) { err = "invalid canvas size"; return false; }
    const double pixfrac = std::clamp(params.pixfrac, 0.1, 0.95);
    const double hw = 0.5 * pixfrac;
    const int scale = (params.scale >= 2) ? 2 : 1;
    const int outW = canvasW * scale, outH = canvasH * scale;
    const double halfOut = 0.5 / static_cast<double>(scale);

    int rx = 0, ry = 0, bx = 0, by = 0, g1x = 0, g1y = 0, g2x = 0, g2y = 0;
    if (!cfa.parityForChannel(kRed, rx, ry) || !cfa.parityForChannel(kBlue, bx, by) ||
        !cfa.parityForChannel(kGreen1, g1x, g1y) || !cfa.parityForChannel(kGreen2, g2x, g2y)) {
        err = "CFA pattern lacks required channels";
        return false;
    }

    const int nFrames = static_cast<int>(frames.size());
    std::vector<MappedU16> maps(nFrames);
    for (int f = 0; f < nFrames; ++f) {
        const size_t count = static_cast<size_t>(frames[f].frameWidth) * frames[f].frameHeight;
        if (!maps[f].open(frames[f].calibratedPath, count, err)) return false;
    }

    const size_t N = static_cast<size_t>(outW) * outH;
    out.width = outW;
    out.height = outH;
    out.rgb.assign(N * 3, std::numeric_limits<float>::quiet_NaN());
    out.stats.frames = nFrames;

    int nThreads = params.threads > 0 ? params.threads : static_cast<int>(std::thread::hardware_concurrency());
    if (nThreads <= 0) nThreads = 1;
    nThreads = std::min(nThreads, 12);
    nThreads = std::min(nThreads, outH);
    const int stripH = std::clamp(params.stripHeight, 4, 32);
    const int rowStride = outW;
    const float invNorm = 1.0f / kNormScale;
    const double minWeight = 0.01;
    std::atomic<long long> holesR{0}, holesG{0}, holesB{0};
    std::vector<std::array<double, 3>> weightSums(nThreads, {0.0, 0.0, 0.0});

    auto worker = [&](int tid, int yBegin, int yEnd) {
        const size_t cap = static_cast<size_t>(stripH) * rowStride;
        std::vector<float> sR(cap), sG(cap), sB(cap), wR(cap), wG(cap), wB(cap);
        std::vector<float> qR(cap), qG(cap), qB(cap);
        std::vector<float> muR(cap), muG(cap), muB(cap), thR(cap), thG(cap), thB(cap);
        double wsumR = 0.0, wsumG = 0.0, wsumB = 0.0;
        const bool doClip = params.sigmaClip > 1e-6;
        WarpLocal wl;
        for (int ys = yBegin; ys < yEnd; ys += stripH) {
            if (params.cancel && params.cancel->load()) return;
            const int rows = std::min(stripH, yEnd - ys);
            const size_t sn = static_cast<size_t>(rows) * rowStride;
            std::fill(sR.begin(), sR.begin() + sn, 0.0f);
            std::fill(sG.begin(), sG.begin() + sn, 0.0f);
            std::fill(sB.begin(), sB.begin() + sn, 0.0f);
            std::fill(wR.begin(), wR.begin() + sn, 0.0f);
            std::fill(wG.begin(), wG.begin() + sn, 0.0f);
            std::fill(wB.begin(), wB.begin() + sn, 0.0f);
            if (doClip) {
                std::fill(qR.begin(), qR.begin() + sn, 0.0f);
                std::fill(qG.begin(), qG.begin() + sn, 0.0f);
                std::fill(qB.begin(), qB.begin() + sn, 0.0f);
            }
            auto scan = [&](int phase) {
                for (int f = 0; f < nFrames; ++f) {
                    const StackFrame& sf = frames[f];
                    const double frameWeight = static_cast<double>(sf.weight);
                    wl.init(sf.warp);
                    const int fw = sf.frameWidth, fh = sf.frameHeight;
                    const uint16_t* src = maps[f].data();
                    for (int r = 0; r < rows; ++r) {
                        const int cy = ys + r;
                        const double v = (static_cast<double>(cy) + 0.5) / scale - 0.5;
                        const size_t rowOff = static_cast<size_t>(r) * rowStride;
                        for (int x = 0; x < outW; ++x) {
                            const double u = (static_cast<double>(x) + 0.5) / scale - 0.5;
                            double sx, sy, i00, i01, i10, i11;
                            wl.eval(u, v, sx, sy, i00, i01, i10, i11);
                            if (!(sx == sx) || !(sy == sy)) continue;
                            const size_t idx = rowOff + x;
                            auto deposit = [&](int ch, int px, int py) {
                                const int i = nearestParity(sx, px);
                                const int j = nearestParity(sy, py);
                                if (static_cast<unsigned>(i) >= static_cast<unsigned>(fw) ||
                                    static_cast<unsigned>(j) >= static_cast<unsigned>(fh)) return;
                                const uint16_t raw = src[static_cast<size_t>(j) * fw + i];
                                if (raw == kInvalidU16) return;
                                const double ddx = static_cast<double>(i) - sx;
                                const double ddy = static_cast<double>(j) - sy;
                                const double U = u + i00 * ddx + i01 * ddy;
                                const double V = v + i10 * ddx + i11 * ddy;
                                const double ox = std::min(u + halfOut, U + hw) - std::max(u - halfOut, U - hw);
                                if (ox <= 0.0) return;
                                const double oy = std::min(v + halfOut, V + hw) - std::max(v - halfOut, V - hw);
                                if (oy <= 0.0) return;
                                const float wgt = static_cast<float>(ox * oy * frameWeight);
                                const float val = static_cast<float>(raw) * invNorm;
                                if (phase == 0) {
                                    if (ch == 0) { sR[idx] += wgt * val; wR[idx] += wgt; qR[idx] += wgt * val * val; }
                                    else if (ch == 1) { sG[idx] += wgt * val; wG[idx] += wgt; qG[idx] += wgt * val * val; }
                                    else { sB[idx] += wgt * val; wB[idx] += wgt; qB[idx] += wgt * val * val; }
                                } else {
                                    if (ch == 0) {
                                        if (thR[idx] > 0.0f && std::fabs(val - muR[idx]) > thR[idx]) return;
                                        sR[idx] += wgt * val; wR[idx] += wgt;
                                    } else if (ch == 1) {
                                        if (thG[idx] > 0.0f && std::fabs(val - muG[idx]) > thG[idx]) return;
                                        sG[idx] += wgt * val; wG[idx] += wgt;
                                    } else {
                                        if (thB[idx] > 0.0f && std::fabs(val - muB[idx]) > thB[idx]) return;
                                        sB[idx] += wgt * val; wB[idx] += wgt;
                                    }
                                }
                            };
                            deposit(0, rx, ry);
                            deposit(1, g1x, g1y);
                            deposit(1, g2x, g2y);
                            deposit(2, bx, by);
                        }
                    }
                }
            };
            scan(0);
            if (doClip) {
                const double kappa = params.sigmaClip;
                for (size_t idx = 0; idx < sn; ++idx) {
                    auto prep = [&](int ch, float& sVal, float& wVal, float& qVal,
                                    float& mu, float& th, double& totalW, std::atomic<long long>& holes) {
                        const float wv = wVal;
                        totalW += wv;
                        if (wv > static_cast<float>(minWeight)) {
                            const float m = sVal / wv;
                            const float var = std::max(0.0f, qVal / wv - m * m);
                            mu = m;
                            th = static_cast<float>(kappa * std::sqrt(var));
                        } else {
                            mu = std::numeric_limits<float>::quiet_NaN();
                            th = 0.0f;
                            holes.fetch_add(1, std::memory_order_relaxed);
                        }
                        sVal = 0.0f;
                        wVal = 0.0f;
                    };
                    prep(0, sR[idx], wR[idx], qR[idx], muR[idx], thR[idx], wsumR, holesR);
                    prep(1, sG[idx], wG[idx], qG[idx], muG[idx], thG[idx], wsumG, holesG);
                    prep(2, sB[idx], wB[idx], qB[idx], muB[idx], thB[idx], wsumB, holesB);
                }
                scan(1);
                for (int r = 0; r < rows; ++r) {
                    const int cy = ys + r;
                    const size_t rowOff = static_cast<size_t>(r) * rowStride;
                    const size_t outBase = static_cast<size_t>(cy) * outW * 3;
                    for (int x = 0; x < outW; ++x) {
                        const size_t idx = rowOff + x;
                        const size_t oi = outBase + static_cast<size_t>(x) * 3;
                        auto finish = [&](const std::vector<float>& s, const std::vector<float>& w,
                                          const std::vector<float>& mu, int c) {
                            if (w[idx] > static_cast<float>(minWeight)) out.rgb[oi + c] = s[idx] / w[idx];
                            else if (mu[idx] == mu[idx]) out.rgb[oi + c] = mu[idx];
                        };
                        finish(sR, wR, muR, 0);
                        finish(sG, wG, muG, 1);
                        finish(sB, wB, muB, 2);
                    }
                }
            } else {
                for (int r = 0; r < rows; ++r) {
                    const int cy = ys + r;
                    const size_t rowOff = static_cast<size_t>(r) * rowStride;
                    const size_t outBase = static_cast<size_t>(cy) * outW * 3;
                    for (int x = 0; x < outW; ++x) {
                        const size_t idx = rowOff + x;
                        const size_t oi = outBase + static_cast<size_t>(x) * 3;
                        const float wr = wR[idx], wg = wG[idx], wb = wB[idx];
                        wsumR += wr; wsumG += wg; wsumB += wb;
                        if (wr > minWeight) out.rgb[oi + 0] = sR[idx] / wr; else holesR.fetch_add(1, std::memory_order_relaxed);
                        if (wg > minWeight) out.rgb[oi + 1] = sG[idx] / wg; else holesG.fetch_add(1, std::memory_order_relaxed);
                        if (wb > minWeight) out.rgb[oi + 2] = sB[idx] / wb; else holesB.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        }
        weightSums[tid] = {wsumR, wsumG, wsumB};
    };

    std::vector<std::thread> threads;
    const int per = (outH + nThreads - 1) / nThreads;
    for (int t = 0; t < nThreads; ++t) {
        const int yb = t * per;
        const int ye = std::min(outH, yb + per);
        if (yb >= ye) break;
        threads.emplace_back(worker, t, yb, ye);
    }
    for (auto& th : threads) th.join();
    if (params.cancel && params.cancel->load()) { err = "cancelled"; return false; }

    double wsR = 0.0, wsG = 0.0, wsB = 0.0;
    for (int t = 0; t < nThreads; ++t) {
        wsR += weightSums[t][0];
        wsG += weightSums[t][1];
        wsB += weightSums[t][2];
    }
    const long long hR = holesR.load(), hG = holesG.load(), hB = holesB.load();
    out.stats.holeFractionR = static_cast<double>(hR) / static_cast<double>(N);
    out.stats.holeFractionG = static_cast<double>(hG) / static_cast<double>(N);
    out.stats.holeFractionB = static_cast<double>(hB) / static_cast<double>(N);
    out.stats.meanWeightR = wsR / static_cast<double>(N);
    out.stats.meanWeightG = wsG / static_cast<double>(N);
    out.stats.meanWeightB = wsB / static_cast<double>(N);

    // Fill holes (NaN pixels of a channel) by iterative neighbour diffusion.
    if (hR + hG + hB > 0) {
        for (int iter = 0; iter < 400; ++iter) {
            long long remaining = 0, filledThis = 0;
            for (int y = 0; y < outH; ++y) {
                const int y0 = std::max(0, y - 1), y1 = std::min(outH - 1, y + 1);
                for (int x = 0; x < outW; ++x) {
                    const int x0 = std::max(0, x - 1), x1 = std::min(outW - 1, x + 1);
                    const size_t oi = (static_cast<size_t>(y) * outW + x) * 3;
                    for (int c = 0; c < 3; ++c) {
                        const float v = out.rgb[oi + c];
                        if (v == v) continue; // finite
                        double sum = 0.0; int cnt = 0;
                        for (int yy = y0; yy <= y1; ++yy) {
                            const size_t rbase = static_cast<size_t>(yy) * outW * 3;
                            for (int xx = x0; xx <= x1; ++xx) {
                                if (xx == x && yy == y) continue;
                                const float q = out.rgb[rbase + static_cast<size_t>(xx) * 3 + c];
                                if (q == q) { sum += q; ++cnt; }
                            }
                        }
                        if (cnt > 0) { out.rgb[oi + c] = static_cast<float>(sum / cnt); ++filledThis; }
                        else ++remaining;
                    }
                }
            }
            if (remaining == 0) break;
            if (filledThis == 0) break;
        }
        out.stats.holesFilled = hR + hG + hB;
        // Any still-NaN pixels (completely isolated) -> zero.
        for (float& v : out.rgb) if (v != v) v = 0.0f;
    }
    (void)progress;
    return true;
}


void prepareDrizzleClipStrip(size_t pixels, double kappa,
                             float* p0, float* p1, float* p2, float* p3, float* p4, float* p5,
                             float* p6, float* p7, float* p8, float* p9, float* p10, float* p11,
                             long long& hR, long long& hG, long long& hB,
                             double& wsR, double& wsG, double& wsB) {
    const float minWeight = 0.01f;
    const float nanv = std::numeric_limits<float>::quiet_NaN();
    for (size_t i = 0; i < pixels; ++i) {
        const float sR = p0[i], sG = p1[i], sB = p2[i];
        const float wR = p3[i], wG = p4[i], wB = p5[i];
        const float qR = p6[i], qG = p7[i], qB = p8[i];
        auto prep = [&](float s, float w, float q, float* muOut, float* thOut,
                        long long& holes, double& wsum) {
            wsum += static_cast<double>(w);
            if (w > minWeight) {
                const float mu = s / w;
                const float var = std::max(0.0f, q / w - mu * mu);
                const float th = kappa > 1e-9 ? static_cast<float>(kappa * std::sqrt(var)) : 0.0f;
                *muOut = mu;
                *thOut = th;
            } else {
                *muOut = nanv;
                *thOut = 0.0f;
                ++holes;
            }
        };
        prep(sR, wR, qR, &p0[i], &p3[i], hR, wsR);
        prep(sG, wG, qG, &p1[i], &p4[i], hG, wsG);
        prep(sB, wB, qB, &p2[i], &p5[i], hB, wsB);
        p6[i] = p7[i] = p8[i] = 0.0f;
        p9[i] = p10[i] = p11[i] = 0.0f;
    }
}

void finalizeDrizzleClipStrip(int outW, int outH, int y0, int stripH,
                              const float* p0, const float* p1, const float* p2,
                              const float* p3, const float* p4, const float* p5,
                              const float* p6, const float* p7, const float* p8,
                              const float* p9, const float* p10, const float* p11,
                              DrizzleResult& out) {
    (void)p3; (void)p4; (void)p5;
    const size_t N = static_cast<size_t>(outW) * outH;
    if (out.rgb.size() != N * 3) out.rgb.assign(N * 3, std::numeric_limits<float>::quiet_NaN());
    out.width = outW;
    out.height = outH;
    const float minWeight = 0.01f;
    const float nanv = std::numeric_limits<float>::quiet_NaN();
    for (int r = 0; r < stripH; ++r) {
        const int y = y0 + r;
        if (y < 0 || y >= outH) continue;
        const size_t rowIn = static_cast<size_t>(r) * outW;
        const size_t rowOut = static_cast<size_t>(y) * outW;
        for (int x = 0; x < outW; ++x) {
            const size_t si = rowIn + x;
            const size_t oi = (rowOut + x) * 3;
            auto fin = [&](float mu, float sum, float w, size_t c) {
                if (w > minWeight) out.rgb[oi + c] = sum / w;
                else if (mu == mu) out.rgb[oi + c] = mu;
                else out.rgb[oi + c] = nanv;
            };
            fin(p0[si], p6[si], p9[si], 0);
            fin(p1[si], p7[si], p10[si], 1);
            fin(p2[si], p8[si], p11[si], 2);
        }
    }
}

void normalizeDrizzleStrip(int outW, int outH, int y0, int stripH,
                           const float* sumR, const float* sumG, const float* sumB,
                           const float* wR, const float* wG, const float* wB,
                           DrizzleResult& out, long long& hR, long long& hG, long long& hB,
                           double& wsR, double& wsG, double& wsB) {
    const size_t N = static_cast<size_t>(outW) * outH;
    if (out.rgb.size() != N * 3) out.rgb.assign(N * 3, std::numeric_limits<float>::quiet_NaN());
    out.width = outW;
    out.height = outH;
    const double minWeight = 0.01;
    for (int r = 0; r < stripH; ++r) {
        const int y = y0 + r;
        if (y < 0 || y >= outH) continue;
        const size_t rowIn = static_cast<size_t>(r) * outW;
        const size_t rowOut = static_cast<size_t>(y) * outW;
        for (int x = 0; x < outW; ++x) {
            const size_t si = rowIn + x;
            const size_t oi = (rowOut + x) * 3;
            const float wr = wR[si], wg = wG[si], wb = wB[si];
            wsR += wr; wsG += wg; wsB += wb;
            if (wr > minWeight) out.rgb[oi + 0] = sumR[si] / wr; else ++hR;
            if (wg > minWeight) out.rgb[oi + 1] = sumG[si] / wg; else ++hG;
            if (wb > minWeight) out.rgb[oi + 2] = sumB[si] / wb; else ++hB;
        }
    }
}

void finalizeDrizzleOutput(int outW, int outH, DrizzleResult& out,
                           long long hR, long long hG, long long hB,
                           double wsR, double wsG, double wsB) {
    const size_t N = static_cast<size_t>(outW) * outH;
    out.width = outW;
    out.height = outH;
    if (out.rgb.size() != N * 3) out.rgb.assign(N * 3, std::numeric_limits<float>::quiet_NaN());
    out.stats.holeFractionR = static_cast<double>(hR) / static_cast<double>(N);
    out.stats.holeFractionG = static_cast<double>(hG) / static_cast<double>(N);
    out.stats.holeFractionB = static_cast<double>(hB) / static_cast<double>(N);
    out.stats.meanWeightR = wsR / static_cast<double>(N);
    out.stats.meanWeightG = wsG / static_cast<double>(N);
    out.stats.meanWeightB = wsB / static_cast<double>(N);
    if (hR + hG + hB > 0) {
        for (int iter = 0; iter < 400; ++iter) {
            long long remaining = 0, filledThis = 0;
            for (int y = 0; y < outH; ++y) {
                const int y0 = std::max(0, y - 1), y1 = std::min(outH - 1, y + 1);
                for (int x = 0; x < outW; ++x) {
                    const int x0 = std::max(0, x - 1), x1 = std::min(outW - 1, x + 1);
                    const size_t oi = (static_cast<size_t>(y) * outW + x) * 3;
                    for (int c = 0; c < 3; ++c) {
                        const float v = out.rgb[oi + c];
                        if (v == v) continue;
                        double sum = 0.0; int cnt = 0;
                        for (int yy = y0; yy <= y1; ++yy) {
                            const size_t rbase = static_cast<size_t>(yy) * outW * 3;
                            for (int xx = x0; xx <= x1; ++xx) {
                                if (xx == x && yy == y) continue;
                                const float q = out.rgb[rbase + static_cast<size_t>(xx) * 3 + c];
                                if (q == q) { sum += q; ++cnt; }
                            }
                        }
                        if (cnt > 0) { out.rgb[oi + c] = static_cast<float>(sum / cnt); ++filledThis; }
                        else ++remaining;
                    }
                }
            }
            if (remaining == 0 || filledThis == 0) break;
        }
        out.stats.holesFilled = hR + hG + hB;
        for (float& v : out.rgb) if (v != v) v = 0.0f;
    }
}

void finalizeDrizzlePlanes(int outW, int outH, const float* sumR, const float* sumG, const float* sumB,
                           const float* wR, const float* wG, const float* wB, DrizzleResult& out) {
    out.rgb.clear();
    out.rgb.shrink_to_fit();
    long long hR = 0, hG = 0, hB = 0;
    double wsR = 0.0, wsG = 0.0, wsB = 0.0;
    normalizeDrizzleStrip(outW, outH, 0, outH, sumR, sumG, sumB, wR, wG, wB, out,
                          hR, hG, hB, wsR, wsG, wsB);
    finalizeDrizzleOutput(outW, outH, out, hR, hG, hB, wsR, wsG, wsB);
}

}  // namespace astro
