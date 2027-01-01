#include "astro/registration.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <random>
#include <utility>

namespace astro {

namespace {

double medianOf(std::vector<float>& v) {
    if (v.empty()) return 0.0;
    size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + mid, v.end());
    double m = v[mid];
    if (v.size() % 2 == 0) {
        float lo = *std::max_element(v.begin(), v.begin() + mid);
        m = 0.5 * (m + lo);
    }
    return m;
}

bool solveLinear(double* A, double* b, int n) {
    // Gaussian elimination with partial pivoting; A is n*n row-major, b is n.
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double best = std::fabs(A[col * n + col]);
        for (int r = col + 1; r < n; ++r) {
            double v = std::fabs(A[r * n + col]);
            if (v > best) { best = v; piv = r; }
        }
        if (best < 1e-14) return false;
        if (piv != col) {
            for (int c = col; c < n; ++c) std::swap(A[col * n + c], A[piv * n + c]);
            std::swap(b[col], b[piv]);
        }
        const double diag = A[col * n + col];
        for (int r = col + 1; r < n; ++r) {
            const double f = A[r * n + col] / diag;
            if (f == 0.0) continue;
            for (int c = col; c < n; ++c) A[r * n + c] -= f * A[col * n + c];
            b[r] -= f * b[col];
        }
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = b[i];
        for (int c = i + 1; c < n; ++c) s -= A[i * n + c] * b[c];
        b[i] = s / A[i * n + i];
    }
    return true;
}

bool fitSimilarity(const std::vector<std::pair<Star, Star>>& pairs, int W, int H, Warp& out) {
    if (pairs.size() < 2) return false;
    double cx, cy, sc;
    Warp::normalization(W, H, cx, cy, sc);
    double A[16] = {0}, b[4] = {0};
    auto addRow = [&](const double r[4], double val) {
        for (int i = 0; i < 4; ++i) {
            b[i] += r[i] * val;
            for (int j = 0; j < 4; ++j) A[i * 4 + j] += r[i] * r[j];
        }
    };
    for (const auto& pr : pairs) {
        const double nx = (pr.first.x - cx) / sc;
        const double ny = (pr.first.y - cy) / sc;
        // x = a*nx - b*ny + tx ; y = b*nx + a*ny + ty
        const double rx[4] = {nx, -ny, 1.0, 0.0};
        const double ry[4] = {ny, nx, 0.0, 1.0};
        addRow(rx, pr.second.x);
        addRow(ry, pr.second.y);
    }
    if (!solveLinear(A, b, 4)) return false;
    out = Warp::make(1, W, H);
    out.ax[0] = b[2]; out.ax[1] = b[0]; out.ax[2] = -b[1];
    out.ay[0] = b[3]; out.ay[1] = b[1]; out.ay[2] = b[0];
    return true;
}

bool fitTranslation(const std::pair<Star, Star>& p1, const std::pair<Star, Star>& p2,
                    int W, int H, Warp& out) {
    // Similarity transform from two point pairs (p1.first->p1.second, p2.first->p2.second).
    const double v1x = p2.first.x - p1.first.x, v1y = p2.first.y - p1.first.y;
    const double w1x = p2.second.x - p1.second.x, w1y = p2.second.y - p1.second.y;
    const double denom = v1x * v1x + v1y * v1y;
    if (denom < 1e-6) return false;
    // Complex ratio w1 / v1 gives rotation + scale.
    const double aCoef = (w1x * v1x + w1y * v1y) / denom;
    const double bCoef = (w1y * v1x - w1x * v1y) / denom;
    double cx, cy, sc;
    Warp::normalization(W, H, cx, cy, sc);
    const double tx = aCoef * (cx - p1.first.x) - bCoef * (cy - p1.first.y) + p1.second.x;
    const double ty = bCoef * (cx - p1.first.x) + aCoef * (cy - p1.first.y) + p1.second.y;
    out = Warp::make(1, W, H);
    out.ax[0] = tx; out.ax[1] = aCoef * sc; out.ax[2] = -bCoef * sc;
    out.ay[0] = ty; out.ay[1] = bCoef * sc; out.ay[2] = aCoef * sc;
    return true;
}

struct StarGrid {
    double cell = 16.0;
    int gw = 0, gh = 0;
    const std::vector<Star>* stars = nullptr;
    std::vector<int> head;
    std::vector<int> next;

