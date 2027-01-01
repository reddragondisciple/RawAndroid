#include "astro/develop.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

namespace astro {

namespace {

inline float srgbEncode(double x) {
    if (x <= 0.0) return 0.0f;
    if (x >= 1.0) return 1.0f;
    const double v = (x <= 0.0031308) ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
    return static_cast<float>(std::clamp(v, 0.0, 1.0));
}


// Generalized Hyperbolic Stretch (GHS): symmetric hyperbolic transfer curve
// with shadow/highlight protection, after David Payne / PixInsight GHS.
struct GhsTransform {
    bool identity = true;
    double a1 = 0, b1 = 0;
    double a2 = 0, b2 = 0, c2 = 0, d2 = 0, e2 = 0;
    double a3 = 0, b3 = 0, c3 = 0, d3 = 0, e3 = 0;
    double a4 = 0, b4 = 0;
    double lp = 0, sp = 0, hp = 1;

    void init(double orgD, double B, double SP, double LP, double HP) {
        identity = true;
        SP = std::clamp(SP, 0.0, 1.0);
        LP = std::clamp(LP, 0.0, SP);
        HP = std::clamp(HP, SP, 1.0);
        B = std::clamp(B, 0.05, 15.0);
        orgD = std::clamp(orgD, 0.0, 20.0);
        if (orgD < 1e-6) return;
        const double D = std::exp(orgD) - 1.0;
        if (D < 1e-9) return;
        const double qlp = std::pow(1.0 + D * B * (SP - LP), -1.0 / B);
        const double q0 = qlp - D * LP * std::pow(1.0 + D * B * (SP - LP), -(1.0 + B) / B);
        const double qwp = 2.0 - std::pow(1.0 + D * B * (HP - SP), -1.0 / B);
        const double q1 = qwp + D * (1.0 - HP) * std::pow(1.0 + D * B * (HP - SP), -(1.0 + B) / B);
        const double q = 1.0 / (q1 - q0);
        if (!std::isfinite(q)) return;
        a1 = 0.0;
        b1 = D * std::pow(1.0 + D * B * (SP - LP), -(1.0 + B) / B) * q;
        a2 = -q0 * q;
        b2 = q;
        c2 = 1.0 + D * B * SP;
        d2 = -D * B;
        e2 = -1.0 / B;
        a3 = (2.0 - q0) * q;
        b3 = -q;
        c3 = 1.0 - D * B * SP;
        d3 = D * B;
        e3 = -1.0 / B;
        a4 = (qwp - q0 - D * HP * std::pow(1.0 + D * B * (HP - SP), -(B + 1.0) / B)) * q;
        b4 = D * std::pow(1.0 + D * B * (HP - SP), -(B + 1.0) / B) * q;
        lp = LP;
        sp = SP;
        hp = HP;
        identity = false;
    }

