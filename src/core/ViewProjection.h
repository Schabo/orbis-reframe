#pragma once

// The flat view of the sphere: a pose, and the projection that turns its
// pixels into rays and back. Every implementation of the view -- the
// viewport's shaders, the GPU and CPU exports, picking in the viewport, the
// region outlines, the subject tracker's geometry -- goes through this
// header or its GLSL twin, src/render/shaders/view_projection.glsl, so they
// show the same picture.
//
// Conventions (equirect.frag's): the view looks along -Z with +Y up; a pixel
// at NDC (x, y) (y = -1 at the top) is the image-plane point
// (x * h * aspect, -y * h) at z = -1, where h is the plane's half-height.
//
// The projection is a general perspective one: the rays are cast from a
// projection centre `distortion` behind the sphere's centre, (0, 0, d), and
// the image is scaled so the picture's centre is magnified the same for
// every d. A ray at angle theta off the view axis lands at plane radius
//     r = (1 + d) sin(theta) / (d + cos(theta)),
// so d = 0 is rectilinear (tan(theta): straight lines stay straight, the
// edges stretch 1 / cos^2(theta)) and d = 1 is stereographic
// (2 tan(theta / 2): shapes keep their proportions, lines off the centre
// bow; very wide, the ground curls into a small planet). In between, the
// stretch at the edges eases as d grows. A ray is in the picture while
// d + cos(theta) > 0. At d = 0 every function here reduces to the plain
// rectilinear expressions, operation for operation, so the picture is
// unchanged to the bit.
//
// Past d = 1 the projection centre leaves the sphere: the globe, the sphere
// as a ball seen from outside. The world fits in a disc of plane radius
// sqrt((d + 1) / (d - 1)), out to acos(-1 / d) off the axis, and the plane
// beyond it has no ray (black); d -> infinity is orthographic, a hemisphere
// in a disc. The ray kept is still the far one, so the picture isn't
// mirrored and runs on from d = 1. What a pose stores, and every function
// here takes, is the amount `a` from 0 to 2: d = a up to 1, so those
// pictures are the same to the bit, and d = 1 / (2 - a) above it, worked
// in e = 2 - a = 1 / d, which keeps the far end exact and the float
// arithmetic from cancelling. A globe's size is taken as at d = 1: its
// field of view makes the picture as big as the tiny planet of that angle
// (halfHeight, fovYFor, maxFov).
//
// Natural (the Panini amount p, 0 to 1) bends only the horizontal: the rays
// land on the ellipsoid x^2 + (1 - p) y^2 + z^2 = 1 instead of the sphere,
// then the same central projection from (0, 0, d). p = 0 is the sphere,
// every function here unchanged to the bit; p = 1 the vertical cylinder,
//     x = (1 + d) sin(phi) / (d + cos(phi)),
//     y = (1 + d) tan(lambda) / (d + cos(phi))
// (phi the azimuth, lambda the elevation): verticals stay vertical and
// lines through the centre straight, while the width is the general
// perspective's -- the Panini projection at d = 1 (Sharpless et al. 2010).
// The centre is magnified as before, and the horizontal through it is
// unchanged. At d = 0 p does nothing: seen from the centre the surface's
// shape doesn't show. With p the picture isn't round, so the vertical
// half-height and the diagonal field of view are taken along their own
// lines (halfHeight, fovYFor), and a point of the sphere is put onto the
// surface before it is projected (onSurface).
//
// Fisheye (the amount f, 0 to 2) leaves the central projection for the
// radial maps of fisheye lenses, which take in the whole sphere. f = 0 is
// the view above, every function here unchanged to the bit. From 1 to 2 the
// picture is the family r = sin(k theta) / k, k = (f - 1) / 2: k = 0 is the
// equidistant fisheye, r = theta (f = 1: the back of the sphere on a rim of
// radius pi), k = 1/2 Lambert's equal-area map, r = 2 sin(theta / 2), the
// whole sphere in a disc of radius 2 -- the mirror ball, centred on where
// the view looks. Between 0 and 1 a pixel's ray is the base view's (d and
// Natural) turned toward the equidistant one's: its angle off the axis
// blended from the base's to the plane radius, its azimuth from the base's
// to the pixel's (they agree without Natural). Every map has slope 1 at the
// centre, so the centre is magnified as before, and the picture's size is
// the base view's: the field of view sets it as without Fisheye. The plane
// beyond the angle pi, where the sphere ends, is black; on a globe, so is
// the plane beyond its disc scaled by 1 / (1 - f), which grows from the
// globe's disc at f = 0 to everywhere at 1, so the black closes in or opens
// out smoothly. Plane to ray is closed form; ray to plane (rayToPlane) is
// solved, closed form from 1 up.
//
// A pose gives its field of view as the diagonal angle, corner to corner,
// so a landscape and a portrait frame take in alike, and its distortion
// either fixed or Auto (following the field of view: none for a normal view,
// stereographic for a very wide one). What a renderer draws with is lens():
// the vertical angle through the centre and the d, for the aspect it draws
// at -- the picture's, or its pane's.
//
// Header-only, no Qt: the export (reframe_flatten) and the tracker use it
// too.

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace view {

// The distortion of a pose that follows its field of view (autoDistortion).
inline constexpr float kAutoDistortion = -1.0f;
// The largest distortion amount: the globe's far end, orthographic.
inline constexpr float kMaxDistortion = 2.0f;
// The largest Fisheye amount: the mirror ball.
inline constexpr float kMaxFisheye = 2.0f;

// A view's pose: where it looks and how much it takes in.
struct Pose {
    float yaw = 0.0f;   // radians, about the vertical (Y) axis
    float pitch = 0.0f; // radians, about the horizontal (X) axis
    float roll = 0.0f;  // radians, about the view (Z) axis -- horizon tilt
    // The angle the picture spans corner to corner, radians: ~115 deg, what
    // 75 deg up and down takes in at 16:9. A double so that a vertical angle
    // turned into it (fovFor) comes back as the same float.
    double fov = 2.004501002893341;
    // The distortion amount: 0 (rectilinear) to 1 (stereographic) to 2 (the
    // globe's orthographic end), or kAutoDistortion.
    float distortion = kAutoDistortion;
    // Natural, the Panini amount p: 0 (the sphere) to 1 (the cylinder).
    float panini = 0.0f;
    // Fisheye, f: 0 (the view above) to 1 (equidistant) to 2 (the mirror
    // ball).
    float fisheye = 0.0f;

    bool distortionIsAuto() const { return distortion < 0.0f; }
    bool operator==(const Pose &) const = default;
};

// A pose's pitch has no limit: a drag or a move between keys carries on
// over the top, past straight up or down, the view upside down -- like its
// yaw and roll go round. Whether a pitch has gone over the top:
inline bool overTheTop(float pitch)
{
    constexpr float kPi = std::numbers::pi_v<float>;
    return std::abs(std::remainder(pitch, 2.0f * kPi)) > kPi / 2.0f;
}

// The same view with its pitch within the poles, [-90, 90] degrees, for
// code that steers by a direction's yaw and pitch (the subject tracker).
// Over the top, a pose looks where one turned half round in yaw and roll
// looks, tipped back by the pitch: Ry(y) Rx(p) Rz(r) = Ry(y + pi) Rx(pi - p)
// Rz(r + pi). Turning one within the poles the same way takes it back over.
// A pose within is returned as it is, to the bit (the remainder of a pitch
// within half a turn is the pitch itself).
inline Pose withinPoles(Pose pose)
{
    constexpr float kPi = std::numbers::pi_v<float>;
    if (!overTheTop(pose.pitch)) {
        pose.pitch = std::remainder(pose.pitch, 2.0f * kPi); // whole turns only
        return pose;
    }
    pose.yaw += kPi;
    pose.pitch = std::remainder(kPi - pose.pitch, 2.0f * kPi);
    pose.roll += kPi;
    return pose;
}

// The plane radius of a ray `angle` radians off the view axis (r above).
// For the picture's half-height, pass half the vertical field of view
// (Lens::fovY).
template <class T> inline T planeRadius(T angle, T distortion)
{
    if (distortion <= T(0))
        return std::tan(angle);
    if (distortion > T(1)) {
        const T e = T(2) - distortion; // 1 / d
        return (T(1) + e) * std::sin(angle) / (T(1) + e * std::cos(angle));
    }
    return (T(1) + distortion) * std::sin(angle) / (distortion + std::cos(angle));
}

// The plane's half-height for a vertical field of view (Lens::fovY); a
// globe's as at d = 1. With Natural, the ray `fovY / 2` up meets the
// ellipsoid at 1 / n of its length, n = sqrt(1 - p sin^2), so it lands at
// (1 + d) sin / (d n + cos).
template <class T> inline T halfHeight(T fovY, T distortion, T panini = T(0))
{
    const T d = std::min(distortion, T(1));
    const T a = fovY * T(0.5);
    if (panini <= T(0) || d <= T(0))
        return planeRadius(a, d);
    const T sa = std::sin(a);
    const T n = std::sqrt(T(1) - panini * sa * sa);
    return (T(1) + d) * sa / (d * n + std::cos(a));
}

// A direction (any length) -> the point of the view's surface it points
// at: itself on the sphere (unchanged at p = 0: give a unit vector), the
// ellipsoid's with Natural. Before pointToPlane, for a point of the sphere.
template <class T> inline void onSurface(T v[3], T panini)
{
    if (panini <= T(0))
        return;
    const T n = std::sqrt(v[0] * v[0] + (T(1) - panini) * v[1] * v[1] + v[2] * v[2]);
    if (n > T(0))
        for (int i = 0; i < 3; ++i)
            v[i] /= n;
}

// The globe's disc: the largest z a point of the unit sphere can have and
// still be seen, where the rays from the projection centre touch the sphere
// (z = 1 / d); for d <= 1, the centre's own plane, z = d. A polygon clipped
// against it projects edge by edge (pointToPlane).
template <class T> inline T frontLimit(T distortion)
{
    return distortion > T(1) ? T(2) - distortion : distortion;
}

// Image-plane point (x, y) -> unit view ray `out` (x, y, z). The line from the
// projection centre (0, 0, d) through (x, y, -1) meets the unit sphere (with
// Natural, the ellipsoid) on its far side. False outside a globe's disc,
// where the line misses it; `out` is then the ray at the disc's rim in that
// direction. With Natural the meeting point is the quadratic's root as on
// the sphere, with x^2 + q y^2 (q = 1 - p) for x^2 + y^2, then made a unit
// ray.
template <class T> inline bool planeToRay(T x, T y, T distortion, T out[3], T panini = T(0))
{
    if (panini > T(0) && distortion > T(0)) {
        const T q = T(1) - panini;
        const T rq = x * x + q * y * y;
        bool hit = true;
        if (distortion > T(1)) {
            const T e = T(2) - distortion;
            const T k = (T(1) + e) * (T(1) + e) - rq * (T(1) - e * e);
            const T sk = std::sqrt(std::max(k, T(0)));
            const T ww = e * e * rq + (T(1) + e) * (T(1) + e);
            const T u = (T(1) + e + e * sk) / ww;
            out[0] = u * x;
            out[1] = u * y;
            out[2] = (e * rq - (T(1) + e) * sk) / ww;
            hit = k >= T(0);
        } else {
            const T d = distortion;
            const T wz = -(T(1) + d);
            const T ww = rq + wz * wz;
            const T b = d * (T(1) + d);
            const T s = (b + std::sqrt(b * b - ww * (d * d - T(1)))) / ww;
            out[0] = s * x;
            out[1] = s * y;
            out[2] = d + s * wz;
        }
        const T invLen = T(1) / std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        for (int i = 0; i < 3; ++i)
            out[i] *= invLen;
        return hit;
    }
    if (distortion <= T(0)) {
        const T invLen = T(1) / std::sqrt(x * x + y * y + T(1));
        out[0] = x * invLen;
        out[1] = y * invLen;
        out[2] = -invLen;
        return true;
    }
    if (distortion > T(1)) {
        // The same line scaled by e = 1 / d: P = (u x, u y, z) with u the far
        // root of ww u^2 - 2 (1 + e) u + (1 - e^2) = 0.
        const T e = T(2) - distortion;
        const T rr = x * x + y * y;
        const T k = (T(1) + e) * (T(1) + e) - rr * (T(1) - e * e);
        const T sk = std::sqrt(std::max(k, T(0)));
        const T ww = e * e * rr + (T(1) + e) * (T(1) + e);
        const T u = (T(1) + e + e * sk) / ww;
        out[0] = u * x;
        out[1] = u * y;
        out[2] = (e * rr - (T(1) + e) * sk) / ww;
        if (k >= T(0))
            return true;
        const T invLen = T(1) / std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        for (int i = 0; i < 3; ++i)
            out[i] *= invLen;
        return false;
    }
    const T d = distortion;
    const T wz = -(T(1) + d); // w = (x, y, -(1 + d)): centre -> plane point
    const T ww = x * x + y * y + wz * wz;
    const T b = d * (T(1) + d); // -(centre . w)
    const T s = (b + std::sqrt(b * b - ww * (d * d - T(1)))) / ww;
    out[0] = s * x;
    out[1] = s * y;
    out[2] = d + s * wz;
    return true;
}

// Fisheye's map from 1 up, k = (f - 1) / 2: the angle off the axis of plane
// radius r, theta = asin(k r) / k (r at k = 0); false past the sphere's
// back (theta > pi), or where asin has no value (k r > 1, beyond the mirror
// ball's disc).
template <class T> inline bool fisheyeAngle(T r, T fisheye, T &theta)
{
    const T k = T(0.5) * (fisheye - T(1));
    if (k < T(1e-6)) {
        theta = r;
    } else {
        const T kr = k * r;
        theta = std::asin(std::min(kr, T(1))) / k;
        if (kr > T(1))
            return false;
    }
    return theta <= T(std::numbers::pi);
}

// And back: the plane radius of a ray `theta` off the axis, sin(k theta) / k.
template <class T> inline T fisheyeRadius(T theta, T fisheye)
{
    const T k = T(0.5) * (fisheye - T(1));
    return k < T(1e-6) ? theta : std::sin(k * theta) / k;
}

// planeToRay with Fisheye `fisheye` (f, 0 to 2): at 0 planeToRay itself.
// False where the picture is black: past the sphere's back, outside the
// mirror ball's disc, or outside a globe's disc scaled by 1 / (1 - f); `out`
// is then a ray in that direction (unit length).
template <class T> inline bool planeToRay(T x, T y, T distortion, T out[3], T panini, T fisheye)
{
    if (!(fisheye > T(0)))
        return planeToRay(x, y, distortion, out, panini);
    const T r = std::sqrt(x * x + y * y);
    const T psi = std::atan2(y, x);
    T theta = T(0);
    bool in = true;
    T azimuth = psi;
    if (fisheye >= T(1)) {
        in = fisheyeAngle(r, fisheye, theta);
    } else {
        T b[3];
        if (!planeToRay(x, y, distortion, b, panini)) {
            // Outside a globe's disc: the rim's ray, and black only past the
            // disc scaled by 1 / (1 - f).
            T s[3];
            const T g = T(1) - fisheye;
            in = planeToRay(g * x, g * y, distortion, s, panini);
        }
        const T thetaB = std::atan2(std::sqrt(b[0] * b[0] + b[1] * b[1]), -b[2]);
        const T psiB = std::atan2(b[1], b[0]);
        theta = thetaB + fisheye * (r - thetaB);
        azimuth = psiB + fisheye * std::remainder(psi - psiB, T(2) * T(std::numbers::pi));
        in = in && theta <= T(std::numbers::pi);
    }
    theta = std::min(theta, T(std::numbers::pi));
    const T s = std::sin(theta);
    out[0] = s * std::cos(azimuth);
    out[1] = s * std::sin(azimuth);
    out[2] = -std::cos(theta);
    return in;
}

// The ray of the pixel at NDC (ndcX, ndcY) of a view with half-height
// `h` (halfHeight()) and `aspect` (width / height); false where the picture
// is black, outside a globe's disc or past Fisheye's (planeToRay).
template <class T>
inline bool ndcToRay(T ndcX, T ndcY, T h, T aspect, T distortion, T out[3], T panini = T(0),
                     T fisheye = T(0))
{
    return planeToRay(ndcX * h * aspect, -ndcY * h, distortion, out, panini, fisheye);
}

// A view-space point (any length; a direction or a point on a chord between
// two) -> its image-plane point, the central projection from (0, 0, d).
// False when it isn't in front of the projection centre (z >= d - `near`);
// a straight 3D segment maps to a straight segment in the plane, so a
// polygon clipped against z = d - near projects edge by edge. On a globe
// the sphere's points past frontLimit are hidden behind its rim; that is the
// caller's to clip.
template <class T> inline bool pointToPlane(const T p[3], T distortion, T &x, T &y, T near = T(0))
{
    if (distortion > T(1)) {
        const T e = T(2) - distortion; // the depth below is e (d - z)
        const T depth = T(1) - e * p[2];
        if (!(depth > e * near))
            return false;
        const T k = (T(1) + e) / depth;
        x = p[0] * k;
        y = p[1] * k;
        return true;
    }
    const T depth = distortion - p[2]; // distance in front of the centre
    if (!(depth > near))
        return false;
    if (distortion <= T(0)) {
        x = p[0] / depth;
        y = p[1] / depth;
        return true;
    }
    const T k = (T(1) + distortion) / depth;
    x = p[0] * k;
    y = p[1] * k;
    return true;
}

// A direction (any length) -> the image-plane point the view shows it at,
// pointToPlane's counterpart for a direction with Fisheye `fisheye`; false
// where the view doesn't show it: behind the projection centre or a globe's
// rim (z >= frontLimit, depth <= `near`, as pointToPlane), or in the black.
// At f = 0 the direction is put on the view's surface and projected; from
// 1 up the map is closed form; in between it is solved: along the ray's
// azimuth for its angle (the map is radial without Natural, and the angle
// grows with the radius), then with Natural, whose azimuths differ, by
// Newton's method on the plane point from there.
template <class T>
inline bool rayToPlane(const T v[3], T distortion, T panini, T fisheye, T &x, T &y,
                       T near = T(1e-6))
{
    const double len = std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]);
    if (!(len > 0.0))
        return false;
    if (!(fisheye > T(0))) {
        T p[3] = {T(v[0] / len), T(v[1] / len), T(v[2] / len)};
        onSurface(p, panini);
        return p[2] < frontLimit(distortion) && pointToPlane(p, distortion, x, y, near);
    }
    const double u[3] = {v[0] / len, v[1] / len, v[2] / len};
    const double s = std::sqrt(u[0] * u[0] + u[1] * u[1]);
    const double theta = std::atan2(s, -u[2]);
    // The ray's azimuth; straight ahead or behind, any.
    const double cx = s > 0.0 ? u[0] / s : 1.0, cy = s > 0.0 ? u[1] / s : 0.0;
    const double f = std::min(double(fisheye), double(kMaxFisheye));
    if (f >= 1.0) {
        if (s <= 0.0 && u[2] > 0.0)
            return false; // the back of the sphere is the whole rim
        const double r = fisheyeRadius(theta, f);
        x = T(r * cx);
        y = T(r * cy);
        return true;
    }
    const double d = distortion, p = panini;
    // The angle the view shows at plane radius r along (cx, cy), and whether
    // that point is in the picture.
    const auto angleAt = [&](double r, double &a) {
        double ray[3];
        const bool in = planeToRay(r * cx, r * cy, d, ray, p, f);
        a = std::atan2(std::sqrt(ray[0] * ray[0] + ray[1] * ray[1]), -ray[2]);
        return in;
    };
    double lo = 0.0, hi = 1.0, a = 0.0;
    while (hi < 1e6 && angleAt(hi, a) && a < theta)
        hi *= 2.0;
    for (int i = 0; i < 80; ++i) {
        const double mid = 0.5 * (lo + hi);
        ((angleAt(mid, a) && a < theta) ? lo : hi) = mid;
    }
    double px = lo * cx, py = lo * cy;
    if (!(p > 0.0)) {
        if (!angleAt(lo, a) || std::abs(a - theta) > 1e-9)
            return false;
    } else {
        // Newton on the plane point: the ray's error against u, least
        // squares over its three components, the Jacobian by differences.
        const auto err = [&](double ax, double ay, double e[3]) {
            double ray[3];
            const bool in = planeToRay(ax, ay, d, ray, p, f);
            for (int k = 0; k < 3; ++k)
                e[k] = ray[k] - u[k];
            return in;
        };
        bool done = false;
        for (int it = 0; it < 40 && !done; ++it) {
            double e0[3], ex[3], ey[3];
            err(px, py, e0);
            if (e0[0] * e0[0] + e0[1] * e0[1] + e0[2] * e0[2] < 1e-26) {
                done = true;
                break;
            }
            const double h = 1e-7 * std::max(1.0, std::hypot(px, py));
            err(px + h, py, ex);
            err(px, py + h, ey);
            double jxx = 0.0, jxy = 0.0, jyy = 0.0, gx = 0.0, gy = 0.0;
            for (int k = 0; k < 3; ++k) {
                const double dx = (ex[k] - e0[k]) / h, dy = (ey[k] - e0[k]) / h;
                jxx += dx * dx;
                jxy += dx * dy;
                jyy += dy * dy;
                gx += dx * e0[k];
                gy += dy * e0[k];
            }
            const double det = jxx * jyy - jxy * jxy;
            if (!(std::abs(det) > 1e-300))
                return false;
            px -= (jyy * gx - jxy * gy) / det;
            py -= (jxx * gy - jxy * gx) / det;
        }
        double e[3];
        if (!err(px, py, e) || e[0] * e[0] + e[1] * e[1] + e[2] * e[2] > 1e-16)
            return false;
    }
    x = T(px);
    y = T(py);
    return true;
}

