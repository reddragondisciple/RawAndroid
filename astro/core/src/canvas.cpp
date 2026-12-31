#include "astro/canvas.h"

#include <algorithm>

namespace astro {

int Warp::termCount(int degree) {
    switch (degree) {
        case 0: return 0;
        case 1: return 3;
        case 2: return 6;
        default: return 10;
    }
}

void Warp::normalization(int canvasW, int canvasH, double& outCx, double& outCy, double& outScale) {
    outCx = 0.5 * (canvasW - 1);
    outCy = 0.5 * (canvasH - 1);
    outScale = 0.5 * std::max(canvasW, canvasH);
    if (outScale <= 0) outScale = 1.0;
}

Warp Warp::make(int degree, int canvasW, int canvasH) {
    Warp w;
    w.degree = degree;
    normalization(canvasW, canvasH, w.cx, w.cy, w.scale);
    return w;
}

int Warp::buildTerms(double nx, double ny, double t[10]) {
    const double nx2 = nx * nx, ny2 = ny * ny, nxy = nx * ny;
    t[0] = 1.0;
    t[1] = nx;
    t[2] = ny;
    t[3] = nx2;
    t[4] = nxy;
    t[5] = ny2;
    t[6] = nx2 * nx;
    t[7] = nx2 * ny;
    t[8] = nx * ny2;
    t[9] = ny2 * ny;
    return 10;
}

void Warp::map(double u, double v, double& x, double& y) const {
    if (degree == 0) {
        x = u;
        y = v;
        return;
    }
    const double nx = (u - cx) / scale;
    const double ny = (v - cy) / scale;
    double t[10];
    buildTerms(nx, ny, t);
    const int n = termCount(degree);
    double sx = 0, sy = 0;
    for (int i = 0; i < n; ++i) {
        sx += ax[i] * t[i];
        sy += ay[i] * t[i];
    }
    x = sx;
    y = sy;
}

}  // namespace astro