    double apply(double x) const {
        x = std::clamp(x, 0.0, 1.0);
        if (identity) return x;
        double y;
        if (x < lp) {
            y = a1 + b1 * x;
        } else if (x < sp) {
            const double base = std::max(1e-12, c2 + d2 * x);
            y = a2 + b2 * std::pow(base, e2);
        } else if (x < hp) {
            const double base = std::max(1e-12, c3 + d3 * x);
            y = a3 + b3 * std::pow(base, e3);
        } else {
            y = a4 + b4 * x;
        }
        return std::clamp(y, 0.0, 1.0);
    }
};

double percentile(std::vector<float>& v, double p) {
    if (v.empty()) return 0.0;
    const double t = p * static_cast<double>(v.size() - 1);
    const size_t i = std::min(v.size() - 1, static_cast<size_t>(t));
    std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[i];
}

void computeWbGains(const std::vector<float>& master, int W, int H, const CfaPattern& cfa,
                    const float preMul[4], const std::string& wb, double gain[4]) {
    gain[0] = gain[1] = gain[2] = gain[3] = 1.0;
    if (wb == "camera") {
        if (preMul[1] > 1e-6f) {
            gain[kRed] = preMul[0] / preMul[1];
            gain[kBlue] = preMul[2] / preMul[1];
        }
    } else if (wb == "neutral") {
        const size_t N = static_cast<size_t>(W) * H;
        std::vector<float> vals[4];
        for (size_t i = 0; i < N; i += 17) {
            const float v = master[i];
            if (std::isnan(v) || v <= 0.0002f || v > 0.5f) continue;
            const int x = static_cast<int>(i % W), y = static_cast<int>(i / W);
            vals[cfa.channel(x, y)].push_back(v);
        }
        double med[4] = {0, 0, 0, 0};
        bool ok = true;
        for (int c = 0; c < 4; ++c) {
            if (vals[c].empty()) { ok = false; break; }
            med[c] = percentile(vals[c], 0.5);
            if (med[c] <= 1e-7) { ok = false; break; }
        }
        if (ok) {
            const double gMedian = 0.5 * (med[kGreen1] + med[kGreen2]);
            gain[kRed] = std::clamp(gMedian / med[kRed], 0.1, 10.0);
            gain[kGreen1] = std::clamp(gMedian / med[kGreen1], 0.1, 10.0);
            gain[kGreen2] = std::clamp(gMedian / med[kGreen2], 0.1, 10.0);
            gain[kBlue] = std::clamp(gMedian / med[kBlue], 0.1, 10.0);
            // Pure sky-median white balance (airglow is greenish) leaves the
            // galaxy looking neutral/magenta. Blend a fraction toward the
            // camera's daylight WB for natural warm starlight; the sky itself
            // is neutralized afterwards in linear sRGB, so the background stays
            // grey while objects keep their natural colour.
            if (preMul[1] > 1e-6f) {
                const double camR = preMul[0] / preMul[1];
                const double camB = preMul[2] / preMul[1];
                constexpr double kWbDaylight = 0.35;
                if (gain[kRed] < 8.0 && gain[kBlue] < 8.0 && camR > 0.1 && camB > 0.1) {
                    gain[kRed] = std::pow(gain[kRed], 1.0 - kWbDaylight) * std::pow(camR, kWbDaylight);
                    gain[kBlue] = std::pow(gain[kBlue], 1.0 - kWbDaylight) * std::pow(camB, kWbDaylight);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Background gradient model (DBE): robust degree-3 2D polynomial per CFA
// channel fitted to tile medians of the linear CFA master.
// ---------------------------------------------------------------------------
constexpr int kBgDegree = 3;
constexpr int kBgTerms = (kBgDegree + 1) * (kBgDegree + 2) / 2;

void buildBgTerms(double nx, double ny, double t[kBgTerms]) {
    double px[kBgDegree + 1], py[kBgDegree + 1];
    px[0] = py[0] = 1.0;
    for (int i = 1; i <= kBgDegree; ++i) {
        px[i] = px[i - 1] * nx;
        py[i] = py[i - 1] * ny;
    }
    int k = 0;
    for (int d = 0; d <= kBgDegree; ++d)
        for (int i = d; i >= 0; --i) t[k++] = px[i] * py[d - i];
}

constexpr int kGridNX = 25;
constexpr int kGridNY = 17;

struct BackgroundModel {
    int W = 0, H = 0;
    bool valid = false;
    bool hasGrid = false;
    double coef[4][kBgTerms] = {};
    double offset[4] = {0, 0, 0, 0};
    double ref[4] = {0, 0, 0, 0}; // global sky level per CFA channel
    std::vector<double> gx, gy;
    std::vector<double> grid[4]; // grid[ch][j*nx + i]

    double evalPoly(double x, double y, int ch) const {
        const double nx = (x - 0.5 * (W - 1)) / (0.5 * W);
        const double ny = (y - 0.5 * (H - 1)) / (0.5 * H);
        double t[kBgTerms];
        buildBgTerms(nx, ny, t);
        double v = offset[ch];
        for (int i = 0; i < kBgTerms; ++i) v += coef[ch][i] * t[i];
        return v;
    }

    double eval(int x, int y, int ch) const {
        if (!valid) return 0.0;
        double v = 0.0;
        if (hasGrid && gx.size() >= 2 && gy.size() >= 2 && grid[ch].size() == gx.size() * gy.size()) {
            const int nx = static_cast<int>(gx.size());
            const int ny = static_cast<int>(gy.size());
            const double tx = (x - gx.front()) / (gx[1] - gx.front());
            const double ty = (y - gy.front()) / (gy[1] - gy.front());
            int ix = static_cast<int>(std::floor(tx));
            int iy = static_cast<int>(std::floor(ty));
            ix = std::clamp(ix, 0, nx - 2);
            iy = std::clamp(iy, 0, ny - 2);
            const double fx = tx - ix;
            const double fy = ty - iy;
            const std::vector<double>& g = grid[ch];
            const double v00 = g[iy * nx + ix], v10 = g[iy * nx + ix + 1];
            const double v01 = g[(iy + 1) * nx + ix], v11 = g[(iy + 1) * nx + ix + 1];
            v = v00 * (1 - fx) * (1 - fy) + v10 * fx * (1 - fy) + v01 * (1 - fx) * fy + v11 * fx * fy;
        } else {
            v = evalPoly(x, y, ch);
        }
        return v > 0.0 ? v : 0.0;
    }

    double correct(double raw, int x, int y, int ch) const {
        if (!valid) return raw;
        return raw - eval(x, y, ch);
    }
};

bool solveDense(std::vector<double>& A, std::vector<double>& b, int n) {
    // A is n*n row-major, b is n; Gaussian elimination with partial pivoting.
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double best = std::fabs(A[col * n + col]);
        for (int r = col + 1; r < n; ++r) {
            const double v = std::fabs(A[r * n + col]);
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
        double sum = b[i];
        for (int c = i + 1; c < n; ++c) sum -= A[i * n + c] * b[c];
        b[i] = sum / A[i * n + i];
    }
    return true;
}

BackgroundModel fitBackground(const std::vector<float>& master, int W, int H, const CfaPattern& cfa) {
    BackgroundModel model;
    model.W = W;
    model.H = H;
    struct Pt { double nx, ny, v; };
    const int tile = std::max(48, std::min(W, H) / 20);
    // Odd sampling step so that consecutive samples cycle through all four
    // Bayer parities (an even step would only ever sample one channel per tile).
    int step = std::max(3, tile / 24);
    if ((step & 1) == 0) ++step;

    // Local background grid: nodes with dedicated thin strips at the borders
    // (centres just a few pixels inside the frame) so steep vignetting at the
    // edges is represented directly instead of being extrapolated.
    const int xm = std::max(3, std::min(14, std::min(W, H) / 200));
    const int ym = xm;
    const int NX = (W >= 96 && H >= 64) ? std::min(kGridNX, std::max(5, W / 64)) : 0;
    const int NY = (W >= 96 && H >= 64) ? std::min(kGridNY, std::max(5, H / 64)) : 0;
    if (NX >= 2 && NY >= 2) {
        const double sx = (W - 1 - 2.0 * xm) / (NX - 1);
        const double sy = (H - 1 - 2.0 * ym) / (NY - 1);
        model.gx.resize(NX);
        model.gy.resize(NY);
        for (int i = 0; i < NX; ++i) model.gx[i] = xm + i * sx;
        for (int j = 0; j < NY; ++j) model.gy[j] = ym + j * sy;
    }

    // Global sky level per CFA channel (for synthetic flat-field normalization).
    {
        std::vector<float> vals[4];
        for (size_t i = 0; i < static_cast<size_t>(W) * H; i += 13) {
            const float v = master[i];
            if (std::isnan(v) || v <= 0.0002f || v > 0.5f) continue;
            const int x = static_cast<int>(i % W), y = static_cast<int>(i / W);
            vals[cfa.channel(x, y)].push_back(v);
        }
        for (int ch = 0; ch < 4; ++ch)
            if (!vals[ch].empty()) model.ref[ch] = percentile(vals[ch], 0.5);
    }

    const int nNodes = (NX >= 2 && NY >= 2) ? NX * NY : 0;
    std::vector<double> rawNodes[4], polyNodes[4];
    std::vector<uint8_t> haveNode[4];
    double thrNodeCh[4] = {0.0012, 0.0012, 0.0012, 0.0012};

    bool any = false;
    for (int ch = 0; ch < 4; ++ch) {
        std::vector<Pt> pts;
        for (int y0 = 0; y0 < H; y0 += tile) {
            const int y1 = std::min(H, y0 + tile);
            for (int x0 = 0; x0 < W; x0 += tile) {
                const int x1 = std::min(W, x0 + tile);
                std::vector<float> vals;
                for (int y = y0; y < y1; y += step) {
                    for (int x = x0; x < x1; x += step) {
                        if (cfa.channel(x, y) != ch) continue;
                        const float v = master[static_cast<size_t>(y) * W + x];
                        if (std::isnan(v) || v <= 0.00005f || v > 0.7f) continue;
                        vals.push_back(v);
                    }
                }
                if (vals.size() < 6) continue;
                const double med = percentile(vals, 0.5);
                const double cx = 0.5 * (x0 + x1 - 1);
                const double cy = 0.5 * (y0 + y1 - 1);
                pts.push_back({(cx - 0.5 * (W - 1)) / (0.5 * W), (cy - 0.5 * (H - 1)) / (0.5 * H), med});
            }
        }
        if (pts.size() < static_cast<size_t>(kBgTerms + 2)) continue;
        auto fit = [&](const std::vector<Pt>& use, double coef[kBgTerms]) -> bool {
            if (use.size() < static_cast<size_t>(kBgTerms + 1)) return false;
            std::vector<double> A(kBgTerms * kBgTerms, 0.0), b(kBgTerms, 0.0);
            for (const Pt& p : use) {
                double t[kBgTerms];
                buildBgTerms(p.nx, p.ny, t);
                for (int i = 0; i < kBgTerms; ++i) {
                    b[i] += t[i] * p.v;
                    for (int j = 0; j < kBgTerms; ++j) A[i * kBgTerms + j] += t[i] * t[j];
                }
            }
            double trace = 0.0;
            for (int i = 0; i < kBgTerms; ++i) trace += A[i * kBgTerms + i];
            for (int i = 0; i < kBgTerms; ++i) A[i * kBgTerms + i] += trace * 1e-10;
            if (!solveDense(A, b, kBgTerms)) return false;
            for (int i = 0; i < kBgTerms; ++i) coef[i] = b[i];
            return true;
        };
        double coef[kBgTerms] = {};
        if (!fit(pts, coef)) continue;
        std::vector<double> signedResid(pts.size());
        std::vector<float> absRes(pts.size());
        for (size_t i = 0; i < pts.size(); ++i) {
            double t[kBgTerms];
            buildBgTerms(pts[i].nx, pts[i].ny, t);
            double pred = 0.0;
            for (int k = 0; k < kBgTerms; ++k) pred += coef[k] * t[k];
            signedResid[i] = pts[i].v - pred;
            absRes[i] = static_cast<float>(std::fabs(signedResid[i]));
        }
        const double mad = percentile(absRes, 0.5);
        const double thr = std::max(2.5 * 1.4826 * mad, 0.0005);
        std::vector<Pt> inliers;
        for (size_t i = 0; i < pts.size(); ++i) {
            // Reject only positive outliers (galaxy core, bright nebulae, dense
            // star clusters); negative residuals are background vignetting.
            if (signedResid[i] <= thr) inliers.push_back(pts[i]);
        }
        double coef2[kBgTerms] = {};
        if (inliers.size() >= static_cast<size_t>(kBgTerms + 2) && fit(inliers, coef2)) {
            for (int i = 0; i < kBgTerms; ++i) coef[i] = coef2[i];
        }
        for (int i = 0; i < kBgTerms; ++i) model.coef[ch][i] = coef[i];

        // Residual per-channel sky median (used as the fallback polynomial offset).
        std::vector<float> residuals;
        residuals.reserve(static_cast<size_t>(W / 6 + 1) * static_cast<size_t>(H / 6 + 1));
        for (int y = 0; y < H; y += 3) {
            for (int x = 0; x < W; x += 3) {
                if (cfa.channel(x, y) != ch) continue;
                const float raw = master[static_cast<size_t>(y) * W + x];
                if (std::isnan(raw)) continue;
                residuals.push_back(static_cast<float>(raw - model.evalPoly(x, y, ch)));
            }
        }
        if (!residuals.empty()) model.offset[ch] = percentile(residuals, 0.5);

        // Build raw local node medians for this channel (validity and
        // neighbour interpolation are resolved jointly across channels below).
        if (NX >= 2 && NY >= 2) {
            const double sx = model.gx[1] - model.gx[0];
            const double sy = model.gy[1] - model.gy[0];
            rawNodes[ch].assign(nNodes, 0.0);
            polyNodes[ch].assign(nNodes, 0.0);
            haveNode[ch].assign(nNodes, 0);
            std::vector<double> resNode(nNodes, 0.0);
            for (int j = 0; j < NY; ++j) {
                for (int i = 0; i < NX; ++i) {
                    const int idx = j * NX + i;
                    const double nx = model.gx[i], ny = model.gy[j];
                    const bool bx = (i == 0 || i == NX - 1);
                    const bool by = (j == 0 || j == NY - 1);
                    const int cx = static_cast<int>(std::lround(nx));
                    const int cy = static_cast<int>(std::lround(ny));
                    const int hx = bx ? xm : static_cast<int>(std::min(36.0, sx * 0.42));
                    const int hy = by ? ym : static_cast<int>(std::min(36.0, sy * 0.42));
                    const int x0 = bx ? (i == 0 ? 0 : W - 1 - 2 * xm) : std::max(0, cx - hx);
                    const int x1 = bx ? (i == 0 ? std::min(W, 2 * xm + 1) : W) : std::min(W, cx + hx + 1);
                    const int y0 = by ? (j == 0 ? 0 : H - 1 - 2 * ym) : std::max(0, cy - hy);
                    const int y1 = by ? (j == 0 ? std::min(H, 2 * ym + 1) : H) : std::min(H, cy + hy + 1);
                    std::vector<float> vals;
                    vals.reserve(static_cast<size_t>(std::max(0, x1 - x0)) * static_cast<size_t>(std::max(0, y1 - y0)) / 4 + 16);
                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            if (cfa.channel(x, y) != ch) continue;
                            const float v = master[static_cast<size_t>(y) * W + x];
                            if (std::isnan(v) || v <= 0.00002f || v > 0.7f) continue;
                            vals.push_back(v);
                        }
                    }
                    polyNodes[ch][idx] = std::max(0.0, model.evalPoly(nx, ny, ch));
                    if (vals.size() >= 8) {
                        rawNodes[ch][idx] = percentile(vals, 0.5);
                        haveNode[ch][idx] = 1;
                        resNode[idx] = rawNodes[ch][idx] - polyNodes[ch][idx];
                    }
                }
            }
            std::vector<float> absResNode;
            for (int idx = 0; idx < nNodes; ++idx)
                if (haveNode[ch][idx]) absResNode.push_back(static_cast<float>(std::fabs(resNode[idx])));
            double madNode = 0.0005;
            if (!absResNode.empty()) madNode = 1.4826 * percentile(absResNode, 0.5);
            thrNodeCh[ch] = std::max(3.5 * madNode, 0.0012);
        }
        any = true;
    }

    // Resolve node validity jointly across channels: a galaxy/nebula/stars
    // raise the background in all channels, so rejecting a node in one channel
    // but keeping it in another would create coloured blotches. Invalid nodes
    // are filled by harmonic interpolation from the surrounding valid sky
    // nodes (preserving the local background colour ratio).
    if (nNodes > 0) {
        std::vector<uint8_t> valid(nNodes, 1);
        for (int idx = 0; idx < nNodes; ++idx) {
            for (int ch = 0; ch < 4; ++ch) {
                if (rawNodes[ch].empty() || !haveNode[ch][idx]) {
                    valid[idx] = 0;
                    break;
                }
                if (rawNodes[ch][idx] - polyNodes[ch][idx] > thrNodeCh[ch]) {
                    valid[idx] = 0;
                    break;
                }
            }
        }
        int validCount = 0;
        for (uint8_t v : valid) validCount += v;
        if (validCount < 6) {
            std::fill(valid.begin(), valid.end(), 1);
        }
        for (int ch = 0; ch < 4; ++ch) {
            if (rawNodes[ch].empty()) continue;
            std::vector<double> g(nNodes, 0.0);
            for (int idx = 0; idx < nNodes; ++idx)
                g[idx] = valid[idx] ? rawNodes[ch][idx] : polyNodes[ch][idx];
            // Harmonic (Laplace) fill of invalid nodes inside the valid boundary.
            for (int it = 0; it < 400; ++it) {
                double maxDiff = 0.0;
                for (int j = 0; j < NY; ++j) {
                    for (int i = 0; i < NX; ++i) {
                        const int idx = j * NX + i;
                        if (valid[idx]) continue;
                        double sum = 0.0;
                        int cnt = 0;
                        if (i > 0) { sum += g[idx - 1]; ++cnt; }
                        if (i + 1 < NX) { sum += g[idx + 1]; ++cnt; }
                        if (j > 0) { sum += g[idx - NX]; ++cnt; }
                        if (j + 1 < NY) { sum += g[idx + NX]; ++cnt; }
                        if (cnt == 0) continue;
                        const double nv = sum / cnt;
                        maxDiff = std::max(maxDiff, std::fabs(nv - g[idx]));
                        g[idx] = nv;
                    }
                }
                if (maxDiff < 1e-9) break;
            }
            model.grid[ch] = std::move(g);
        }
    }
    model.valid = any;
    bool gridsOk = true;
    for (int ch = 0; ch < 4; ++ch)
        if (model.grid[ch].size() != model.gx.size() * model.gy.size()) gridsOk = false;
    model.hasGrid = (NX >= 2 && NY >= 2 && gridsOk);
    return model;
}

// DBE background model for a linear RGB drizzle master (3 channels, every
// pixel has a value in each channel). Same robust polynomial + 25x17 local
// node grid with joint channel rejection and harmonic fill as the CFA version.
BackgroundModel fitBackgroundRgb(const float* rgb, int W, int H) {
    BackgroundModel model;
    model.W = W;
    model.H = H;
    struct Pt { double nx, ny, v; };
    const int tile = std::max(48, std::min(W, H) / 20);
    const int step = std::max(3, tile / 24);
    const int xm = std::max(3, std::min(14, std::min(W, H) / 200));
    const int ym = xm;
    const int NX = (W >= 96 && H >= 64) ? std::min(kGridNX, std::max(5, W / 64)) : 0;
    const int NY = (W >= 96 && H >= 64) ? std::min(kGridNY, std::max(5, H / 64)) : 0;
    if (NX >= 2 && NY >= 2) {
        const double sx = (W - 1 - 2.0 * xm) / (NX - 1);
        const double sy = (H - 1 - 2.0 * ym) / (NY - 1);
        model.gx.resize(NX);
        model.gy.resize(NY);
        for (int i = 0; i < NX; ++i) model.gx[i] = xm + i * sx;
        for (int j = 0; j < NY; ++j) model.gy[j] = ym + j * sy;
    }
    const int nNodes = (NX >= 2 && NY >= 2) ? NX * NY : 0;
    std::vector<double> rawNodes[4], polyNodes[4];
    std::vector<uint8_t> haveNode[4];
    double thrNodeCh[4] = {0.0012, 0.0012, 0.0012, 0.0012};
    bool any = false;
    for (int ch = 0; ch < 3; ++ch) {
        std::vector<Pt> pts;
        for (int y0 = 0; y0 < H; y0 += tile) {
            const int y1 = std::min(H, y0 + tile);
            for (int x0 = 0; x0 < W; x0 += tile) {
                const int x1 = std::min(W, x0 + tile);
                std::vector<float> vals;
                for (int y = y0; y < y1; y += step) {
                    for (int x = x0; x < x1; x += step) {
                        const float v = rgb[(static_cast<size_t>(y) * W + x) * 3 + ch];
                        if (std::isnan(v) || v <= 0.00005f || v > 0.7f) continue;
                        vals.push_back(v);
                    }
                }
                if (vals.size() < 6) continue;
                const double med = percentile(vals, 0.5);
                const double cx = 0.5 * (x0 + x1 - 1);
                const double cy = 0.5 * (y0 + y1 - 1);
                pts.push_back({(cx - 0.5 * (W - 1)) / (0.5 * W), (cy - 0.5 * (H - 1)) / (0.5 * H), med});
            }
        }
        if (pts.size() < static_cast<size_t>(kBgTerms + 2)) continue;
        auto fit = [&](const std::vector<Pt>& use, double coef[kBgTerms]) -> bool {
            if (use.size() < static_cast<size_t>(kBgTerms + 1)) return false;
            std::vector<double> A(kBgTerms * kBgTerms, 0.0), b(kBgTerms, 0.0);
            for (const Pt& p : use) {
                double t[kBgTerms];
                buildBgTerms(p.nx, p.ny, t);
                for (int i = 0; i < kBgTerms; ++i) {
                    b[i] += t[i] * p.v;
                    for (int j = 0; j < kBgTerms; ++j) A[i * kBgTerms + j] += t[i] * t[j];
                }
            }
            double trace = 0.0;
            for (int i = 0; i < kBgTerms; ++i) trace += A[i * kBgTerms + i];
            for (int i = 0; i < kBgTerms; ++i) A[i * kBgTerms + i] += trace * 1e-10;
            if (!solveDense(A, b, kBgTerms)) return false;
            for (int i = 0; i < kBgTerms; ++i) coef[i] = b[i];
            return true;
        };
        double coef[kBgTerms] = {};
        if (!fit(pts, coef)) continue;
        std::vector<double> signedResid(pts.size());
        std::vector<float> absRes(pts.size());
        for (size_t i = 0; i < pts.size(); ++i) {
            double t[kBgTerms];
            buildBgTerms(pts[i].nx, pts[i].ny, t);
            double pred = 0.0;
            for (int k = 0; k < kBgTerms; ++k) pred += coef[k] * t[k];
            signedResid[i] = pts[i].v - pred;
            absRes[i] = static_cast<float>(std::fabs(signedResid[i]));
        }
        const double mad = percentile(absRes, 0.5);
        const double thr = std::max(2.5 * 1.4826 * mad, 0.0005);
        std::vector<Pt> inliers;
        for (size_t i = 0; i < pts.size(); ++i)
            if (signedResid[i] <= thr) inliers.push_back(pts[i]);
        double coef2[kBgTerms] = {};
        if (inliers.size() >= static_cast<size_t>(kBgTerms + 2) && fit(inliers, coef2))
            for (int i = 0; i < kBgTerms; ++i) coef[i] = coef2[i];
        for (int i = 0; i < kBgTerms; ++i) model.coef[ch][i] = coef[i];

        std::vector<float> residuals;
        residuals.reserve(static_cast<size_t>(W / 6 + 1) * static_cast<size_t>(H / 6 + 1));
        for (int y = 0; y < H; y += 3) {
            for (int x = 0; x < W; x += 3) {
                const float raw = rgb[(static_cast<size_t>(y) * W + x) * 3 + ch];
                if (std::isnan(raw)) continue;
                residuals.push_back(static_cast<float>(raw - model.evalPoly(x, y, ch)));
            }
        }
        if (!residuals.empty()) model.offset[ch] = percentile(residuals, 0.5);

        if (NX >= 2 && NY >= 2) {
            const double sx = model.gx[1] - model.gx[0];
            const double sy = model.gy[1] - model.gy[0];
            rawNodes[ch].assign(nNodes, 0.0);
            polyNodes[ch].assign(nNodes, 0.0);
            haveNode[ch].assign(nNodes, 0);
            std::vector<double> resNode(nNodes, 0.0);
            for (int j = 0; j < NY; ++j) {
                for (int i = 0; i < NX; ++i) {
                    const int idx = j * NX + i;
                    const double nx = model.gx[i], ny = model.gy[j];
                    const bool bx = (i == 0 || i == NX - 1);
                    const bool by = (j == 0 || j == NY - 1);
                    const int cx = static_cast<int>(std::lround(nx));
                    const int cy = static_cast<int>(std::lround(ny));
                    const int hx = bx ? xm : static_cast<int>(std::min(36.0, sx * 0.42));
                    const int hy = by ? ym : static_cast<int>(std::min(36.0, sy * 0.42));
                    const int x0 = bx ? (i == 0 ? 0 : W - 1 - 2 * xm) : std::max(0, cx - hx);
                    const int x1 = bx ? (i == 0 ? std::min(W, 2 * xm + 1) : W) : std::min(W, cx + hx + 1);
                    const int y0 = by ? (j == 0 ? 0 : H - 1 - 2 * ym) : std::max(0, cy - hy);
                    const int y1 = by ? (j == 0 ? std::min(H, 2 * ym + 1) : H) : std::min(H, cy + hy + 1);
                    std::vector<float> vals;
                    vals.reserve(static_cast<size_t>(std::max(0, x1 - x0)) * static_cast<size_t>(std::max(0, y1 - y0)) + 16);
                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const float v = rgb[(static_cast<size_t>(y) * W + x) * 3 + ch];
                            if (std::isnan(v) || v <= 0.00002f || v > 0.7f) continue;
                            vals.push_back(v);
                        }
                    }
                    polyNodes[ch][idx] = std::max(0.0, model.evalPoly(nx, ny, ch));
                    if (vals.size() >= 8) {
                        rawNodes[ch][idx] = percentile(vals, 0.5);
                        haveNode[ch][idx] = 1;
                        resNode[idx] = rawNodes[ch][idx] - polyNodes[ch][idx];
                    }
                }
            }
            std::vector<float> absResNode;
            for (int idx = 0; idx < nNodes; ++idx)
                if (haveNode[ch][idx]) absResNode.push_back(static_cast<float>(std::fabs(resNode[idx])));
            double madNode = 0.0005;
            if (!absResNode.empty()) madNode = 1.4826 * percentile(absResNode, 0.5);
            thrNodeCh[ch] = std::max(3.5 * madNode, 0.0012);
        }
        any = true;
    }
    if (nNodes > 0) {
        std::vector<uint8_t> valid(nNodes, 1);
        for (int idx = 0; idx < nNodes; ++idx) {
            for (int ch = 0; ch < 3; ++ch) {
                if (rawNodes[ch].empty() || !haveNode[ch][idx]) { valid[idx] = 0; break; }
                if (rawNodes[ch][idx] - polyNodes[ch][idx] > thrNodeCh[ch]) { valid[idx] = 0; break; }
            }
        }
        int validCount = 0;
        for (uint8_t v : valid) validCount += v;
        if (validCount < 6) std::fill(valid.begin(), valid.end(), 1);
        for (int ch = 0; ch < 3; ++ch) {
            if (rawNodes[ch].empty()) continue;
            std::vector<double> g(nNodes, 0.0);
            for (int idx = 0; idx < nNodes; ++idx)
                g[idx] = valid[idx] ? rawNodes[ch][idx] : polyNodes[ch][idx];
            for (int it = 0; it < 400; ++it) {
                double maxDiff = 0.0;
                for (int j = 0; j < NY; ++j) {
                    for (int i = 0; i < NX; ++i) {
                        const int idx = j * NX + i;
                        if (valid[idx]) continue;
                        double sum = 0.0; int cnt = 0;
                        if (i > 0) { sum += g[idx - 1]; ++cnt; }
                        if (i + 1 < NX) { sum += g[idx + 1]; ++cnt; }
                        if (j > 0) { sum += g[idx - NX]; ++cnt; }
                        if (j + 1 < NY) { sum += g[idx + NX]; ++cnt; }
                        if (cnt == 0) continue;
                        const double nv = sum / cnt;
                        maxDiff = std::max(maxDiff, std::fabs(nv - g[idx]));
                        g[idx] = nv;
                    }
                }
                if (maxDiff < 1e-9) break;
            }
            model.grid[ch] = std::move(g);
        }
    }
    model.valid = any;
    bool gridsOk = true;
    for (int ch = 0; ch < 3; ++ch)
        if (model.grid[ch].size() != model.gx.size() * model.gy.size()) gridsOk = false;
    model.hasGrid = (NX >= 2 && NY >= 2 && gridsOk);
    return model;
}

// High-quality colour-difference demosaic (Malvar-He-Cutler style green
// interpolation + green-guided colour differences). Sharper and with far less
// colour fringing around stars than plain bilinear interpolation, while still
// working directly from the CFA master (only one extra green plane is kept).
struct MhcDemosaic {
    const std::vector<float>& master;
    int W, H;
    const CfaPattern& cfa;
    const double* gain;
    const float (*rgbCam)[4];
    const BackgroundModel* bg = nullptr;
    std::vector<float> G;
    int pr = 0, prY = 0, pb = 0, pbY = 0;

    MhcDemosaic(const std::vector<float>& m, int w, int h, const CfaPattern& pattern,
                const double* gain_, const float (*rgbCam_)[4], const BackgroundModel* bg_)
        : master(m), W(w), H(h), cfa(pattern), gain(gain_), rgbCam(rgbCam_), bg(bg_) {
        cfa.parityForChannel(kRed, pr, prY);
        cfa.parityForChannel(kBlue, pb, pbY);
        buildGreen();
    }

    inline double rawAt(int x, int y) const {
        const std::size_t idx = static_cast<std::size_t>(y) * W + x;
        const float v = master[idx];
        if (std::isnan(v)) return 0.0;
        const int ch = cfa.channel(x, y);
        double d = v;
        if (bg && bg->valid) d = bg->correct(d, x, y, ch);
        return d * gain[ch];
    }

    inline bool isGreen(int x, int y) const {
        const int ch = cfa.channel(x, y);
        return ch == kGreen1 || ch == kGreen2;
    }

    double greenEst(int x, int y) const {
        if (isGreen(x, y)) return rawAt(x, y);
        if (x < 2 || y < 2 || x >= W - 2 || y >= H - 2) {
            // Near the frame border fall back to averaging available green
            // cross-neighbours (the MHC stencil would leave the image).
            double sum = 0.0;
            int cnt = 0;
            const int xs[4] = {x - 1, x + 1, x, x};
            const int ys[4] = {y, y, y - 1, y + 1};
            for (int k = 0; k < 4; ++k) {
                if (xs[k] < 0 || ys[k] < 0 || xs[k] >= W || ys[k] >= H) continue;
                if (!isGreen(xs[k], ys[k])) continue;
                sum += rawAt(xs[k], ys[k]);
                ++cnt;
            }
            return cnt > 0 ? sum / cnt : rawAt(x, y);
        }
        // MHC green-at-red/blue 5x5 filter:
        // G = (4*C + 2*(G_N+G_S+G_E+G_W) - (C_NN+C_SS+C_EE+C_WW)) / 8
        const double c = rawAt(x, y);
        const double gn = rawAt(x, y - 1), gs = rawAt(x, y + 1);
        const double ge = rawAt(x + 1, y), gw = rawAt(x - 1, y);
        const double cnn = rawAt(x, y - 2), css = rawAt(x, y + 2);
        const double cee = rawAt(x + 2, y), cww = rawAt(x - 2, y);
        // Keep signed values: clamping the MHC green estimate to zero biases
        // the sky positive (the red/blue noise is amplified by white balance)
        // and produces a green background cast / magenta galaxy. The develop
        // pipeline supports signed linear values until the final stretch.
        return (4.0 * c + 2.0 * (gn + gs + ge + gw) - (cnn + css + cee + cww)) * 0.125;
    }

    void buildGreen() {
        G.resize(static_cast<std::size_t>(W) * H);
        for (int y = 0; y < H; ++y) {
            float* row = G.data() + static_cast<std::size_t>(y) * W;
            for (int x = 0; x < W; ++x) row[x] = static_cast<float>(greenEst(x, y));
        }
    }

    // Interpolates the colour difference (raw channel - G) on its 2x2 parity
    // grid and adds the full-resolution green plane back.
    double channelAt(int ch, int px, int py, int x, int y) const {
        const double gHere = G[static_cast<std::size_t>(y) * W + x];
        if (ch == kGreen1 || ch == kGreen2) return gHere;
        const int maxIx = (W - 1 - px) / 2;
        const int maxIy = (H - 1 - py) / 2;
        if (maxIx < 0 || maxIy < 0) return gHere;
        const double gx = (x - px) * 0.5;
        const double gy = (y - py) * 0.5;
        const int ix0 = static_cast<int>(std::floor(gx));
        const int iy0 = static_cast<int>(std::floor(gy));
        const double fx = gx - ix0;
        const double fy = gy - iy0;
        const int ixA = std::clamp(ix0, 0, maxIx), ixB = std::clamp(ix0 + 1, 0, maxIx);
        const int iyA = std::clamp(iy0, 0, maxIy), iyB = std::clamp(iy0 + 1, 0, maxIy);
        auto diffAt = [&](int ix, int iy) -> double {
            const int xx = 2 * ix + px, yy = 2 * iy + py;
            const std::size_t idx = static_cast<std::size_t>(yy) * W + xx;
            const float v = master[idx];
            if (std::isnan(v)) return -G[idx];
            double d = v;
            if (bg && bg->valid) d = bg->correct(d, xx, yy, ch);
            return d * gain[ch] - G[idx];
        };
        const double top = diffAt(ixA, iyA) * (1.0 - fx) + diffAt(ixB, iyA) * fx;
        const double bot = diffAt(ixA, iyB) * (1.0 - fx) + diffAt(ixB, iyB) * fx;
        return top * (1.0 - fy) + bot * fy + gHere;
    }

    // Returns colour-matrixed linear sRGB at pixel (x, y).
    void demosaic(int x, int y, double& R, double& Gv, double& B) const {
        double r = channelAt(kRed, pr, prY, x, y);
        double b = channelAt(kBlue, pb, pbY, x, y);
        double g = G[static_cast<std::size_t>(y) * W + x];

        // Highlight reconstruction: at high ISO the green channel clips first
        // while red/blue keep rising. After white balance the clipped pixels
        // turn magenta/pink (stars and bright galaxy cores). Detect saturation
        // directly on the calibrated raw master (3x3 max, independent of DBE)
        // and roll the colour off toward neutral in camera space.
        float rawMax = 0.0f;
        for (int dy = -1; dy <= 1; ++dy) {
            const int yy = y + dy;
            if (yy < 0 || yy >= H) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                const int xx = x + dx;
                if (xx < 0 || xx >= W) continue;
                const float v = master[static_cast<std::size_t>(yy) * W + xx];
                if (!std::isnan(v) && v > rawMax) rawMax = v;
            }
        }
        const double t = std::clamp((static_cast<double>(rawMax) - 0.925) / (0.985 - 0.925), 0.0, 1.0);
        if (t > 0.0) {
            const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const double sm = t * t * (3.0 - 2.0 * t);
            r += sm * (Y - r);
            g += sm * (Y - g);
            b += sm * (Y - b);
        }
        R = rgbCam[0][0] * r + rgbCam[0][1] * g + rgbCam[0][2] * b;
        Gv = rgbCam[1][0] * r + rgbCam[1][1] * g + rgbCam[1][2] * b;
        B = rgbCam[2][0] * r + rgbCam[2][1] * g + rgbCam[2][2] * b;
    }
};

// Post-processing on the encoded interleaved image (row-streaming with a ring
// buffer of rows, low memory). Finishing pipeline tuned for deep-sky stacks:
//  - sky luma denoise: 9x9 bilateral filter (strong in the background, edge
//    preserving so stars stay crisp);
//  - galaxy mask: coarse 16x16 block 30th-percentile luminance (rejects stars,
//    captures diffuse galaxy/nebula light); inside the mask luma stays raw;
//  - chroma denoise: separable Gaussian blur of Cb/Cr (removes colour speckle);
//  - masked multi-scale unsharp/local contrast inside the galaxy mask (sky is
//    not sharpened so background noise is not amplified);
//  - optional saturation multiplier.
template <typename T>
void postProcessRgb(T* data, int W, int H, int channels, T maxValue, const DevelopOptions& opts) {
    const double sharp = std::max(0.0, opts.sharpen);
    const double wide = std::max(0.0, opts.sharpenWide);
    const double local = std::max(0.0, opts.localContrast);
    const double lumaDn = std::clamp(opts.lumaDenoise, 0.0, 1.0);
    const double chromaAmt = std::clamp(opts.chromaDenoise, 0.0, 1.0);
    const double sat = std::clamp(opts.saturation, 0.0, 4.0);
    const double starAmt = std::max(0.0, opts.starSharpen);
    const double maskSens = std::clamp(opts.maskSensitivity, 0.25, 4.0);
    const bool showMasks = opts.showMasks;
    const bool useFine = sharp > 1e-6 || starAmt > 1e-6 || showMasks;
    const bool doDetail = sharp > 1e-6 || wide > 1e-6 || local > 1e-6;
    const int kscale = std::clamp(opts.kernelScale, 1, 4);
    if ((!doDetail && !useFine && lumaDn <= 1e-6 && chromaAmt <= 1e-6 &&
         std::fabs(sat - 1.0) <= 1e-6 && !showMasks) ||
        W < 8 || H < 8)
        return;

    const double invMax = 1.0 / static_cast<double>(maxValue);

    // Coarse galaxy mask: per 16x16 block a robust low percentile (30%) of
    // luminance rejects stars while capturing diffuse galaxy/nebula light.
    // Sky is the median block value; the smooth mask is bilinearly sampled.
    const int kBlock = 16 * kscale;
    const int gridNX = (W + kBlock - 1) / kBlock;
    const int gridNY = (H + kBlock - 1) / kBlock;
    std::vector<float> maskGrid(static_cast<size_t>(gridNX) * gridNY);
    float skyBlockLevel = 0.0f;
    {
        std::vector<float> blockVal(static_cast<size_t>(gridNX) * gridNY);
        std::vector<float> vals;
        vals.reserve(64);
        for (int by = 0; by < gridNY; ++by) {
            const int y0 = by * kBlock, y1 = std::min(H, y0 + kBlock);
            for (int bx = 0; bx < gridNX; ++bx) {
                const int x0 = bx * kBlock, x1 = std::min(W, x0 + kBlock);
                vals.clear();
                const int sstep = 2 * kscale;
                for (int yy = y0; yy < y1; yy += sstep) {
                    const T* row = data + static_cast<size_t>(yy) * W * channels;
                    for (int xx = x0; xx < x1; xx += sstep) {
                        const T* p = row + xx * channels;
                        const double R = p[0] * invMax, G = p[1] * invMax, B = p[2] * invMax;
                        vals.push_back(static_cast<float>(0.299 * R + 0.587 * G + 0.114 * B));
                    }
                }
                blockVal[static_cast<size_t>(by) * gridNX + bx] =
                    vals.empty() ? 0.0f : percentile(vals, 0.30);
            }
        }
        std::vector<float> tmp = blockVal;
        const float sky = percentile(tmp, 0.5);
        skyBlockLevel = sky;
        // Default thresholds: +0.030..+0.100 above the sky block level;
        // maskSensitivity scales both thresholds by 1/sens (higher = broader
        // galaxy/nebula mask, lower = only brighter structures).
        const float maskLo = 0.030f / static_cast<float>(maskSens);
        const float maskRange = 0.070f / static_cast<float>(maskSens);
        for (size_t i = 0; i < blockVal.size(); ++i) {
            float m = (blockVal[i] - (sky + maskLo)) * (1.0f / maskRange);
            m = std::clamp(m, 0.0f, 1.0f);
            maskGrid[i] = m * m * (3.0f - 2.0f * m);
        }
        std::vector<float> smooth = maskGrid;
        for (int by = 0; by < gridNY; ++by) {
            for (int bx = 0; bx < gridNX; ++bx) {
                float sum = 0.0f;
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int yy = std::clamp(by + dy, 0, gridNY - 1);
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int xx = std::clamp(bx + dx, 0, gridNX - 1);
                        sum += maskGrid[static_cast<size_t>(yy) * gridNX + xx];
                        ++cnt;
                    }
                }
                smooth[static_cast<size_t>(by) * gridNX + bx] = sum / static_cast<float>(cnt);
            }
        }
        maskGrid.swap(smooth);
    }