// A region outline -- a quad on the sphere whose edges are great-circle
// arcs, the privacy blur's shape -- as the view draws it: each edge cut
// into kOutlineSegments pieces along its arc, clipped to what the view
// sees, projected. The arcs bow in the picture wherever the projection
// isn't rectilinear, so straight lines between the projected corners
// wouldn't follow the blur.
inline constexpr int kOutlineSegments = 8;
// The most points outlineToPlane gives: the clip adds at most one point per
// edge it cuts.
inline constexpr int kOutlineMaxPoints = 8 * kOutlineSegments;

// `corner`: the quad's four corners in view space (directions, any length).
// Writes the outline's image-plane points to `out` (x, y pairs) and returns
// how many; fewer than 3 = nothing to draw. The points along each arc are
// clipped against z <= frontLimit - `near` (in front of the projection
// centre, not behind a globe's rim) as a polygon of short chords
// (Sutherland-Hodgman), so a cut outline closes along the picture's edge.
template <class T>
inline int outlineToPlane(const T corner[4][3], T distortion, T panini,
                          T out[2 * kOutlineMaxPoints], T near = T(1e-3))
{
    constexpr int kRing = 4 * kOutlineSegments;
    T ring[kRing][3];
    for (int e = 0; e < 4; ++e) {
        const T *a = corner[e], *b = corner[(e + 1) % 4];
        for (int s = 0; s < kOutlineSegments; ++s) {
            const T t = T(s) / T(kOutlineSegments);
            T *p = ring[e * kOutlineSegments + s];
            for (int k = 0; k < 3; ++k)
                p[k] = a[k] + t * (b[k] - a[k]);
            // Onto the sphere: the chord's point -> the arc's.
            const T len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            if (len > T(0))
                for (int k = 0; k < 3; ++k)
                    p[k] /= len;
            onSurface(p, panini);
        }
    }
    const T zMax = frontLimit(distortion) - near;
    int n = 0;
    for (int i = 0; i < kRing && n < kOutlineMaxPoints; ++i) {
        const T *a = ring[i], *b = ring[(i + 1) % kRing];
        const bool ina = a[2] <= zMax, inb = b[2] <= zMax;
        T c[3];
        if (ina) {
            pointToPlane(a, distortion, out[n * 2], out[n * 2 + 1]);
            ++n;
        }
        if (ina != inb && n < kOutlineMaxPoints) {
            const T t = (zMax - a[2]) / (b[2] - a[2]);
            for (int k = 0; k < 3; ++k)
                c[k] = a[k] + t * (b[k] - a[k]);
            pointToPlane(c, distortion, out[n * 2], out[n * 2 + 1]);
            ++n;
        }
    }
    return n;
}