    StarGrid(const std::vector<Star>& s, double cellSize, int imgW, int imgH) : cell(cellSize), stars(&s) {
        gw = static_cast<int>(std::floor(imgW / cell)) + 4;
        gh = static_cast<int>(std::floor(imgH / cell)) + 4;
        if (gw < 1) gw = 1;
        if (gh < 1) gh = 1;
        head.assign(static_cast<size_t>(gw) * gh, -1);
        next.assign(s.size(), -1);
        for (int i = 0; i < static_cast<int>(s.size()); ++i) {
            const int cx = clampCell(static_cast<int>(std::floor(s[i].x / cell)) + 1, gw);
            const int cy = clampCell(static_cast<int>(std::floor(s[i].y / cell)) + 1, gh);
            const int idx = cy * gw + cx;
            next[i] = head[idx];
            head[idx] = i;
        }
    }
    static int clampCell(int v, int n) { return v < 0 ? 0 : (v >= n ? n - 1 : v); }

    int nearest(double x, double y, double maxDist) const {
        const int cx = static_cast<int>(std::floor(x / cell)) + 1;
        const int cy = static_cast<int>(std::floor(y / cell)) + 1;
        int best = -1;
        double bestD2 = maxDist * maxDist;
        for (int oy = -1; oy <= 1; ++oy) {
            const int gy = cy + oy;
            if (gy < 0 || gy >= gh) continue;
            for (int ox = -1; ox <= 1; ++ox) {
                const int gx = cx + ox;
                if (gx < 0 || gx >= gw) continue;
                for (int idx = head[gy * gw + gx]; idx >= 0; idx = next[idx]) {
                    const double dx = (*stars)[idx].x - x;
                    const double dy = (*stars)[idx].y - y;
                    const double d2 = dx * dx + dy * dy;
                    if (d2 <= bestD2) {
                        bestD2 = d2;
                        best = idx;
                    }
                }
            }
        }
        return best;
    }
};

struct VerifyResult {
    int inliers = 0;
    double rms = 0.0;
    std::vector<std::pair<Star, Star>> pairs;
};

VerifyResult verifyWarp(const Warp& w, const std::vector<Star>& refStars, int refLimit,
                        const std::vector<Star>& frameStars, const StarGrid& grid, double tol) {
    VerifyResult res;
    const int n = std::min(refLimit, static_cast<int>(refStars.size()));
    double sumSq = 0.0;
    for (int i = 0; i < n; ++i) {
        double x, y;
        w.map(refStars[i].x, refStars[i].y, x, y);
        const int j = grid.nearest(x, y, tol);
        if (j >= 0) {
            res.pairs.emplace_back(refStars[i], frameStars[j]);
            const double dx = frameStars[j].x - x;
            const double dy = frameStars[j].y - y;
            sumSq += dx * dx + dy * dy;
            res.inliers++;
        }
    }
    if (res.inliers > 0) res.rms = std::sqrt(sumSq / res.inliers);
    return res;
}

bool fitPolynomial(const std::vector<std::pair<Star, Star>>& pairs, int degree, int W, int H, Warp& out) {
    const int T = Warp::termCount(degree);
    if (static_cast<int>(pairs.size()) < T + 3) return false;
    double cx, cy, sc;
    Warp::normalization(W, H, cx, cy, sc);
    std::vector<double> AtA(T * T, 0.0), bx(T, 0.0), by(T, 0.0);
    for (const auto& pr : pairs) {
        const double nx = (pr.first.x - cx) / sc;
        const double ny = (pr.first.y - cy) / sc;
        double t[10];
        Warp::buildTerms(nx, ny, t);
        for (int i = 0; i < T; ++i) {
            bx[i] += t[i] * pr.second.x;
            by[i] += t[i] * pr.second.y;
            for (int j = 0; j < T; ++j) AtA[i * T + j] += t[i] * t[j];
        }
    }
    double trace = 0;
    for (int i = 0; i < T; ++i) trace += AtA[i * T + i];
    if (trace <= 0) return false;
    for (int i = 0; i < T; ++i) AtA[i * T + i] += trace * 1e-10;
    std::vector<double> Ax = AtA, Ay = AtA;
    if (!solveLinear(Ax.data(), bx.data(), T)) return false;
    if (!solveLinear(Ay.data(), by.data(), T)) return false;
    out = Warp::make(degree, W, H);
    for (int i = 0; i < T; ++i) {
        out.ax[i] = bx[i];
        out.ay[i] = by[i];
    }
    return true;
}

}  // namespace