    const int rBil = 4 * kscale; // (8+1)^2 default bilateral window
    const double bilSpace = 4.0 * kscale, bilRange = 0.141;
    const int rFine = 3 * kscale, rWide = 8 * kscale, rLocalBox = 16 * kscale;
    auto gaussKernel = [](double sigma, int& radius) {
        radius = std::max(1, static_cast<int>(std::ceil(3.0 * sigma)));
        std::vector<float> k(2 * radius + 1);
        double sum = 0.0;
        for (int i = -radius; i <= radius; ++i) {
            const double v = std::exp(-0.5 * (i * i) / (sigma * sigma));
            k[i + radius] = static_cast<float>(v);
            sum += v;
        }
        for (float& v : k) v = static_cast<float>(v / sum);
        return k;
    };
    int rChroma = 0;
    std::vector<float> kChroma;
    if (chromaAmt > 0.0)
        kChroma = gaussKernel(opts.chromaSigma * chromaAmt *
                                  std::clamp(opts.finishScale, 0.05, 4.0), rChroma);

    // Horizontal helpers with clamped edges.
    auto hboxRow = [W](const float* in, float* out, int rad) {
        const float inv = 1.0f / static_cast<float>(2 * rad + 1);
        float sum = 0.0f;
        for (int k = -rad; k <= rad; ++k) sum += in[std::clamp(k, 0, W - 1)];
        out[0] = sum * inv;
        for (int x = 1; x < W; ++x) {
            const int xr = std::clamp(x + rad, 0, W - 1);
            const int xl = std::clamp(x - 1 - rad, 0, W - 1);
            sum += in[xr] - in[xl];
            out[x] = sum * inv;
        }
    };
    auto hgaussRow = [W](const float* in, float* out, const float* k, int rad) {
        std::fill(out, out + W, 0.0f);
        if (W <= 2 * rad + 1) {
            for (int x = 0; x < W; ++x) {
                float sum = 0.0f;
                for (int s = -rad; s <= rad; ++s)
                    sum += k[s + rad] * in[std::clamp(x + s, 0, W - 1)];
                out[x] = sum;
            }
            return;
        }
        for (int s = -rad; s <= rad; ++s) {
            const float w = k[s + rad];
            if (s == 0) {
                for (int x = 0; x < W; ++x) out[x] += w * in[x];
            } else if (s > 0) {
                const int lim = W - s;
                for (int x = 0; x < lim; ++x) out[x] += w * in[x + s];
                const float edge = w * in[W - 1];
                for (int x = lim; x < W; ++x) out[x] += edge;
            } else {
                const int q = -s;
                const float edge = w * in[0];
                const int lim = std::min(q, W);
                for (int x = 0; x < lim; ++x) out[x] += edge;
                for (int x = q; x < W; ++x) out[x] += w * in[x - q];
            }
        }
    };