// outlineToPlane with Fisheye `fisheye`: at 0 the above. Otherwise the
// points along each arc go through rayToPlane, which doesn't map a chord
// straight; where the arc leaves the picture its last point in it is found
// by bisection along the arc, so a cut outline closes along the edge of
// what the view shows.
template <class T>
inline int outlineToPlane(const T corner[4][3], T distortion, T panini, T fisheye,
                          T out[2 * kOutlineMaxPoints])
{
    if (!(fisheye > T(0)))
        return outlineToPlane(corner, distortion, panini, out);
    constexpr int kRing = 4 * kOutlineSegments;
    T ring[kRing][3];
    for (int e = 0; e < 4; ++e) {
        const T *a = corner[e], *b = corner[(e + 1) % 4];
        for (int s = 0; s < kOutlineSegments; ++s) {
            const T t = T(s) / T(kOutlineSegments);
            for (int k = 0; k < 3; ++k)
                ring[e * kOutlineSegments + s][k] = a[k] + t * (b[k] - a[k]);
        }
    }
    const auto project = [&](const T p[3], T &x, T &y) {
        return rayToPlane(p, distortion, panini, fisheye, x, y);
    };
    int n = 0;
    for (int i = 0; i < kRing && n < kOutlineMaxPoints; ++i) {
        const T *a = ring[i], *b = ring[(i + 1) % kRing];
        T ax, ay, bx, by;
        const bool ina = project(a, ax, ay), inb = project(b, bx, by);
        if (ina) {
            out[n * 2] = ax;
            out[n * 2 + 1] = ay;
            ++n;
        }
        if (ina != inb && n < kOutlineMaxPoints) {
            // The edge of the picture between a and b (the chord's points
            // are directions on the arc).
            T lo = T(0), hi = T(1), c[3], cx = ina ? ax : bx, cy = ina ? ay : by;
            for (int it = 0; it < 30; ++it) {
                const T mid = T(0.5) * (lo + hi);
                for (int k = 0; k < 3; ++k)
                    c[k] = a[k] + mid * (b[k] - a[k]);
                T mx, my;
                if (project(c, mx, my) == ina) {
                    lo = mid;
                    cx = mx;
                    cy = my;
                } else {
                    hi = mid;
                }
            }
            out[n * 2] = cx;
            out[n * 2 + 1] = cy;
            ++n;
        }
    }
    return n;
}

