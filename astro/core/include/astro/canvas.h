#pragma once

#include <string>

#include "astro/types.h"

namespace astro {

// Output canvas: v1 is the rectilinear pixel plane of the reference frame.
// Later versions add projection (cylindrical/equirectangular) and panel offsets.
struct Canvas {
    int width = 0;
    int height = 0;
    std::string projection = "rectilinear";
};

// Inverse mapping from canvas (reference) coordinates to a frame's pixel
// coordinates: (u, v) on the canvas -> (x, y) in the source frame.
// Polynomial in normalized canvas coordinates nx=(u-cx)/scale, ny=(v-cy)/scale:
//   x = ax[0] + ax[1]*nx + ax[2]*ny + ax[3]*nx^2 + ...
// Terms order: 1, nx, ny, nx^2, nx*ny, ny^2, nx^3, nx^2*ny, nx*ny^2, ny^3.
// degree 0 = identity, 1 = affine (3 terms), 2 = quadratic (6), 3 = cubic (10).
struct Warp {
    int degree = 0;
    double cx = 0, cy = 0, scale = 1;
    double ax[10] = {0};
    double ay[10] = {0};

    static int termCount(int degree);
    static void normalization(int canvasW, int canvasH, double& cx, double& cy, double& scale);
    static Warp make(int degree, int canvasW, int canvasH);
    static int buildTerms(double nx, double ny, double t[10]);

    bool isIdentity() const { return degree == 0; }
    void map(double u, double v, double& x, double& y) const;

    // Convenience constructors (coefficients in normalized coordinates).
    static Warp identity() { return Warp{}; }
};

}  // namespace astro