    // Bilateral weights.
    const int bilN = 2 * rBil + 1;
    std::vector<double> bilSpaceW(static_cast<size_t>(bilN) * bilN);
    double spSum = 0.0;
    for (int dy = -rBil; dy <= rBil; ++dy)
        for (int dx = -rBil; dx <= rBil; ++dx) {
            const double v = std::exp(-(dx * dx + dy * dy) / (2.0 * bilSpace * bilSpace));
            bilSpaceW[static_cast<size_t>(dy + rBil) * bilN + (dx + rBil)] = v;
            spSum += v;
        }
    for (double& v : bilSpaceW) v /= spSum;
    constexpr int kRangeLutN = 512;
    constexpr double kRangeLutScale = 1024.0; // |dY| in [0, 0.5]
    float rangeLut[kRangeLutN];
    for (int i = 0; i < kRangeLutN; ++i) {
        const double d = static_cast<double>(i) / kRangeLutScale;
        rangeLut[i] = static_cast<float>(std::exp(-0.5 * (d * d) / (bilRange * bilRange)));
    }

    const int radLocal = local > 1e-6 ? rLocalBox : 0;
    const int maxBehind = std::max({radLocal, rFine, rWide, rChroma, rBil});
    const int lookAhead = std::max({radLocal, rChroma, rWide, rFine});
    const int ringSize = lookAhead + maxBehind + 2 * rBil + 4;
    const size_t plane = static_cast<size_t>(ringSize) * W;

    // Small Gaussian kernels (radii fixed: sigma 1.0 -> 3, sigma 2.5 -> 8).
    auto fixedKernel = [](double sigma, int rad) {
        std::vector<float> k(2 * rad + 1);
        double sum = 0.0;
        for (int i = -rad; i <= rad; ++i) {
            const double v = std::exp(-0.5 * (i * i) / (sigma * sigma));
            k[i + rad] = static_cast<float>(v);
            sum += v;
        }
        for (float& v : k) v = static_cast<float>(v / sum);
        return k;
    };
    const std::vector<float> kF = fixedKernel(1.0 * kscale, rFine);
    const std::vector<float> kW = fixedKernel(2.5 * kscale, rWide);

    const size_t activePlanes = 3u + (chromaAmt > 1e-6 ? 2u : 0u) +
                                (useFine ? 1u : 0u) + (wide > 1e-6 ? 1u : 0u) +
                                (local > 1e-6 ? 1u : 0u);
    const size_t perThreadBytes = activePlanes * plane * sizeof(float) + 8ull * W * sizeof(float);
    int threads = opts.finishThreads > 0 ? opts.finishThreads
                                         : static_cast<int>(std::thread::hardware_concurrency());
    if (threads < 1) threads = 1;
    threads = std::min(threads, 8);
    if (threads > 1) {
        const size_t ringBudget = 384ull * 1024 * 1024;
        const int maxByMem = static_cast<int>(std::max<size_t>(1, ringBudget / std::max<size_t>(1, perThreadBytes)));
        threads = std::min(threads, maxByMem);
        if (threads > H / 8) threads = std::max(1, H / 8);
    }

    auto processBand = [&](int yStart, int yEnd, T* outBase) {
        std::vector<float> Yraw(plane), hCbH(chromaAmt > 1e-6 ? plane : 0),
            hCrH(chromaAmt > 1e-6 ? plane : 0);
        std::vector<float> Ybase(plane), Mrow(plane);
        std::vector<float> YhF(useFine ? plane : 0), YhW(wide > 1e-6 ? plane : 0),
            YhL(local > 1e-6 ? plane : 0);
        std::vector<float> tCb(W), tCr(W), acc(W), wsum(W), yOut(W), blur(W), cbOut(W), crOut(W);
        const int startBase = std::max(0, yStart - maxBehind);
        const int startRaw = std::max(0, startBase - rBil);
        int rawLoaded = startRaw - 1;
        int baseReady = startBase - 1;

        auto loadRaw = [&](int r) {
            const int slot = r % ringSize;
            const size_t base = static_cast<size_t>(slot) * W;
            const T* src = data + static_cast<size_t>(r) * W * channels;
            float* yr = Yraw.data() + base;
            for (int x = 0; x < W; ++x) {
                const double R = src[x * channels + 0] * invMax;
                const double G = src[x * channels + 1] * invMax;
                const double B = src[x * channels + 2] * invMax;
                const double Y = 0.299 * R + 0.587 * G + 0.114 * B;
                yr[x] = static_cast<float>(Y);
                if (chromaAmt > 1e-6) {
                    tCb[x] = static_cast<float>(B - Y);
                    tCr[x] = static_cast<float>(R - Y);
                }
            }
            if (chromaAmt > 1e-6) {
                hgaussRow(tCb.data(), hCbH.data() + base, kChroma.data(), rChroma);
                hgaussRow(tCr.data(), hCrH.data() + base, kChroma.data(), rChroma);
            }
        };
        auto ensureRaw = [&](int upto) {
            const int lim = std::min(H - 1, upto);
            while (rawLoaded < lim) {
                ++rawLoaded;
                loadRaw(rawLoaded);
            }
        };

        auto computeYbase = [&](int r) {
            const int slot = r % ringSize;
            const size_t base = static_cast<size_t>(slot) * W;
            const float* yRaw = Yraw.data() + base;
            float* yBaseRow = Ybase.data() + base;
            float* mRow = Mrow.data() + base;
            // Bilinear sample of the coarse mask grid along this row.
            const float gy = (static_cast<float>(r) + 0.5f) / static_cast<float>(kBlock) - 0.5f;
            const int j0 = static_cast<int>(std::floor(gy));
            const float fy = gy - j0;
            const int jA = std::clamp(j0, 0, gridNY - 1), jB = std::clamp(j0 + 1, 0, gridNY - 1);
            const float* gRowA = maskGrid.data() + static_cast<size_t>(jA) * gridNX;
            const float* gRowB = maskGrid.data() + static_cast<size_t>(jB) * gridNX;
            for (int x = 0; x < W; ++x) {
                const float gx = (static_cast<float>(x) + 0.5f) / static_cast<float>(kBlock) - 0.5f;
                const int i0 = static_cast<int>(std::floor(gx));
                const float fx = gx - i0;
                const int iA = std::clamp(i0, 0, gridNX - 1), iB = std::clamp(i0 + 1, 0, gridNX - 1);
                const float mA = gRowA[iA] * (1.0f - fx) + gRowA[iB] * fx;
                const float mB = gRowB[iA] * (1.0f - fx) + gRowB[iB] * fx;
                mRow[x] = mA * (1.0f - fy) + mB * fy;
            }
            if (lumaDn > 1e-6) {
                std::fill(acc.begin(), acc.end(), 0.0f);
                std::fill(wsum.begin(), wsum.end(), 0.0f);
                for (int dy = -rBil; dy <= rBil; ++dy) {
                    const int rr = std::clamp(r + dy, 0, H - 1);
                    const float* qrow = Yraw.data() + static_cast<size_t>(rr % ringSize) * W;
                    for (int dx = -rBil; dx <= rBil; ++dx) {
                        const float w0 = static_cast<float>(bilSpaceW[static_cast<size_t>(dy + rBil) * bilN + (dx + rBil)]);
                        const int x0 = std::max(0, -dx), x1 = std::min(W, W - dx);
                        if (x0 > 0) {
                            const float yq = qrow[0];
                            for (int x = 0; x < x0; ++x) {
                                const float dyv = yq - yRaw[x];
                                int li = static_cast<int>(std::fabs(dyv) * kRangeLutScale + 0.5f);
                                if (li >= kRangeLutN) li = kRangeLutN - 1;
                                const float w = w0 * rangeLut[li];
                                acc[x] += w * yq;
                                wsum[x] += w;
                            }
                        }
                        if (x1 < W) {
                            const float yq = qrow[W - 1];
                            for (int x = x1; x < W; ++x) {
                                const float dyv = yq - yRaw[x];
                                int li = static_cast<int>(std::fabs(dyv) * kRangeLutScale + 0.5f);
                                if (li >= kRangeLutN) li = kRangeLutN - 1;
                                const float w = w0 * rangeLut[li];
                                acc[x] += w * yq;
                                wsum[x] += w;
                            }
                        }
                        for (int x = x0; x < x1; ++x) {
                            const float yq = qrow[x + dx];
                            const float dyv = yq - yRaw[x];
                            int li = static_cast<int>(std::fabs(dyv) * kRangeLutScale + 0.5f);
                            if (li >= kRangeLutN) li = kRangeLutN - 1;
                            const float w = w0 * rangeLut[li];
                            acc[x] += w * yq;
                            wsum[x] += w;
                        }
                    }
                }
                for (int x = 0; x < W; ++x) {
                    const float yd = wsum[x] > 0.0f ? acc[x] / wsum[x] : yRaw[x];
                    const float m = mRow[x];
                    yBaseRow[x] = m * yRaw[x] + (1.0f - m) * (yRaw[x] + static_cast<float>(lumaDn) * (yd - yRaw[x]));
                }
            } else {
                std::copy(yRaw, yRaw + W, yBaseRow);
            }
            if (useFine) hgaussRow(yBaseRow, YhF.data() + base, kF.data(), rFine);
            if (wide > 1e-6) hgaussRow(yBaseRow, YhW.data() + base, kW.data(), rWide);
            if (local > 1e-6) hboxRow(yBaseRow, YhL.data() + base, rLocalBox);
        };
        auto ensureYbase = [&](int upto) {
            const int lim = std::min(H - 1, upto);
            ensureRaw(std::min(H - 1, lim + rBil));
            while (baseReady < lim) {
                ++baseReady;
                computeYbase(baseReady);
            }
        };

        for (int y = yStart; y < yEnd; ++y) {
            ensureYbase(std::min(H - 1, y + lookAhead));
            ensureRaw(std::min(H - 1, y + rChroma));
            const int slotY = y % ringSize;
            const size_t baseY = static_cast<size_t>(slotY) * W;
            const float* yBaseRow = Ybase.data() + baseY;
            const float* mRow = Mrow.data() + baseY;
            std::copy(yBaseRow, yBaseRow + W, yOut.begin());

            auto vblur = [&](const std::vector<float>& src, const std::vector<float>& k,
                             int rad, std::vector<float>& out) {
                std::fill(out.begin(), out.end(), 0.0f);
                for (int s = -rad; s <= rad; ++s) {
                    const int rr = std::clamp(y + s, 0, H - 1);
                    const float w = k[s + rad];
                    const float* row = src.data() + static_cast<size_t>(rr % ringSize) * W;
                    for (int x = 0; x < W; ++x) out[x] += w * row[x];
                }
            };
            // Star mask: smoothstep in luminance above the sky block level
            // (+0.11..+0.23 gamma luma) for sky pixels outside the galaxy mask.
            const float starLo = skyBlockLevel + 0.11f, starInv = 1.0f / 0.12f;
            auto starGate = [&](float yv) {
                float st = std::clamp((yv - starLo) * starInv, 0.0f, 1.0f);
                return st * st * (3.0f - 2.0f * st);
            };
            if (useFine) {
                vblur(YhF, kF, rFine, blur);
                for (int x = 0; x < W; ++x) {
                    const float m = mRow[x];
                    const float d = yBaseRow[x] - blur[x];
                    float w = 0.0f;
                    if (m > 0.0f && sharp > 1e-6)
                        w += static_cast<float>(sharp) * m * std::sqrt(m);
                    if (m < 0.5f && starAmt > 1e-6)
                        w += static_cast<float>(starAmt) * starGate(yBaseRow[x]) * (1.0f - m);
                    if (w > 0.0f) yOut[x] += w * d;
                }
            }
            if (wide > 1e-6) {
                vblur(YhW, kW, rWide, blur);
                for (int x = 0; x < W; ++x) {
                    const float m = mRow[x];
                    if (m > 0.0f)
                        yOut[x] += static_cast<float>(wide) * m * std::sqrt(m) * (yBaseRow[x] - blur[x]);
                }
            }
            if (local > 1e-6) {
                std::fill(blur.begin(), blur.end(), 0.0f);
                for (int s = -rLocalBox; s <= rLocalBox; ++s) {
                    const int rr = std::clamp(y + s, 0, H - 1);
                    const float* row = YhL.data() + static_cast<size_t>(rr % ringSize) * W;
                    for (int x = 0; x < W; ++x) blur[x] += row[x];
                }
                const float inv = 1.0f / static_cast<float>(2 * rLocalBox + 1);
                for (int x = 0; x < W; ++x) {
                    const float m = mRow[x];
                    if (m > 0.0f)
                        yOut[x] += static_cast<float>(local) * m * std::sqrt(m) * (yBaseRow[x] - blur[x] * inv);
                }
            }
            if (chromaAmt > 1e-6) {
                std::fill(cbOut.begin(), cbOut.end(), 0.0f);
                std::fill(crOut.begin(), crOut.end(), 0.0f);
                for (int s = -rChroma; s <= rChroma; ++s) {
                    const int rr = std::clamp(y + s, 0, H - 1);
                    const float w = kChroma[s + rChroma];
                    const size_t rb = static_cast<size_t>(rr % ringSize) * W;
                    const float* cbRow = hCbH.data() + rb;
                    const float* crRow = hCrH.data() + rb;
                    for (int x = 0; x < W; ++x) {
                        cbOut[x] += w * cbRow[x];
                        crOut[x] += w * crRow[x];
                    }
                }
                for (int x = 0; x < W; ++x) {
                    cbOut[x] *= static_cast<float>(sat);
                    crOut[x] *= static_cast<float>(sat);
                }
            } else {
                const T* src = data + static_cast<size_t>(y) * W * channels;
                for (int x = 0; x < W; ++x) {
                    const double R = src[x * channels + 0] * invMax;
                    const double G = src[x * channels + 1] * invMax;
                    const double B = src[x * channels + 2] * invMax;
                    const double Y = 0.299 * R + 0.587 * G + 0.114 * B;
                    cbOut[x] = static_cast<float>((B - Y) * sat);
                    crOut[x] = static_cast<float>((R - Y) * sat);
                }
            }
            T* dstRow = outBase + static_cast<size_t>(y) * W * channels;
            for (int x = 0; x < W; ++x) {
                const double yout = yOut[x];
                double R = std::clamp(yout + crOut[x], 0.0, 1.0);
                double B = std::clamp(yout + cbOut[x], 0.0, 1.0);
                double G = std::clamp((yout - 0.299 * R - 0.114 * B) / 0.587, 0.0, 1.0);
                if (showMasks) {
                    const double m = mRow[x];
                    const double st = m < 0.5 ? static_cast<double>(starGate(yBaseRow[x])) * (1.0 - m) : 0.0;
                    // Dim the processed image and tint active mask regions:
                    // green = galaxy/nebula mask, blue = star sharpening mask.
                    double r = R * 0.55, g = G * 0.55, b = B * 0.55;
                    const double ga = 0.60 * m;
                    r = r * (1.0 - ga) + 0.10 * ga;
                    g = g * (1.0 - ga) + 0.95 * ga;
                    b = b * (1.0 - ga) + 0.22 * ga;
                    const double sa = 0.65 * st;
                    r = r * (1.0 - sa) + 0.15 * sa;
                    g = g * (1.0 - sa) + 0.45 * sa;
                    b = b * (1.0 - sa) + 1.00 * sa;
                    R = r; G = g; B = b;
                }
                T* p = dstRow + x * channels;
                p[0] = static_cast<T>(std::lround(std::clamp(R, 0.0, 1.0) * maxValue));
                p[1] = static_cast<T>(std::lround(std::clamp(G, 0.0, 1.0) * maxValue));
                p[2] = static_cast<T>(std::lround(std::clamp(B, 0.0, 1.0) * maxValue));
            }
        }
    };