// How much Auto lets a shape in the picture's corner stretch: the radial
// over the tangential magnification there, (1 + d cos) / (d + cos) at the
// corner's angle off the axis (1 / cos rectilinear, 1 stereographic).
// Chosen by eye on riding clips with straight lines: less bends lines
// that a little stretch wouldn't spoil, more smears the corners.
inline constexpr double kAutoCornerStretch = 1.5;

// The distortion Auto gives a diagonal field of view `fov`: the least that
// keeps the corners' stretch at kAutoCornerStretch, so lines stay as
// straight as that allows -- none up to ~96 deg, 20 % at the default 115,
// ~46 % at 145, ~75 % at 200. That only nears stereographic at 360, so from
// 270 deg, where the view is a tiny planet with no straight lines left to
// keep, it eases on to full at 300 and stays there, which lets Auto go as
// wide as stereographic does.
template <class T> inline T autoDistortion(T fov)
{
    constexpr T s = T(kAutoCornerStretch);
    constexpr T kPlanetFrom = T(4.71238898038469); // 270 deg
    constexpr T kPlanetTo = T(5.235987755982989);  // 300 deg
    const T c = std::cos(fov * T(0.5));
    const T d = std::clamp((T(1) - s * c) / (s - c), T(0), T(1));
    const T t = std::clamp((fov - kPlanetFrom) / (kPlanetTo - kPlanetFrom), T(0), T(1));
    return d + (T(1) - d) * (t * t * (T(3) - T(2) * t));
}