std::vector<Star> detectStars(const uint16_t* cfa, int W, int H, const CfaPattern& pattern,
                              const StarDetectParams& params) {
    std::vector<Star> stars;
    if (!cfa || W < 32 || H < 32) return stars;
    int px1 = 0, py1 = 0, px2 = 0, py2 = 0;
    if (!pattern.parityForChannel(kGreen1, px1, py1) || !pattern.parityForChannel(kGreen2, px2, py2))
        return stars;

    const int hw = W / 2, hh = H / 2;
    if (hw < 24 || hh < 24) return stars;
    const size_t n = static_cast<size_t>(hw) * hh;
    std::vector<float> g(n);
    for (int y = 0; y < hh; ++y) {
        const uint16_t* row1 = cfa + static_cast<size_t>(2 * y + py1) * W;
        const uint16_t* row2 = cfa + static_cast<size_t>(2 * y + py2) * W;
        float* dst = g.data() + static_cast<size_t>(y) * hw;
        for (int x = 0; x < hw; ++x) {
            const uint16_t v1 = row1[2 * x + px1];
            const uint16_t v2 = row2[2 * x + px2];
            if (v1 == kInvalidU16 || v2 == kInvalidU16) {
                dst[x] = 0.0f;
            } else {
                dst[x] = 0.5f * (static_cast<float>(v1) + static_cast<float>(v2)) * (1.0f / kNormScale);
            }
        }
    }

    auto sampleStats = [&](const std::vector<float>& img, double& med, double& sigma) {
        std::vector<float> s;
        s.reserve(n / 5 + 16);
        for (size_t i = 0; i < n; i += 5) s.push_back(img[i]);
        med = medianOf(s);
        for (float& v : s) v = static_cast<float>(std::fabs(v - med));
        sigma = std::max(1e-7, 1.4826 * medianOf(s));
    };
    auto clampedAt = [&](const std::vector<float>& a, int x, int y) -> float {
        x = std::clamp(x, 0, hw - 1);
        y = std::clamp(y, 0, hh - 1);
        return a[static_cast<size_t>(y) * hw + x];
    };

    // Light 3x3 binomial smoothing (separable).
    std::vector<float> tmp(n), sm(n);
    for (int y = 0; y < hh; ++y)
        for (int x = 0; x < hw; ++x)
            tmp[static_cast<size_t>(y) * hw + x] = 0.25f * (clampedAt(g, x - 1, y) + 2.0f * clampedAt(g, x, y) + clampedAt(g, x + 1, y));
    for (int y = 0; y < hh; ++y)
        for (int x = 0; x < hw; ++x)
            sm[static_cast<size_t>(y) * hw + x] = 0.25f * (clampedAt(tmp, x, y - 1) + 2.0f * clampedAt(tmp, x, y) + clampedAt(tmp, x, y + 1));

    // Box-blurred background (radius 6 half-res pixels = 12 full-res pixels)
    // for local background subtraction: removes smooth gradients (Milky Way,
    // galaxy cores, nebulae) while keeping point sources.
    const int bgR = 6;
    std::vector<float> bgH(n), bg(n);
    for (int y = 0; y < hh; ++y) {
        const float* srow = sm.data() + static_cast<size_t>(y) * hw;
        float* drow = bgH.data() + static_cast<size_t>(y) * hw;
        double sum = 0;
        for (int k = -bgR; k <= bgR; ++k) sum += srow[std::clamp(k, 0, hw - 1)];
        for (int x = 0; x < hw; ++x) {
            drow[x] = static_cast<float>(sum / (2 * bgR + 1));
            sum += srow[std::min(hw - 1, x + bgR + 1)] - srow[std::max(0, x - bgR)];
        }
    }
    for (int y = 0; y < hh; ++y) {
        float* drow = bg.data() + static_cast<size_t>(y) * hw;
        for (int x = 0; x < hw; ++x) {
            double sum = 0;
            for (int k = -bgR; k <= bgR; ++k) sum += bgH[static_cast<size_t>(std::clamp(y + k, 0, hh - 1)) * hw + x];
            drow[x] = static_cast<float>(sum / (2 * bgR + 1));
        }
    }

    // High-pass image: point sources stand out as sharp positive peaks.
    std::vector<float> hp(n);
    for (size_t i = 0; i < n; ++i) hp[i] = sm[i] - bg[i];
    double hpMed = 0, hpSigma = 0;
    sampleStats(hp, hpMed, hpSigma);
    const double threshold = hpMed + params.sigmaThreshold * hpSigma;

    struct Cand { int x, y; float peak; };
    std::vector<Cand> cands;
    const int b = std::max(2, params.border) + 1;
    for (int y = b; y < hh - b; ++y) {
        for (int x = b; x < hw - b; ++x) {
            const float v = hp[static_cast<size_t>(y) * hw + x];
            if (v < threshold) continue;
            bool isMax = true;
            for (int dy = -1; dy <= 1 && isMax; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const float nv = hp[static_cast<size_t>(y + dy) * hw + (x + dx)];
                    if (nv > v || (nv == v && (dy < 0 || (dy == 0 && dx < 0)))) { isMax = false; break; }
                }
            }
            if (isMax) cands.push_back({x, y, v});
        }
    }

    // Sub-pixel centroids on the background-subtracted green image (5x5 window).
    std::vector<Star> found;
    found.reserve(cands.size());
    for (const Cand& c : cands) {
        const double localBg = bg[static_cast<size_t>(c.y) * hw + c.x];
        double sw = 0, sx = 0, sy = 0;
        bool missing = false;
        bool clipped = false;
        uint16_t rawMax = 0;
        const uint16_t clipLevel = static_cast<uint16_t>(0.97f * kNormScale);
        for (int dy = -2; dy <= 2 && !missing; ++dy) {
            const int yy = c.y + dy;
            if (yy < 0 || yy >= hh) continue;
            for (int dx = -2; dx <= 2; ++dx) {
                const int xx = c.x + dx;
                if (xx < 0 || xx >= hw) continue;
                const uint16_t r1 = cfa[static_cast<size_t>(2 * yy + py1) * W + (2 * xx + px1)];
                const uint16_t r2 = cfa[static_cast<size_t>(2 * yy + py2) * W + (2 * xx + px2)];
                if (r1 == kInvalidU16 || r2 == kInvalidU16) { missing = true; break; }
                if (r1 >= clipLevel || r2 >= clipLevel) clipped = true;
                rawMax = std::max(rawMax, std::max(r1, r2));
                const double gv = static_cast<double>(g[static_cast<size_t>(yy) * hw + xx]);
                const double val = std::max(0.0, gv - localBg);
                sw += val;
                sx += val * xx;
                sy += val * yy;
            }
        }
        if (missing || sw <= 0) continue;
        Star s;
        const double cx = sx / sw;
        const double cy = sy / sw;
        // Half-res pixel center (hx,hy) corresponds to full-res (2*hx+0.5, 2*hy+0.5).
        s.x = 2.0 * cx + 0.5;
        s.y = 2.0 * cy + 0.5;
        s.flux = sw;
        s.peak = c.peak;
        s.saturated = clipped;
        s.rawPeak = static_cast<float>(rawMax) / kNormScale;
        found.push_back(s);
    }
    // Keep all bright stars sorted by flux (clipped ones first): clipped
    // cores still give stable positions for RANSAC matching across frames
    // with different transparency. Unsaturated stars (rawPeak below 0.9) are
    // picked from the full list later for accurate least-squares refinement.
    std::vector<Star> ordered = found;
    std::sort(ordered.begin(), ordered.end(), [](const Star& a, const Star& b) { return a.flux > b.flux; });
    // Remove near-duplicates (within 3 full-res pixels).
    for (const Star& s : ordered) {
        bool dup = false;
        for (const Star& k : stars) {
            const double dx = s.x - k.x, dy = s.y - k.y;
            if (dx * dx + dy * dy < 9.0) { dup = true; break; }
        }
        if (!dup) {
            stars.push_back(s);
            if (static_cast<int>(stars.size()) >= params.maxStars) break;
        }
    }
    return stars;
}