    if (threads <= 1) {
        processBand(0, H, data);
    } else {
        std::vector<T> outBuf(static_cast<size_t>(W) * H * channels);
        const int rowsPerBand = (H + threads - 1) / threads;
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(threads));
        for (int t = 0; t < threads; ++t) {
            const int y0 = t * rowsPerBand;
            const int y1 = std::min(H, y0 + rowsPerBand);
            if (y0 >= y1) break;
            workers.emplace_back([&, y0, y1]() { processBand(y0, y1, outBuf.data()); });
        }
        for (auto& th : workers) th.join();
        std::copy(outBuf.begin(), outBuf.end(), data);
    }
}

}  // namespace

bool developMaster(const std::vector<float>& master, int W, int H, const CfaPattern& cfa,
                   const float preMul[4], const float rgbCam[3][4], int flip,
                   const DevelopOptions& opts, DevelopResult& out, std::string& err) {
    out = DevelopResult{};
    const size_t N = static_cast<size_t>(W) * H;
    if (W <= 0 || H <= 0 || master.size() != N) {
        err = "invalid master buffer";
        return false;
    }
    int pr = 0, prY = 0, pb = 0, pbY = 0;
    if (!cfa.parityForChannel(kRed, pr, prY) || !cfa.parityForChannel(kBlue, pb, pbY)) {
        err = "CFA pattern has no red/blue channels";
        return false;
    }

    // --- White balance gains per CFA channel ---
    double gain[4] = {1, 1, 1, 1};
    computeWbGains(master, W, H, cfa, preMul, opts.wb, gain);
    const BackgroundModel bgModel = opts.removeGradient ? fitBackground(master, W, H, cfa) : BackgroundModel{};
    out.wbGains[0] = gain[kRed];
    out.wbGains[1] = 1.0; // greens are normalized to ~1
    out.wbGains[2] = gain[kBlue];

    // --- Demosaic + colour matrix -> linear sRGB (MHC + colour differences) ---
    std::vector<float> linR(N), linG(N), linB(N);
    {
        MhcDemosaic md(master, W, H, cfa, gain, rgbCam, bgModel.valid ? &bgModel : nullptr);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const size_t i = static_cast<size_t>(y) * W + x;
                double r, g, b;
                md.demosaic(x, y, r, g, b);
                linR[i] = static_cast<float>(r);
                linG[i] = static_cast<float>(g);
                linB[i] = static_cast<float>(b);
            }
        }
    }

    // --- Background neutralization (neutral WB): remove per-channel sky
    // residuals left by DBE so the sky background is truly grey and the auto
    // black point does not clip one colour channel earlier than another.
    double skyMed[3] = {0.0, 0.0, 0.0};
    if (opts.wb == "neutral") {
        std::vector<float> rv, gv, bv;
        rv.reserve(N / 11 + 16);
        gv.reserve(N / 11 + 16);
        bv.reserve(N / 11 + 16);
        for (size_t i = 0; i < N; i += 11) {
            if (std::isnan(linR[i]) || std::isnan(linG[i]) || std::isnan(linB[i])) continue;
            rv.push_back(linR[i]);
            gv.push_back(linG[i]);
            bv.push_back(linB[i]);
        }
        if (!rv.empty()) {
            skyMed[0] = percentile(rv, 0.5);
            skyMed[1] = percentile(gv, 0.5);
            skyMed[2] = percentile(bv, 0.5);
            for (size_t i = 0; i < N; ++i) {
                linR[i] -= static_cast<float>(skyMed[0]);
                linG[i] -= static_cast<float>(skyMed[1]);
                linB[i] -= static_cast<float>(skyMed[2]);
            }
        }
    }

    // --- Auto levels on luminance ---
    std::vector<float> lums;
    lums.reserve(N / 11 + 16);
    for (size_t i = 0; i < N; i += 11) {
        const float r = linR[i], g = linG[i], b = linB[i];
        if (std::isnan(r) || std::isnan(g) || std::isnan(b)) continue;
        const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        if (l > 0.0f || opts.removeGradient || opts.wb == "neutral") lums.push_back(l);
    }
    double black = opts.blackPoint, white = opts.whitePoint;
    if (lums.empty()) {
        err = "empty master image";
        return false;
    }
    if (black < 0.0 || white < 0.0) {
        std::vector<float> tmp = lums;
        const double med = percentile(tmp, 0.5);
        std::vector<float> dev(lums.size());
        for (size_t i = 0; i < lums.size(); ++i) dev[i] = static_cast<float>(std::fabs(lums[i] - med));
        const double mad = percentile(dev, 0.5);
        const double sigma = 1.4826 * mad;
        tmp = lums;
        const double hi = percentile(tmp, 0.9995);
        out.autoMedian = med;
        out.autoSigma = sigma;
        // Place the black point slightly below the sky median so the sky
        // background lands near black while faint nebulosity is preserved.
        // Keep the sky pedestal above black so background noise is symmetric
        // (not half-clipped to zero) and the sky lands at a natural dark grey.
        if (black < 0.0) black = med - 1.1 * sigma;
        if (white < 0.0) white = std::max(hi, black + 1e-6);
    }
    if (white <= black) white = black + 1e-6;
    const double asinhK = std::max(0.1, opts.asinhK);
    const double invRange = 1.0 / (white - black);
    const bool useAsinh = (opts.stretch == "auto" || opts.stretch == "asinh");
    const bool useMtf = (opts.stretch == "mtf");
    const bool useGhs = (opts.stretch == "ghs");
    const double asinhNorm = useAsinh ? 1.0 / std::asinh(asinhK) : 1.0;
    const double mtfM = std::clamp(opts.mtfMidtone, 0.02, 0.95);
    GhsTransform ghs;
    if (useGhs) ghs.init(opts.ghsD, opts.ghsB, opts.ghsSp, opts.ghsLp, opts.ghsHp);

    // --- Stretch + sRGB encode ---
    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    int outW = oriW, outH = oriH;
    if (opts.maxEdge > 0 && std::max(oriW, oriH) > opts.maxEdge) {
        const double sc = static_cast<double>(opts.maxEdge) / static_cast<double>(std::max(oriW, oriH));
        outW = std::max(1, static_cast<int>(std::lround(oriW * sc)));
        outH = std::max(1, static_cast<int>(std::lround(oriH * sc)));
    }
    out.width = outW;
    out.height = outH;
    out.blackPoint = black;
    out.whitePoint = white;
    out.asinhK = asinhK;
    out.rgb16.resize(static_cast<size_t>(outW) * outH * 3);
    out.rgb8.resize(static_cast<size_t>(outW) * outH * 3);

    auto encodePixel = [&](double r, double g, double b, size_t di) {
        const double src[3] = {r, g, b};
        for (int c = 0; c < 3; ++c) {
            double x = src[c];
            if (std::isnan(x)) x = black;
            x = (x - black) * invRange;
            x = std::clamp(x, 0.0, 1.0);
            if (useAsinh) x = std::asinh(asinhK * x) * asinhNorm;
            else if (useMtf) x = std::clamp(((mtfM - 1.0) * x) / ((2.0 * mtfM - 1.0) * x - mtfM), 0.0, 1.0);
            else if (useGhs) x = ghs.apply(x);
            const float sv = srgbEncode(x);
            out.rgb16[di + c] = static_cast<uint16_t>(std::lround(sv * 65535.0f));
            out.rgb8[di + c] = static_cast<uint8_t>(std::lround(sv * 255.0f));
        }
    };

    if (outW == oriW && outH == oriH) {
        for (int oy = 0; oy < outH; ++oy) {
            for (int ox = 0; ox < outW; ++ox) {
                int sx, sy;
                if (flip & 4) { sx = oy; sy = ox; } else { sx = ox; sy = oy; }
                if (flip & 2) sy = H - 1 - sy;
                if (flip & 1) sx = W - 1 - sx;
                const size_t si = static_cast<size_t>(sy) * W + sx;
                const size_t di = (static_cast<size_t>(oy) * outW + ox) * 3;
                encodePixel(linR[si], linG[si], linB[si], di);
            }
        }
    } else {
        // Downscaled output (social profile "Fast"): bilinear sampling from the
        // full-resolution linear image in oriented coordinates.
        auto sampleOriented = [&](int ux, int uy, double& r, double& g, double& b) {
            ux = std::clamp(ux, 0, oriW - 1);
            uy = std::clamp(uy, 0, oriH - 1);
            int sx, sy;
            if (flip & 4) { sx = uy; sy = ux; } else { sx = ux; sy = uy; }
            if (flip & 2) sy = H - 1 - sy;
            if (flip & 1) sx = W - 1 - sx;
            const size_t si = static_cast<size_t>(sy) * W + sx;
            r = std::isnan(linR[si]) ? 0.0 : static_cast<double>(linR[si]);
            g = std::isnan(linG[si]) ? 0.0 : static_cast<double>(linG[si]);
            b = std::isnan(linB[si]) ? 0.0 : static_cast<double>(linB[si]);
        };
        const double rx = static_cast<double>(oriW) / outW;
        const double ry = static_cast<double>(oriH) / outH;
        for (int oy = 0; oy < outH; ++oy) {
            const double v = (oy + 0.5) * ry - 0.5;
            const int iy0 = static_cast<int>(std::floor(v));
            const double fy = v - iy0;
            for (int ox = 0; ox < outW; ++ox) {
                const double u = (ox + 0.5) * rx - 0.5;
                const int ix0 = static_cast<int>(std::floor(u));
                const double fx = u - ix0;
                double r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
                sampleOriented(ix0, iy0, r00, g00, b00);
                sampleOriented(ix0 + 1, iy0, r10, g10, b10);
                sampleOriented(ix0, iy0 + 1, r01, g01, b01);
                sampleOriented(ix0 + 1, iy0 + 1, r11, g11, b11);
                const double r = (r00 * (1 - fx) + r10 * fx) * (1 - fy) + (r01 * (1 - fx) + r11 * fx) * fy;
                const double g = (g00 * (1 - fx) + g10 * fx) * (1 - fy) + (g01 * (1 - fx) + g11 * fx) * fy;
                const double b = (b00 * (1 - fx) + b10 * fx) * (1 - fy) + (b01 * (1 - fx) + b11 * fx) * fy;
                const size_t di = (static_cast<size_t>(oy) * outW + ox) * 3;
                encodePixel(r, g, b, di);
            }
        }
    }
    postProcessRgb<uint16_t>(out.rgb16.data(), outW, outH, 3, 65535, opts);
    postProcessRgb<uint8_t>(out.rgb8.data(), outW, outH, 3, 255, opts);
    return true;
}