// The distortion amount a pose renders with: its own, or Auto's for its
// field of view (never a globe: zooming out alone doesn't turn the picture
// into a disc on black).
inline double distortionOf(const Pose &pose)
{
    return pose.distortionIsAuto()
               ? autoDistortion(pose.fov)
               : std::clamp(double(pose.distortion), 0.0, double(kMaxDistortion));
}

// The field of view's range, radians diagonal. The widest keeps the corners
// short of where the projection runs off to infinity (d + cos(theta) = 0):
// 145 deg rectilinear, 330 deg stereographic (a tiny planet with the sky
// round it). Auto: the widest stereographic, its distortion grows with the
// angle fast enough to stay within it. A globe: as stereographic, its size
// is taken at d = 1.
inline constexpr double kMinFov = 0.3490658503988659; // 20 deg
template <class T> inline T maxFov(T distortion)
{
    const T d = std::clamp(distortion, T(0), T(1));
    const T margin = T(0.30543261909900765) - T(0.04363323129985824) * d; // 17.5 .. 15 deg
    return T(2) * (std::acos(-d) - margin);
}
// With Natural, at `aspect`: the corner's plane point runs off to infinity
// along (aspect, 1), where the line from the projection centre in that
// direction meets the ellipsoid, at P = (s aspect, s, d) with
// s^2 = (1 - d^2) / (aspect^2 + q); the corner's ray can reach
// acos(-d / |P|) off the axis (acos(-d) on the sphere, |P| = 1).
template <class T> inline T maxFov(T distortion, T panini, T aspect)
{
    if (panini <= T(0))
        return maxFov(distortion);
    const T d = std::clamp(distortion, T(0), T(1));
    const T margin = T(0.30543261909900765) - T(0.04363323129985824) * d;
    const T a2 = aspect * aspect;
    const T pp = (a2 + T(1)) * (T(1) - d * d) / (a2 + T(1) - panini) + d * d;
    return T(2) * (std::acos(-d / std::sqrt(pp)) - margin);
}
// The range the fields offer, without the picture's aspect: Natural's
// limit (above) is a little less, which lens() holds to.
inline double maxFov(const Pose &pose)
{
    return maxFov(pose.distortionIsAuto() ? 1.0 : double(pose.distortion));
}