RegistrationResult registerStars(const std::vector<Star>& refStars,
                                 const std::vector<Star>& frameStars,
                                 int canvasW, int canvasH,
                                 int degreeRequested,
                                 double tolPx) {
    RegistrationResult res;
    if (refStars.size() < 6 || frameStars.size() < 6) {
        res.message = "too few stars detected";
        return res;
    }
    const double cell = std::max(8.0, tolPx * 4.0);
    StarGrid grid(frameStars, cell, canvasW, canvasH);
    const int refLimit = std::min<int>(140, static_cast<int>(refStars.size()));
    const int checkCount = std::min<int>(120, static_cast<int>(refStars.size()));
    const int quickN = std::min<int>(32, static_cast<int>(refStars.size()));
    const int quickMin = std::max(5, quickN / 4);
    const int earlyStop = std::max(14, static_cast<int>(0.65 * checkCount));

    // RANSAC-style pair matching: a candidate transform is defined by two
    // star pairs of equal distance, invariant under translation/rotation/scale
    // (~1). Random sampling tolerates partially different star lists
    // (saturated / transient sources) between frames.
    const int nRef = std::min<int>(200, static_cast<int>(refStars.size()));
    const int nFrm = std::min<int>(250, static_cast<int>(frameStars.size()));
    struct SPair { int a, b; double len; };
    std::vector<SPair> refPairs, frmPairs;
    for (int i = 0; i < nRef; ++i)
        for (int j = i + 1; j < nRef; ++j) {
            const double dx = refStars[i].x - refStars[j].x, dy = refStars[i].y - refStars[j].y;
            const double len = std::sqrt(dx * dx + dy * dy);
            if (len >= 12.0) refPairs.push_back({i, j, len});
        }
    for (int i = 0; i < nFrm; ++i)
        for (int j = i + 1; j < nFrm; ++j) {
            const double dx = frameStars[i].x - frameStars[j].x, dy = frameStars[i].y - frameStars[j].y;
            const double len = std::sqrt(dx * dx + dy * dy);
            if (len >= 12.0) frmPairs.push_back({i, j, len});
        }
    if (refPairs.empty() || frmPairs.empty()) {
        res.message = "not enough star pairs";
        return res;
    }
    std::sort(frmPairs.begin(), frmPairs.end(), [](const SPair& x, const SPair& y) { return x.len < y.len; });

    Warp bestWarp;
    int bestInliers = 0;
    bool found = false;
    const long long maxCandidates = 400000;
    std::mt19937 rng(0xC0FFEEu);
    std::vector<std::pair<Star, Star>> two;
    two.reserve(2);

    for (long long iter = 0; iter < maxCandidates; ++iter) {
        if (found && bestInliers >= earlyStop) break;
        const SPair& rp = refPairs[rng() % refPairs.size()];
        const double lenR = rp.len;
        const double tolLen = 1.5 + 0.02 * lenR;
        auto itLo = std::lower_bound(frmPairs.begin(), frmPairs.end(), lenR - tolLen,
                                     [](const SPair& p, double v) { return p.len < v; });
        auto itHi = std::upper_bound(frmPairs.begin(), frmPairs.end(), lenR + tolLen,
                                     [](double v, const SPair& p) { return v < p.len; });
        if (itLo == itHi) continue;
        const SPair& fp = *(itLo + (rng() % static_cast<size_t>(itHi - itLo)));
        const int swapOrder = static_cast<int>(rng() & 1u);
        two.clear();
        if (swapOrder == 0) {
            two.emplace_back(refStars[rp.a], frameStars[fp.a]);
            two.emplace_back(refStars[rp.b], frameStars[fp.b]);
        } else {
            two.emplace_back(refStars[rp.a], frameStars[fp.b]);
            two.emplace_back(refStars[rp.b], frameStars[fp.a]);
        }
        Warp cand;
        if (!fitTranslation(two[0], two[1], canvasW, canvasH, cand)) continue;
        VerifyResult quick = verifyWarp(cand, refStars, quickN, frameStars, grid, tolPx);
        if (quick.inliers < quickMin) continue;
        VerifyResult vr = verifyWarp(cand, refStars, checkCount, frameStars, grid, tolPx);
        if (vr.inliers > bestInliers) {
            bestInliers = vr.inliers;
            bestWarp = cand;
            found = true;
        }
    }
    if (!found || bestInliers < 5) {
        res.message = "star matching failed (best inliers: " + std::to_string(bestInliers) + ")";
        return res;
    }

    // Match every reference star (up to maxStars) to the frame under a given
    // warp. With safeOnly, only stars with unclipped cores (rawPeak < 0.9) in
    // BOTH frames are used: their centroids are an order of magnitude more
    // accurate than clipped ones.
    auto collectPairs = [&](const Warp& w, double tol, bool safeOnly,
                            std::vector<std::pair<Star, Star>>& out) {
        out.clear();
        for (const Star& a : refStars) {
            double x, y;
            w.map(a.x, a.y, x, y);
            const int j = grid.nearest(x, y, tol);
            if (j < 0) continue;
            const Star& b = frameStars[j];
            if (safeOnly) {
                if (a.saturated || b.saturated) continue;
                if (a.rawPeak >= 0.90f || b.rawPeak >= 0.90f) continue;
            }
            out.emplace_back(a, b);
        }
    };
    auto rmsOfPairs = [&](const Warp& w, const std::vector<std::pair<Star, Star>>& pairs) {
        if (pairs.empty()) return 0.0;
        double sum = 0.0;
        for (const auto& pr : pairs) {
            double x, y;
            w.map(pr.first.x, pr.first.y, x, y);
            const double dx = pr.second.x - x, dy = pr.second.y - y;
            sum += dx * dx + dy * dy;
        }
        return std::sqrt(sum / static_cast<double>(pairs.size()));
    };

    auto capBrightest = [](std::vector<std::pair<Star, Star>>& pairs, size_t maxN) {
        if (pairs.size() <= maxN) return;
        std::nth_element(pairs.begin(), pairs.begin() + maxN, pairs.end(),
                         [](const std::pair<Star, Star>& a, const std::pair<Star, Star>& b) {
                             return std::min(a.first.flux, a.second.flux) > std::min(b.first.flux, b.second.flux);
                         });
        pairs.resize(maxN);
    };

    // Refine similarity using unsaturated stars (ICP-like tightening), with a
    // robust residual clip at the end.
    Warp sim = bestWarp;
    std::vector<std::pair<Star, Star>> safePairs, finalPairs;
    bool haveRobust = false;
    double robustRms = 0.0;
    for (int it = 0; it < 5; ++it) {
        const double tol = (it == 0) ? 3.0 : ((it == 1) ? 2.0 : 1.4);
        collectPairs(sim, tol, true, safePairs);
        if (safePairs.size() >= 12) capBrightest(safePairs, 300);
        else collectPairs(sim, tol, false, safePairs);
        if (safePairs.size() < 6) break;
        Warp next;
        if (!fitSimilarity(safePairs, canvasW, canvasH, next)) break;
        sim = next;
        if (safePairs.size() >= 10) haveRobust = true;
    }
    if (haveRobust) {
        collectPairs(sim, 2.0, true, finalPairs);
        capBrightest(finalPairs, 300);
        if (finalPairs.size() >= 10) {
            // One outlier-clipping pass: reject stars with centroid residuals
            // far above the robust spread (cosmic rays, blends, artifacts).
            Warp fit;
            if (fitSimilarity(finalPairs, canvasW, canvasH, fit)) {
                std::vector<double> resAbs;
                resAbs.reserve(finalPairs.size());
                for (const auto& pr : finalPairs) {
                    double x, y;
                    fit.map(pr.first.x, pr.first.y, x, y);
                    resAbs.push_back(std::hypot(pr.second.x - x, pr.second.y - y));
                }
                std::vector<float> medV(resAbs.begin(), resAbs.end());
                std::nth_element(medV.begin(), medV.begin() + medV.size() / 2, medV.end());
                const double med = medV[medV.size() / 2];
                for (float& v : medV) v = static_cast<float>(std::fabs(v - med));
                std::nth_element(medV.begin(), medV.begin() + medV.size() / 2, medV.end());
                const double mad = 1.4826 * medV[medV.size() / 2];
                const double thr = std::max(4.0 * mad, 0.25);
                std::vector<std::pair<Star, Star>> inliers;
                inliers.reserve(finalPairs.size());
                for (size_t i = 0; i < finalPairs.size(); ++i)
                    if (resAbs[i] <= thr) inliers.push_back(finalPairs[i]);
                if (inliers.size() >= 8) {
                    Warp fit2;
                    if (fitSimilarity(inliers, canvasW, canvasH, fit2)) {
                        fit = fit2;
                        finalPairs.swap(inliers);
                    }
                }
                sim = fit;
                robustRms = rmsOfPairs(sim, finalPairs);
            }
        } else {
            haveRobust = false;
        }
    }

    VerifyResult simRes = verifyWarp(sim, refStars, refLimit, frameStars, grid, 2.0);
    if (!haveRobust) {
        // Fallback for sparse star fields: classic ICP on all inliers.
        for (int it = 0; it < 4; ++it) {
            simRes = verifyWarp(sim, refStars, refLimit, frameStars, grid, tolPx);
            if (simRes.inliers < 5) break;
            Warp next;
            if (!fitSimilarity(simRes.pairs, canvasW, canvasH, next)) break;
            sim = next;
        }
        simRes = verifyWarp(sim, refStars, refLimit, frameStars, grid, tolPx);
        if (simRes.inliers < 5) {
            res.message = "similarity refinement failed";
            return res;
        }
        robustRms = simRes.rms;
        finalPairs = simRes.pairs;
    }
    res.ok = true;
    res.warp = sim;
    res.method = "similarity";
    res.inliers = std::max(simRes.inliers, static_cast<int>(finalPairs.size()));
    if (res.inliers > refLimit) res.inliers = refLimit;
    res.checked = refLimit;
    res.rms = robustRms;

    // Optional polynomial refinement, also on the brightest unsaturated pairs.
    if (degreeRequested >= 2) {
        const int deg = std::min(degreeRequested, 3);
        const int T = Warp::termCount(deg);
        Warp poly = sim;
        std::vector<std::pair<Star, Star>> ppairs = finalPairs;
        bool polyOk = false;
        if (static_cast<int>(ppairs.size()) >= T + 4) {
            for (int it = 0; it < 3; ++it) {
                Warp next;
                if (!fitPolynomial(ppairs, deg, canvasW, canvasH, next)) break;
                poly = next;
                std::vector<std::pair<Star, Star>> nextPairs;
                collectPairs(poly, 1.5, true, nextPairs);
                capBrightest(nextPairs, 300);
                if (static_cast<int>(nextPairs.size()) < T + 4) break;
                polyOk = true;
                ppairs.swap(nextPairs);
            }
            if (polyOk) {
                Warp next;
                if (fitPolynomial(ppairs, deg, canvasW, canvasH, next)) {
                    poly = next;
                    const double polyRms = rmsOfPairs(poly, ppairs);
                    const double simRms = rmsOfPairs(sim, ppairs);
                    if (polyRms < simRms) {
                        res.warp = poly;
                        res.method = deg == 2 ? "poly2" : "poly3";
                        res.rms = polyRms;
                    }
                }
            }
        }
    }
    // Reject weak/ambiguous matches.
    const int minInliers = std::max(10, static_cast<int>(0.15 * std::max(1, res.checked)));
    if (res.inliers < minInliers || res.rms > 1.5) {
        res.ok = false;
        res.message = "registration quality too low (inliers " + std::to_string(res.inliers) + "/" +
                      std::to_string(res.checked) + ", rms " + std::to_string(res.rms) + " px)";
    }
    return res;
}


double frameQualityWeight(int inliers, int checked, double rms) {
    const double inlierFrac = checked > 0 ? std::clamp(static_cast<double>(inliers) / checked, 0.0, 1.0) : 0.0;
    const double r = std::max(0.0, rms);
    const double rmsFactor = 1.0 / (1.0 + (r / 0.75) * (r / 0.75));
    return std::clamp(inlierFrac * rmsFactor, 0.05, 1.0);
}

bool frameQualityOutlier(int inliers, int checked, double rms,
                         double medianInliers, double medianRms) {
    (void)checked;
    const double inlierLimit = std::max(8.0, 0.5 * medianInliers);
    const double rmsLimit = std::max(1.0, 4.0 * medianRms);
    return static_cast<double>(inliers) < inlierLimit || rms > rmsLimit;
}

}  // namespace astro