bool developMasterRgb(const std::vector<float>& rgbMaster, int W, int H,
                      const float preMul[4], const float rgbCam[3][4], int flip,
                      const DevelopOptions& opts, DevelopResult& out, std::string& err) {
    out = DevelopResult{};
    const size_t N = static_cast<size_t>(W) * H;
    if (W <= 0 || H <= 0 || rgbMaster.size() != N * 3) {
        err = "invalid RGB master buffer";
        return false;
    }
    // White balance gains per RGB channel (same policy as CFA develop).
    double gain[3] = {1.0, 1.0, 1.0};
    if (opts.wb == "camera") {
        if (preMul[1] > 1e-6f) {
            gain[0] = preMul[0] / preMul[1];
            gain[2] = preMul[2] / preMul[1];
        }
    } else if (opts.wb == "neutral") {
        std::vector<float> vals[3];
        for (size_t i = 0; i < N; i += 17) {
            for (int c = 0; c < 3; ++c) {
                const float v = rgbMaster[i * 3 + c];
                if (std::isnan(v) || v <= 0.0002f || v > 0.5f) continue;
                vals[c].push_back(v);
            }
        }
        if (!vals[0].empty() && !vals[1].empty() && !vals[2].empty()) {
            const double medR = percentile(vals[0], 0.5);
            const double medG = percentile(vals[1], 0.5);
            const double medB = percentile(vals[2], 0.5);
            if (medR > 1e-7 && medG > 1e-7 && medB > 1e-7) {
                gain[0] = std::clamp(medG / medR, 0.1, 10.0);
                gain[2] = std::clamp(medG / medB, 0.1, 10.0);
                if (preMul[1] > 1e-6f) {
                    const double camR = preMul[0] / preMul[1];
                    const double camB = preMul[2] / preMul[1];
                    constexpr double kWbDaylight = 0.35;
                    if (gain[0] < 8.0 && gain[2] < 8.0 && camR > 0.1 && camB > 0.1) {
                        gain[0] = std::pow(gain[0], 1.0 - kWbDaylight) * std::pow(camR, kWbDaylight);
                        gain[2] = std::pow(gain[2], 1.0 - kWbDaylight) * std::pow(camB, kWbDaylight);
                    }
                }
            }
        }
    }
    const BackgroundModel bgModel = opts.removeGradient ? fitBackgroundRgb(rgbMaster.data(), W, H) : BackgroundModel{};
    out.wbGains[0] = gain[0];
    out.wbGains[1] = 1.0;
    out.wbGains[2] = gain[2];

    std::vector<float> linR(N), linG(N), linB(N);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t i = static_cast<size_t>(y) * W + x;
            const float rawR = rgbMaster[i * 3 + 0];
            const float rawG = rgbMaster[i * 3 + 1];
            const float rawB = rgbMaster[i * 3 + 2];
            double r = rawR, g = rawG, b = rawB;
            if (bgModel.valid) {
                r -= bgModel.eval(x, y, 0);
                g -= bgModel.eval(x, y, 1);
                b -= bgModel.eval(x, y, 2);
            }
            r *= gain[0];
            g *= gain[1];
            b *= gain[2];
            // Highlight reconstruction: desaturate clipped highlights toward
            // neutral in camera space, same threshold as the CFA path.
            const double maxRaw = std::max(static_cast<double>(rawR),
                                           std::max(static_cast<double>(rawG), static_cast<double>(rawB)));
            const double t = std::clamp((maxRaw - 0.925) / (0.985 - 0.925), 0.0, 1.0);
            if (t > 0.0) {
                const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const double sm = t * t * (3.0 - 2.0 * t);
                r += sm * (Y - r);
                g += sm * (Y - g);
                b += sm * (Y - b);
            }
            linR[i] = static_cast<float>(rgbCam[0][0] * r + rgbCam[0][1] * g + rgbCam[0][2] * b);
            linG[i] = static_cast<float>(rgbCam[1][0] * r + rgbCam[1][1] * g + rgbCam[1][2] * b);
            linB[i] = static_cast<float>(rgbCam[2][0] * r + rgbCam[2][1] * g + rgbCam[2][2] * b);
        }
    }
    // Dedicated linear-space RGB chroma denoise: blur Cb/Cr around linear
    // luminance (Y preserved exactly) so the gamma-space chroma blur that
    // caused a green cast in RGB drizzle is not needed.
    if (opts.chromaDenoise > 1e-6) {
        const double sigma = 2.5 * std::clamp(opts.chromaDenoise, 0.0, 1.0) *
                             std::clamp(opts.finishScale, 0.05, 4.0);
        const int rad = std::max(1, static_cast<int>(std::ceil(3.0 * sigma)));
        std::vector<float> k(2 * rad + 1);
        double ksum = 0.0;
        for (int i = -rad; i <= rad; ++i) {
            const double v = std::exp(-0.5 * (i * i) / (sigma * sigma));
            k[i + rad] = static_cast<float>(v);
            ksum += v;
        }
        for (float& v : k) v = static_cast<float>(v / ksum);
        std::vector<float> Y(N), tmp(N);
        for (size_t i = 0; i < N; ++i) {
            const float y = 0.2126f * linR[i] + 0.7152f * linG[i] + 0.0722f * linB[i];
            Y[i] = y;
            linR[i] -= y; // Cr
            linB[i] -= y; // Cb
        }
        auto blurPlane = [&](std::vector<float>& p) {
            for (int y = 0; y < H; ++y) {
                const float* row = p.data() + static_cast<size_t>(y) * W;
                float* out = tmp.data() + static_cast<size_t>(y) * W;
                for (int x = 0; x < W; ++x) {
                    double sum = 0.0;
                    for (int d = -rad; d <= rad; ++d)
                        sum += k[d + rad] * row[std::clamp(x + d, 0, W - 1)];
                    out[x] = static_cast<float>(sum);
                }
            }
            for (int y = 0; y < H; ++y) {
                float* out = p.data() + static_cast<size_t>(y) * W;
                for (int x = 0; x < W; ++x) {
                    double sum = 0.0;
                    for (int d = -rad; d <= rad; ++d) {
                        const int yy = std::clamp(y + d, 0, H - 1);
                        sum += k[d + rad] * tmp[static_cast<size_t>(yy) * W + x];
                    }
                    out[x] = static_cast<float>(sum);
                }
            }
        };
        blurPlane(linR);
        blurPlane(linB);
        for (size_t i = 0; i < N; ++i) {
            const float y = Y[i];
            const float r = y + linR[i];
            const float b = y + linB[i];
            const float g = (y - 0.2126f * r - 0.0722f * b) / 0.7152f;
            linR[i] = r;
            linG[i] = g;
            linB[i] = b;
        }
    }

    double skyMed[3] = {0.0, 0.0, 0.0};
    if (opts.wb == "neutral") {
        std::vector<float> rv, gv, bv;
        rv.reserve(N / 11 + 16); gv.reserve(N / 11 + 16); bv.reserve(N / 11 + 16);
        for (size_t i = 0; i < N; i += 11) {
            if (std::isnan(linR[i]) || std::isnan(linG[i]) || std::isnan(linB[i])) continue;
            rv.push_back(linR[i]); gv.push_back(linG[i]); bv.push_back(linB[i]);
        }
        if (!rv.empty()) {
            skyMed[0] = percentile(rv, 0.5);
            skyMed[1] = percentile(gv, 0.5);
            skyMed[2] = percentile(bv, 0.5);
            for (size_t i = 0; i < N; ++i) {
                linR[i] -= static_cast<float>(skyMed[0]);
                linG[i] -= static_cast<float>(skyMed[1]);
                linB[i] -= static_cast<float>(skyMed[2]);
            }
        }
    }
    std::vector<float> lums;
    lums.reserve(N / 11 + 16);
    for (size_t i = 0; i < N; i += 11) {
        if (std::isnan(linR[i]) || std::isnan(linG[i]) || std::isnan(linB[i])) continue;
        const float l = 0.2126f * linR[i] + 0.7152f * linG[i] + 0.0722f * linB[i];
        if (l > 0.0f || opts.removeGradient || opts.wb == "neutral") lums.push_back(l);
    }
    if (lums.empty()) { err = "empty RGB master image"; return false; }
    double black = opts.blackPoint, white = opts.whitePoint;
    if (black < 0.0 || white < 0.0) {
        std::vector<float> tmp = lums;
        const double med = percentile(tmp, 0.5);
        std::vector<float> dev(lums.size());
        for (size_t i = 0; i < lums.size(); ++i) dev[i] = static_cast<float>(std::fabs(lums[i] - med));
        const double mad = percentile(dev, 0.5);
        const double sigma = 1.4826 * mad;
        tmp = lums;
        const double hi = percentile(tmp, 0.9995);
        out.autoMedian = med;
        out.autoSigma = sigma;
        if (black < 0.0) black = med - 0.8 * sigma;
        if (white < 0.0) white = std::max(hi, black + 1e-6);
    }
    if (white <= black) white = black + 1e-6;
    const double asinhK = std::max(0.1, opts.asinhK);
    const double invRange = 1.0 / (white - black);
    const bool useAsinh = (opts.stretch == "auto" || opts.stretch == "asinh");
    const bool useMtf = (opts.stretch == "mtf");
    const bool useGhs = (opts.stretch == "ghs");
    const double asinhNorm = useAsinh ? 1.0 / std::asinh(asinhK) : 1.0;
    const double mtfM = std::clamp(opts.mtfMidtone, 0.02, 0.95);
    GhsTransform ghs;
    if (useGhs) ghs.init(opts.ghsD, opts.ghsB, opts.ghsSp, opts.ghsLp, opts.ghsHp);

    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    int outW = oriW, outH = oriH;
    if (opts.maxEdge > 0 && std::max(oriW, oriH) > opts.maxEdge) {
        const double sc = static_cast<double>(opts.maxEdge) / static_cast<double>(std::max(oriW, oriH));
        outW = std::max(1, static_cast<int>(std::lround(oriW * sc)));
        outH = std::max(1, static_cast<int>(std::lround(oriH * sc)));
    }
    out.width = outW;
    out.height = outH;
    out.blackPoint = black;
    out.whitePoint = white;
    out.asinhK = asinhK;
    out.rgb16.resize(static_cast<size_t>(outW) * outH * 3);
    out.rgb8.resize(static_cast<size_t>(outW) * outH * 3);
    auto encodePixel = [&](double r, double g, double b, size_t di) {
        const double src[3] = {r, g, b};
        for (int c = 0; c < 3; ++c) {
            double x = src[c];
            if (std::isnan(x)) x = black;
            x = (x - black) * invRange;
            x = std::clamp(x, 0.0, 1.0);
            if (useAsinh) x = std::asinh(asinhK * x) * asinhNorm;
            else if (useMtf) x = std::clamp(((mtfM - 1.0) * x) / ((2.0 * mtfM - 1.0) * x - mtfM), 0.0, 1.0);
            else if (useGhs) x = ghs.apply(x);
            const float sv = srgbEncode(x);
            out.rgb16[di + c] = static_cast<uint16_t>(std::lround(sv * 65535.0f));
            out.rgb8[di + c] = static_cast<uint8_t>(std::lround(sv * 255.0f));
        }
    };
    if (outW == oriW && outH == oriH) {
        for (int oy = 0; oy < outH; ++oy) {
            for (int ox = 0; ox < outW; ++ox) {
                int sx, sy;
                if (flip & 4) { sx = oy; sy = ox; } else { sx = ox; sy = oy; }
                if (flip & 2) sy = H - 1 - sy;
                if (flip & 1) sx = W - 1 - sx;
                const size_t si = static_cast<size_t>(sy) * W + sx;
                const size_t di = (static_cast<size_t>(oy) * outW + ox) * 3;
                encodePixel(linR[si], linG[si], linB[si], di);
            }
        }
    } else {
        auto sampleOriented = [&](int ux, int uy, double& r, double& g, double& b) {
            ux = std::clamp(ux, 0, oriW - 1);
            uy = std::clamp(uy, 0, oriH - 1);
            int sx, sy;
            if (flip & 4) { sx = uy; sy = ux; } else { sx = ux; sy = uy; }
            if (flip & 2) sy = H - 1 - sy;
            if (flip & 1) sx = W - 1 - sx;
            const size_t si = static_cast<size_t>(sy) * W + sx;
            r = std::isnan(linR[si]) ? 0.0 : static_cast<double>(linR[si]);
            g = std::isnan(linG[si]) ? 0.0 : static_cast<double>(linG[si]);
            b = std::isnan(linB[si]) ? 0.0 : static_cast<double>(linB[si]);
        };
        const double rx = static_cast<double>(oriW) / outW;
        const double ry = static_cast<double>(oriH) / outH;
        for (int oy = 0; oy < outH; ++oy) {
            const double v = (oy + 0.5) * ry - 0.5;
            const int iy0 = static_cast<int>(std::floor(v));
            const double fy = v - iy0;
            for (int ox = 0; ox < outW; ++ox) {
                const double u = (ox + 0.5) * rx - 0.5;
                const int ix0 = static_cast<int>(std::floor(u));
                const double fx = u - ix0;
                double r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
                sampleOriented(ix0, iy0, r00, g00, b00);
                sampleOriented(ix0 + 1, iy0, r10, g10, b10);
                sampleOriented(ix0, iy0 + 1, r01, g01, b01);
                sampleOriented(ix0 + 1, iy0 + 1, r11, g11, b11);
                const double r = (r00 * (1 - fx) + r10 * fx) * (1 - fy) + (r01 * (1 - fx) + r11 * fx) * fy;
                const double g = (g00 * (1 - fx) + g10 * fx) * (1 - fy) + (g01 * (1 - fx) + g11 * fx) * fy;
                const double b = (b00 * (1 - fx) + b10 * fx) * (1 - fy) + (b01 * (1 - fx) + b11 * fx) * fy;
                const size_t di = (static_cast<size_t>(oy) * outW + ox) * 3;
                encodePixel(r, g, b, di);
            }
        }
    }
    // Shared finishing (denoise, masks, detail, stretch-independent) for the
    // RGB drizzle master; chroma blur physical scale comes from finishScale.
    DevelopOptions rgbOpts = opts;
    postProcessRgb<uint16_t>(out.rgb16.data(), outW, outH, 3, 65535, rgbOpts);
    postProcessRgb<uint8_t>(out.rgb8.data(), outW, outH, 3, 255, rgbOpts);
    return true;
}