// The ray angle off the axis that lands at plane radius `r`, planeRadius's
// inverse.
template <class T> inline T angleOfRadius(T r, T distortion)
{
    if (distortion <= T(0))
        return std::atan(r);
    T ray[3];
    planeToRay(r, T(0), distortion, ray);
    return std::atan2(ray[0], -ray[2]);
}

// Natural's: the ray angle off the axis of the plane point (x, y).
template <class T> inline T rayAngleAt(T x, T y, T distortion, T panini)
{
    T ray[3];
    planeToRay(x, y, distortion, ray, panini);
    return std::atan2(std::hypot(ray[0], ray[1]), -ray[2]);
}

// The vertical angle through the centre of a picture `aspect` (width /
// height) wide whose diagonal angle is `fov`, and back. Its corner's plane
// radius is the half-height times sqrt(1 + aspect^2). A globe's angles are
// taken at d = 1, as its size is. With Natural the picture isn't round: the
// corner's angle is its ray's, and the half-height that puts the corner at
// fov / 2 is found by bisection (the corner's angle grows with it).
template <class T> inline T fovYFor(T fov, T distortion, T aspect, T panini = T(0))
{
    distortion = std::min(distortion, T(1));
    if (panini > T(0) && distortion > T(0)) {
        const T target = fov * T(0.5);
        T lo = T(0), hi = T(1);
        while (hi < T(1e8) && rayAngleAt(hi * aspect, hi, distortion, panini) < target)
            hi *= T(2);
        for (int i = 0; i < 80; ++i) {
            const T mid = T(0.5) * (lo + hi);
            (rayAngleAt(mid * aspect, mid, distortion, panini) < target ? lo : hi) = mid;
        }
        T ray[3];
        planeToRay(T(0), T(0.5) * (lo + hi), distortion, ray, panini);
        return T(2) * std::atan2(ray[1], -ray[2]);
    }
    const T k = std::sqrt(T(1) + aspect * aspect);
    if (distortion <= T(0))
        return T(2) * std::atan(std::tan(fov * T(0.5)) / k);
    return T(2) * angleOfRadius(planeRadius(fov * T(0.5), distortion) / k, distortion);
}
template <class T> inline T fovFor(T fovY, T distortion, T aspect, T panini = T(0))
{
    distortion = std::min(distortion, T(1));
    if (panini > T(0) && distortion > T(0)) {
        const T h = halfHeight(fovY, distortion, panini);
        return T(2) * rayAngleAt(h * aspect, h, distortion, panini);
    }
    const T k = std::sqrt(T(1) + aspect * aspect);
    if (distortion <= T(0))
        return T(2) * std::atan(std::tan(fovY * T(0.5)) * k);
    return T(2) * angleOfRadius(planeRadius(fovY * T(0.5), distortion) * k, distortion);
}