namespace {

// Shared streaming develop implementation: on-the-fly demosaic, optional DBE,
// auto levels, stretch (Asinh/MTF/linear) and sRGB encoding into either RGBA8
// or interleaved RGB16.
template <bool WANT16>
bool developStreamImpl(const std::vector<float>& master, int W, int H, const CfaPattern& cfa,
                       const float preMul[4], const float rgbCam[3][4], int flip,
                       const DevelopOptions& opts, std::vector<uint8_t>* out8,
                       std::vector<uint16_t>* out16, int& outW, int& outH, DevelopResult& info,
                       std::string& err) {
    info = DevelopResult{};
    const size_t N = static_cast<size_t>(W) * H;
    if (W <= 0 || H <= 0 || master.size() != N) {
        err = "invalid master buffer";
        return false;
    }
    const BackgroundModel bgModel = opts.removeGradient ? fitBackground(master, W, H, cfa) : BackgroundModel{};
    double gain[4] = {1, 1, 1, 1};
    computeWbGains(master, W, H, cfa, preMul, opts.wb, gain);
    int pr = 0, prY = 0, pb = 0, pbY = 0;
    if (!cfa.parityForChannel(kRed, pr, prY) || !cfa.parityForChannel(kBlue, pb, pbY)) {
        err = "CFA pattern has no red/blue channels";
        return false;
    }
    info.wbGains[0] = gain[kRed];
    info.wbGains[1] = 1.0;
    info.wbGains[2] = gain[kBlue];
    MhcDemosaic sd(master, W, H, cfa, gain, rgbCam, bgModel.valid ? &bgModel : nullptr);

    // Subsampled demosaiced channels: background neutralization (neutral WB)
    // and auto levels from luminance.
    std::vector<float> rv, gv, bv;
    rv.reserve((static_cast<size_t>(W / 3) + 1) * (static_cast<size_t>(H / 3) + 1));
    gv.reserve(rv.capacity());
    bv.reserve(rv.capacity());
    double stepD = std::sqrt(static_cast<double>(N) / 1500000.0);
    int step = std::max(1, static_cast<int>(std::floor(stepD)));
    // An even step samples only one CFA parity (e.g. red sites), biasing the
    // demosaiced sky medians and auto-level percentile; use an odd step so the
    // sampling grid cycles through all Bayer phases.
    if (step > 1 && (step & 1) == 0) ++step;
    for (int y = 0; y < H; y += step) {
        for (int x = 0; x < W; x += step) {
            double R, G, B;
            sd.demosaic(x, y, R, G, B);
            rv.push_back(static_cast<float>(R));
            gv.push_back(static_cast<float>(G));
            bv.push_back(static_cast<float>(B));
        }
    }
    double skyMed[3] = {0.0, 0.0, 0.0};
    if (opts.wb == "neutral" && !rv.empty()) {
        // percentile() reorders its vector; work on copies so the R/G/B
        // sample triplets stay aligned for the luminance histogram below.
        std::vector<float> tmpR = rv, tmpG = gv, tmpB = bv;
        skyMed[0] = percentile(tmpR, 0.5);
        skyMed[1] = percentile(tmpG, 0.5);
        skyMed[2] = percentile(tmpB, 0.5);
        for (size_t i = 0; i < rv.size(); ++i) {
            rv[i] -= static_cast<float>(skyMed[0]);
            gv[i] -= static_cast<float>(skyMed[1]);
            bv[i] -= static_cast<float>(skyMed[2]);
        }
    }
    std::vector<float> lums;
    lums.reserve(rv.size());
    for (size_t i = 0; i < rv.size(); ++i) {
        const float l = 0.2126f * rv[i] + 0.7152f * gv[i] + 0.0722f * bv[i];
        if (l > 0.0f || opts.removeGradient || opts.wb == "neutral") lums.push_back(l);
    }
    if (lums.empty()) {
        err = "empty master image";
        return false;
    }
    double black = opts.blackPoint, white = opts.whitePoint;
    if (black < 0.0 || white < 0.0) {
        std::vector<float> tmp = lums;
        const double med = percentile(tmp, 0.5);
        std::vector<float> dev(lums.size());
        for (size_t i = 0; i < lums.size(); ++i) dev[i] = static_cast<float>(std::fabs(lums[i] - med));
        const double mad = percentile(dev, 0.5);
        const double sigma = 1.4826 * mad;
        tmp = lums;
        const double hi = percentile(tmp, 0.9995);
        info.autoMedian = med;
        info.autoSigma = sigma;
        // Keep the sky pedestal above black so background noise is symmetric
        // (not half-clipped to zero) and the sky lands at a natural dark grey.
        if (black < 0.0) black = med - 1.1 * sigma;
        if (white < 0.0) white = std::max(hi, black + 1e-6);
    }
    if (white <= black) white = black + 1e-6;
    const double asinhK = std::max(0.1, opts.asinhK);
    const double invRange = 1.0 / (white - black);
    const bool useAsinh = (opts.stretch == "auto" || opts.stretch == "asinh");
    const bool useMtf = (opts.stretch == "mtf");
    const bool useGhs = (opts.stretch == "ghs");
    const double asinhNorm = useAsinh ? 1.0 / std::asinh(asinhK) : 1.0;
    const double mtfM = std::clamp(opts.mtfMidtone, 0.02, 0.95);
    GhsTransform ghs;
    if (useGhs) ghs.init(opts.ghsD, opts.ghsB, opts.ghsSp, opts.ghsLp, opts.ghsHp);

    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    int w = oriW, h = oriH;
    if (opts.maxEdge > 0 && std::max(oriW, oriH) > opts.maxEdge) {
        const double sc = static_cast<double>(opts.maxEdge) / static_cast<double>(std::max(oriW, oriH));
        w = std::max(1, static_cast<int>(std::lround(oriW * sc)));
        h = std::max(1, static_cast<int>(std::lround(oriH * sc)));
    }
    outW = w;
    outH = h;
    info.width = w;
    info.height = h;
    info.blackPoint = black;
    info.whitePoint = white;
    info.asinhK = asinhK;
    if constexpr (WANT16) out16->resize(static_cast<size_t>(w) * h * 3);
    else out8->assign(static_cast<size_t>(w) * h * 4, 255);

    auto store = [&](int ox, int oy, const double s[3]) {
        const size_t idx = static_cast<size_t>(oy) * w + ox;
        if constexpr (WANT16) {
            for (int c = 0; c < 3; ++c)
                (*out16)[idx * 3 + c] =
                    static_cast<uint16_t>(std::lround(std::clamp(s[c], 0.0, 1.0) * 65535.0));
        } else {
            uint8_t* dst = &(*out8)[idx * 4];
            for (int c = 0; c < 3; ++c)
                dst[c] = static_cast<uint8_t>(std::lround(std::clamp(s[c], 0.0, 1.0) * 255.0));
            dst[3] = 255;
        }
    };

    auto encode = [&](int ox, int oy, double r, double g, double b) {
        const double src[3] = {r, g, b};
        double s[3];
        for (int c = 0; c < 3; ++c) {
            double x = (src[c] - black) * invRange;
            x = std::clamp(x, 0.0, 1.0);
            if (useAsinh) x = std::asinh(asinhK * x) * asinhNorm;
            else if (useMtf) x = std::clamp(((mtfM - 1.0) * x) / ((2.0 * mtfM - 1.0) * x - mtfM), 0.0, 1.0);
            else if (useGhs) x = ghs.apply(x);
            s[c] = srgbEncode(x);
        }
        store(ox, oy, s);
    };

    if (w == oriW && h == oriH) {
        for (int oy = 0; oy < h; ++oy) {
            for (int ox = 0; ox < w; ++ox) {
                int sx, sy;
                if (flip & 4) { sx = oy; sy = ox; } else { sx = ox; sy = oy; }
                if (flip & 2) sy = H - 1 - sy;
                if (flip & 1) sx = W - 1 - sx;
                double R, G, B;
                sd.demosaic(sx, sy, R, G, B);
                encode(ox, oy, R - skyMed[0], G - skyMed[1], B - skyMed[2]);
            }
        }
    } else {
        auto sampleOriented = [&](int ux, int uy, double& R, double& G, double& B) {
            ux = std::clamp(ux, 0, oriW - 1);
            uy = std::clamp(uy, 0, oriH - 1);
            int sx, sy;
            if (flip & 4) { sx = uy; sy = ux; } else { sx = ux; sy = uy; }
            if (flip & 2) sy = H - 1 - sy;
            if (flip & 1) sx = W - 1 - sx;
            sd.demosaic(sx, sy, R, G, B);
        };
        const double rx = static_cast<double>(oriW) / w;
        const double ry = static_cast<double>(oriH) / h;
        for (int oy = 0; oy < h; ++oy) {
            const double v = (oy + 0.5) * ry - 0.5;
            const int iy0 = static_cast<int>(std::floor(v));
            const double fy = v - iy0;
            for (int ox = 0; ox < w; ++ox) {
                const double u = (ox + 0.5) * rx - 0.5;
                const int ix0 = static_cast<int>(std::floor(u));
                const double fx = u - ix0;
                double r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
                sampleOriented(ix0, iy0, r00, g00, b00);
                sampleOriented(ix0 + 1, iy0, r10, g10, b10);
                sampleOriented(ix0, iy0 + 1, r01, g01, b01);
                sampleOriented(ix0 + 1, iy0 + 1, r11, g11, b11);
                const double R = (r00 * (1 - fx) + r10 * fx) * (1 - fy) + (r01 * (1 - fx) + r11 * fx) * fy;
                const double G = (g00 * (1 - fx) + g10 * fx) * (1 - fy) + (g01 * (1 - fx) + g11 * fx) * fy;
                const double B = (b00 * (1 - fx) + b10 * fx) * (1 - fy) + (b01 * (1 - fx) + b11 * fx) * fy;
                encode(ox, oy, R - skyMed[0], G - skyMed[1], B - skyMed[2]);
            }
        }
    }
    if constexpr (WANT16) {
        postProcessRgb<uint16_t>(out16->data(), w, h, 3, 65535, opts);
    } else {
        postProcessRgb<uint8_t>(out8->data(), w, h, 4, 255, opts);
    }
    return true;
}


// Shared streaming RGB drizzle develop: raw linear rows are produced on the
// fly (background subtraction, WB, highlight recovery, colour matrix) and the
// linear chroma Gaussian runs over a sliding window of horizontally blurred
// chroma rows, avoiding full-frame linear planes.
template <bool WANT16>
bool developStreamRgbImpl(const std::vector<float>& rgbMaster, int W, int H,
                          const float preMul[4], const float rgbCam[3][4], int flip,
                          const DevelopOptions& opts, std::vector<uint8_t>* out8,
                          std::vector<uint16_t>* out16, int& outW, int& outH,
                          DevelopResult& info, std::string& err) {
    info = DevelopResult{};
    const size_t N = static_cast<size_t>(W) * H;
    if (W <= 0 || H <= 0 || rgbMaster.size() != N * 3) {
        err = "invalid RGB master buffer";
        return false;
    }
    // White balance gains per RGB channel (same policy as developMasterRgb).
    double gain[3] = {1.0, 1.0, 1.0};
    if (opts.wb == "camera") {
        if (preMul[1] > 1e-6f) {
            gain[0] = preMul[0] / preMul[1];
            gain[2] = preMul[2] / preMul[1];
        }
    } else if (opts.wb == "neutral") {
        std::vector<float> vals[3];
        for (size_t i = 0; i < N; i += 17) {
            for (int c = 0; c < 3; ++c) {
                const float v = rgbMaster[i * 3 + c];
                if (std::isnan(v) || v <= 0.0002f || v > 0.5f) continue;
                vals[c].push_back(v);
            }
        }
        if (!vals[0].empty() && !vals[1].empty() && !vals[2].empty()) {
            const double medR = percentile(vals[0], 0.5);
            const double medG = percentile(vals[1], 0.5);
            const double medB = percentile(vals[2], 0.5);
            if (medR > 1e-7 && medG > 1e-7 && medB > 1e-7) {
                gain[0] = std::clamp(medG / medR, 0.1, 10.0);
                gain[2] = std::clamp(medG / medB, 0.1, 10.0);
                if (preMul[1] > 1e-6f) {
                    const double camR = preMul[0] / preMul[1];
                    const double camB = preMul[2] / preMul[1];
                    constexpr double kWbDaylight = 0.35;
                    if (gain[0] < 8.0 && gain[2] < 8.0 && camR > 0.1 && camB > 0.1) {
                        gain[0] = std::pow(gain[0], 1.0 - kWbDaylight) * std::pow(camR, kWbDaylight);
                        gain[2] = std::pow(gain[2], 1.0 - kWbDaylight) * std::pow(camB, kWbDaylight);
                    }
                }
            }
        }
    }
    const BackgroundModel bgModel = opts.removeGradient ? fitBackgroundRgb(rgbMaster.data(), W, H) : BackgroundModel{};
    info.wbGains[0] = gain[0];
    info.wbGains[1] = 1.0;
    info.wbGains[2] = gain[2];

    const double chromaAmt = std::clamp(opts.chromaDenoise, 0.0, 1.0);
    const bool doChroma = chromaAmt > 1e-6;
    int cRad = 0;
    std::vector<float> cK;
    if (doChroma) {
        const double sigma = 2.5 * chromaAmt * std::clamp(opts.finishScale, 0.05, 4.0);
        cRad = std::max(1, static_cast<int>(std::ceil(3.0 * sigma)));
        cK.resize(2 * cRad + 1);
        double ksum = 0.0;
        for (int i = -cRad; i <= cRad; ++i) {
            const double v = std::exp(-0.5 * (i * i) / (sigma * sigma));
            cK[i + cRad] = static_cast<float>(v);
            ksum += v;
        }
        for (float& v : cK) v = static_cast<float>(v / ksum);
    }

    // Raw linear row: background removal, white balance, highlight recovery
    // and colour matrix (identical to developMasterRgb).
    auto makeLinRow = [&](int sy, float* outR, float* outG, float* outB) {
        const float* src = rgbMaster.data() + static_cast<size_t>(sy) * W * 3;
        for (int x = 0; x < W; ++x) {
            const float rawR = src[x * 3 + 0];
            const float rawG = src[x * 3 + 1];
            const float rawB = src[x * 3 + 2];
            double r = rawR, g = rawG, b = rawB;
            if (bgModel.valid) {
                r -= bgModel.eval(x, sy, 0);
                g -= bgModel.eval(x, sy, 1);
                b -= bgModel.eval(x, sy, 2);
            }
            r *= gain[0];
            g *= gain[1];
            b *= gain[2];
            const double maxRaw = std::max(static_cast<double>(rawR),
                                           std::max(static_cast<double>(rawG), static_cast<double>(rawB)));
            const double t = std::clamp((maxRaw - 0.925) / (0.985 - 0.925), 0.0, 1.0);
            if (t > 0.0) {
                const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const double sm = t * t * (3.0 - 2.0 * t);
                r += sm * (Y - r);
                g += sm * (Y - g);
                b += sm * (Y - b);
            }
            outR[x] = static_cast<float>(rgbCam[0][0] * r + rgbCam[0][1] * g + rgbCam[0][2] * b);
            outG[x] = static_cast<float>(rgbCam[1][0] * r + rgbCam[1][1] * g + rgbCam[1][2] * b);
            outB[x] = static_cast<float>(rgbCam[2][0] * r + rgbCam[2][1] * g + rgbCam[2][2] * b);
        }
    };

    const int ringN = doChroma ? (2 * cRad + 1) : 1;
    std::vector<float> ringY(static_cast<size_t>(ringN) * W), ringCr(static_cast<size_t>(ringN) * W),
        ringCb(static_cast<size_t>(ringN) * W);
    std::vector<float> tmpR(W), tmpG(W), tmpB(W), rawCr(W), rawCb(W);
    std::vector<float> rowR(W), rowG(W), rowB(W);
    int loadedMax = -1;
    auto loadChromaRow = [&](int y) {
        makeLinRow(y, tmpR.data(), tmpG.data(), tmpB.data());
        const size_t base = static_cast<size_t>(y % ringN) * W;
        float* yp = ringY.data() + base;
        float* crp = ringCr.data() + base;
        float* cbp = ringCb.data() + base;
        for (int x = 0; x < W; ++x) {
            const float yv = 0.2126f * tmpR[x] + 0.7152f * tmpG[x] + 0.0722f * tmpB[x];
            yp[x] = yv;
            rawCr[x] = tmpR[x] - yv;
            rawCb[x] = tmpB[x] - yv;
        }
        for (int x = 0; x < W; ++x) {
            double cr = 0.0, cb = 0.0;
            for (int d = -cRad; d <= cRad; ++d) {
                const int xx = std::clamp(x + d, 0, W - 1);
                const float w = cK[d + cRad];
                cr += w * rawCr[xx];
                cb += w * rawCb[xx];
            }
            crp[x] = static_cast<float>(cr);
            cbp[x] = static_cast<float>(cb);
        }
    };
    auto getRow = [&](int r) {
        if (!doChroma) {
            makeLinRow(r, rowR.data(), rowG.data(), rowB.data());
            return;
        }
        const int lim = std::min(H - 1, r + cRad);
        while (loadedMax < lim) {
            ++loadedMax;
            loadChromaRow(loadedMax);
        }
        const size_t yBase = static_cast<size_t>(r % ringN) * W;
        for (int x = 0; x < W; ++x) {
            double cr = 0.0, cb = 0.0;
            for (int s = -cRad; s <= cRad; ++s) {
                const int rr = std::clamp(r + s, 0, H - 1);
                const size_t rb = static_cast<size_t>(rr % ringN) * W;
                const float w = cK[s + cRad];
                cr += w * ringCr[rb + x];
                cb += w * ringCb[rb + x];
            }
            const float yv = ringY[yBase + x];
            const float rv = yv + static_cast<float>(cr);
            const float bv = yv + static_cast<float>(cb);
            const float gv = (yv - 0.2126f * rv - 0.0722f * bv) / 0.7152f;
            rowR[x] = rv;
            rowG[x] = gv;
            rowB[x] = bv;
        }
    };

    // Pass A: background neutralization samples (post linear chroma denoise).
    std::vector<float> samples;
    samples.reserve((N / 11 + 16) * 3);
    for (int r = 0; r < H; ++r) {
        getRow(r);
        const size_t rowStart = static_cast<size_t>(r) * W;
        for (size_t x = (11 - (rowStart % 11)) % 11; x < static_cast<size_t>(W); x += 11) {
            const float rr = rowR[x], gg = rowG[x], bb = rowB[x];
            if (std::isnan(rr) || std::isnan(gg) || std::isnan(bb)) continue;
            samples.push_back(rr);
            samples.push_back(gg);
            samples.push_back(bb);
        }
    }
    double skyMed[3] = {0.0, 0.0, 0.0};
    const bool subtractSky = opts.wb == "neutral" && !samples.empty();
    if (subtractSky) {
        for (int c = 0; c < 3; ++c) {
            std::vector<float> v;
            v.reserve(samples.size() / 3);
            for (size_t k = c; k < samples.size(); k += 3) v.push_back(samples[k]);
            skyMed[c] = percentile(v, 0.5);
        }
    }
    // Auto levels on luminance samples (after neutralization, same iteration
    // and predicate as developMasterRgb).
    std::vector<float> lums;
    lums.reserve(samples.size() / 3);
    for (size_t k = 0; k + 2 < samples.size(); k += 3) {
        float rr = samples[k], gg = samples[k + 1], bb = samples[k + 2];
        if (opts.wb == "neutral") {
            rr -= static_cast<float>(skyMed[0]);
            gg -= static_cast<float>(skyMed[1]);
            bb -= static_cast<float>(skyMed[2]);
        }
        const float l = 0.2126f * rr + 0.7152f * gg + 0.0722f * bb;
        if (l > 0.0f || opts.removeGradient || opts.wb == "neutral") lums.push_back(l);
    }
    samples.clear();
    samples.shrink_to_fit();
    if (lums.empty()) {
        err = "empty RGB master image";
        return false;
    }
    double black = opts.blackPoint, white = opts.whitePoint;
    if (black < 0.0 || white < 0.0) {
        std::vector<float> tmp = lums;
        const double med = percentile(tmp, 0.5);
        std::vector<float> dev(lums.size());
        for (size_t i = 0; i < lums.size(); ++i) dev[i] = static_cast<float>(std::fabs(lums[i] - med));
        const double mad = percentile(dev, 0.5);
        const double sigma = 1.4826 * mad;
        tmp = lums;
        const double hi = percentile(tmp, 0.9995);
        info.autoMedian = med;
        info.autoSigma = sigma;
        if (black < 0.0) black = med - 0.8 * sigma;
        if (white < 0.0) white = std::max(hi, black + 1e-6);
    }
    lums.clear();
    lums.shrink_to_fit();
    if (white <= black) white = black + 1e-6;
    const double asinhK = std::max(0.1, opts.asinhK);
    const double invRange = 1.0 / (white - black);
    const bool useAsinh = (opts.stretch == "auto" || opts.stretch == "asinh");
    const bool useMtf = (opts.stretch == "mtf");
    const bool useGhs = (opts.stretch == "ghs");
    const double asinhNorm = useAsinh ? 1.0 / std::asinh(asinhK) : 1.0;
    const double mtfM = std::clamp(opts.mtfMidtone, 0.02, 0.95);
    GhsTransform ghs;
    if (useGhs) ghs.init(opts.ghsD, opts.ghsB, opts.ghsSp, opts.ghsLp, opts.ghsHp);

    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    outW = oriW;
    outH = oriH;
    info.width = outW;
    info.height = outH;
    info.blackPoint = black;
    info.whitePoint = white;
    info.asinhK = asinhK;
    if constexpr (WANT16) out16->resize(static_cast<size_t>(outW) * outH * 3);
    else out8->assign(static_cast<size_t>(outW) * outH * 4, 255);

    // Pass B: encode into the oriented output buffer.
    loadedMax = -1;
    const bool doSubtract = opts.wb == "neutral" && subtractSky;
    for (int sy = 0; sy < H; ++sy) {
        getRow(sy);
        for (int sx = 0; sx < W; ++sx) {
            float rf = rowR[sx], gf = rowG[sx], bf = rowB[sx];
            if (doSubtract) {
                rf -= static_cast<float>(skyMed[0]);
                gf -= static_cast<float>(skyMed[1]);
                bf -= static_cast<float>(skyMed[2]);
            }
            int a = (flip & 1) ? (W - 1 - sx) : sx;
            int b = (flip & 2) ? (H - 1 - sy) : sy;
            int ox, oy;
            if (flip & 4) { ox = b; oy = a; } else { ox = a; oy = b; }
            const size_t idx = static_cast<size_t>(oy) * outW + ox;
            double r0 = rf, g0 = gf, b0 = bf;
            const double src[3] = {r0, g0, b0};
            if constexpr (WANT16) {
                uint16_t* d = &(*out16)[idx * 3];
                for (int c = 0; c < 3; ++c) {
                    double x = src[c];
                    if (std::isnan(x)) x = black;
                    x = (x - black) * invRange;
                    x = std::clamp(x, 0.0, 1.0);
                    if (useAsinh) x = std::asinh(asinhK * x) * asinhNorm;
                    else if (useMtf) x = std::clamp(((mtfM - 1.0) * x) / ((2.0 * mtfM - 1.0) * x - mtfM), 0.0, 1.0);
                    else if (useGhs) x = ghs.apply(x);
                    const float sv = srgbEncode(x);
                    d[c] = static_cast<uint16_t>(std::lround(sv * 65535.0f));
                }
            } else {
                uint8_t* d = &(*out8)[idx * 4];
                for (int c = 0; c < 3; ++c) {
                    double x = src[c];
                    if (std::isnan(x)) x = black;
                    x = (x - black) * invRange;
                    x = std::clamp(x, 0.0, 1.0);
                    if (useAsinh) x = std::asinh(asinhK * x) * asinhNorm;
                    else if (useMtf) x = std::clamp(((mtfM - 1.0) * x) / ((2.0 * mtfM - 1.0) * x - mtfM), 0.0, 1.0);
                    else if (useGhs) x = ghs.apply(x);
                    const float sv = srgbEncode(x);
                    d[c] = static_cast<uint8_t>(std::lround(sv * 255.0f));
                }
                d[3] = 255;
            }
        }
    }
    // Same finishing as developMasterRgb (chroma blur scaled by finishScale).
    DevelopOptions ppOpts = opts;
    if constexpr (WANT16) {
        postProcessRgb<uint16_t>(out16->data(), outW, outH, 3, 65535, ppOpts);
    } else {
        postProcessRgb<uint8_t>(out8->data(), outW, outH, 4, 255, ppOpts);
    }
    return true;
}

}  // namespace

bool developMasterToRgba8(const std::vector<float>& master, int W, int H, const CfaPattern& cfa,
                          const float preMul[4], const float rgbCam[3][4], int flip,
                          const DevelopOptions& opts, std::vector<uint8_t>& rgba, int& outW, int& outH,
                          DevelopResult& info, std::string& err) {
    return developStreamImpl<false>(master, W, H, cfa, preMul, rgbCam, flip, opts, &rgba, nullptr,
                                    outW, outH, info, err);
}

bool developMasterToRgb16(const std::vector<float>& master, int W, int H, const CfaPattern& cfa,
                          const float preMul[4], const float rgbCam[3][4], int flip,
                          const DevelopOptions& opts, std::vector<uint16_t>& rgb16, int& outW, int& outH,
                          DevelopResult& info, std::string& err) {
    return developStreamImpl<true>(master, W, H, cfa, preMul, rgbCam, flip, opts, nullptr, &rgb16,
                                   outW, outH, info, err);
}

bool developMasterRgbToRgba8(const std::vector<float>& rgbMaster, int W, int H,
                             const float preMul[4], const float rgbCam[3][4], int flip,
                             const DevelopOptions& opts, std::vector<uint8_t>& rgba,
                             int& outW, int& outH, DevelopResult& info, std::string& err) {
    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    if (opts.maxEdge > 0 && std::max(oriW, oriH) > opts.maxEdge) {
        DevelopResult full;
        if (!developMasterRgb(rgbMaster, W, H, preMul, rgbCam, flip, opts, full, err)) return false;
        outW = full.width;
        outH = full.height;
        rgba.resize(static_cast<size_t>(outW) * outH * 4);
        for (size_t i = 0; i < static_cast<size_t>(outW) * outH; ++i) {
            rgba[i * 4 + 0] = full.rgb8[i * 3 + 0];
            rgba[i * 4 + 1] = full.rgb8[i * 3 + 1];
            rgba[i * 4 + 2] = full.rgb8[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
        full.rgb8.clear();
        full.rgb16.clear();
        info = std::move(full);
        return true;
    }
    return developStreamRgbImpl<false>(rgbMaster, W, H, preMul, rgbCam, flip, opts, &rgba, nullptr,
                                       outW, outH, info, err);
}

bool developMasterRgbToRgb16(const std::vector<float>& rgbMaster, int W, int H,
                             const float preMul[4], const float rgbCam[3][4], int flip,
                             const DevelopOptions& opts, std::vector<uint16_t>& rgb16,
                             int& outW, int& outH, DevelopResult& info, std::string& err) {
    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    if (opts.maxEdge > 0 && std::max(oriW, oriH) > opts.maxEdge) {
        DevelopResult full;
        if (!developMasterRgb(rgbMaster, W, H, preMul, rgbCam, flip, opts, full, err)) return false;
        outW = full.width;
        outH = full.height;
        rgb16 = std::move(full.rgb16);
        full.rgb8.clear();
        info = std::move(full);
        info.rgb16.clear();
        return true;
    }
    return developStreamRgbImpl<true>(rgbMaster, W, H, preMul, rgbCam, flip, opts, nullptr, &rgb16,
                                      outW, outH, info, err);
}

}  // namespace astro