// A viewport grab-drag's yaw/pitch solve (EquirectViewportWindow's "grab
// the picture" drag). `d` is the sphere direction under the cursor when the
// drag started, in the pose's own frame (before any stabilization); `ray`
// the view ray under the cursor now (ndcToRay's); `roll` the pose's roll,
// which a drag never changes. Solves the yaw and pitch that put `d` back
// under the cursor, each taken nearest its `yaw`/`pitch` argument so a
// drag past the pole or round the back carries on instead of wrapping.
// Where no pose at this roll can (a point near the pole dragged far to the
// side: with the horizon held, the pole stays on the picture's centre
// line), `d` comes as close to the cursor as it can instead, so the
// picture keeps following the drag; the two pitches meet there, so the
// pose doesn't jump going in or out. False only for a degenerate `d` or
// `ray` (`yaw` / `pitch` keep the arguments' values then).
template <class T> inline bool grabSolve(const T d[3], const T ray[3], T roll, T &yaw, T &pitch)
{
    // u = Rz(roll)·ray, rolled only: pitch and yaw turn it onto `d` from
    // here. `d` is normalized; `u` may be any length (its angles are all
    // that matters, and R below is relative).
    const T dn = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(dn > T(0)))
        return false;
    const T dx = d[0] / dn, dy = d[1] / dn, dz = d[2] / dn;
    const T cr = std::cos(roll), sr = std::sin(roll);
    const T ux = ray[0] * cr - ray[1] * sr;
    const T uy = ray[0] * sr + ray[1] * cr;
    const T uz = ray[2];
    constexpr T kTurn = T(2) * std::numbers::pi_v<T>;
    const auto nearest = [](T v, T to) { return v + kTurn * std::round((to - v) / kTurn); };
    // Pitch solves uy·cos p − uz·sin p = d.y -- R·cos(φ+p) = d.y with
    // R = hypot(u.y, u.z) and φ its angle. Two roots, p = ±acos(d.y/R) − φ;
    // the one nearest the pitch we have is the drag's. Past |d.y/R| = 1 the
    // nearest reachable height is the extreme, where the roots meet.
    const T r = std::hypot(uy, uz);
    if (!(r > T(0)))
        return false;
    const T un = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1] + ray[2] * ray[2]);
    const T c = std::clamp(dy * un / r, T(-1), T(1));
    const T phi = std::atan2(uz, uy);
    // Yaw turns (u.x, z) onto (d.x, d.z); with either on the axis (the
    // pole) any yaw does, and the current one stands.
    const bool dOnAxis = std::hypot(dx, dz) <= T(1e-6);
    T bestPitch = pitch, bestYaw = yaw;
    T bestDist = std::numeric_limits<T>::max();
    for (const T s : {T(1), T(-1)}) {
        const T p = nearest(s * std::acos(c) - phi, pitch);
        const T z = uy * std::sin(p) + uz * std::cos(p);
        const T w =
            !dOnAxis && std::hypot(ux, z) > T(1e-9) ? std::atan2(dx, dz) - std::atan2(ux, z) : yaw;
        const T dist = std::abs(p - pitch);
        if (dist < bestDist) {
            bestDist = dist;
            bestPitch = p;
            bestYaw = w;
        }
    }
    pitch = bestPitch;
    yaw = nearest(bestYaw, yaw);
    return true;
}

// What a renderer draws `pose` with at `aspect` (width / height): the
// vertical angle through the centre (halfHeight's), the distortion amount,
// Natural and Fisheye (which leaves the picture's size alone). The field of
// view is held in its range for that d and p -- between two keys with
// different distortions the blend can reach past it.
struct Lens {
    float fovY = 1.309f;
    float distortion = 0.0f;
    float panini = 0.0f;
    float fisheye = 0.0f;

    // Whether it takes the view shaders' view-shape build (Natural or
    // Fisheye above 0; view_projection.glsl).
    bool shaped() const { return panini > 0.0f || fisheye > 0.0f; }
};
inline Lens lens(const Pose &pose, double aspect)
{
    if (!(aspect > 0.0))
        aspect = 16.0 / 9.0;
    const double d = distortionOf(pose);
    const double p = std::clamp(double(pose.panini), 0.0, 1.0);
    const double fov = std::clamp(pose.fov, kMinFov, maxFov(d, p, aspect));
    return {static_cast<float>(fovYFor(fov, d, aspect, p)), static_cast<float>(d),
            static_cast<float>(p), std::clamp(pose.fisheye, 0.0f, kMaxFisheye)};
}

} // namespace view
