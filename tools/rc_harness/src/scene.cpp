#include "scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace rch::scene {

namespace {
Vec3 sub(const Vec3& a, const Vec3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
Vec3 cross(const Vec3& a, const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}
float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3 normalize(const Vec3& a)
{
    const float l = std::sqrt(dot(a, a));
    return { a[0] / l, a[1] / l, a[2] / l };
}

bool invert4(const double m[16], double out[16])
{
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0)
        return false;
    for (int i = 0; i < 16; ++i)
        out[i] = inv[i] / det;
    return true;
}
} // namespace

Vec3 Camera::forward() const { return normalize(sub(target, position)); }
Vec3 Camera::right() const { return normalize(cross({ 0.0f, 1.0f, 0.0f }, forward())); }
Vec3 Camera::up() const { return cross(forward(), right()); }
float Camera::tanHalfY() const { return std::tan(0.5f * fovY); }

float Camera::deviceDepth(float z) const
{
    const double a = farZ / double(farZ - nearZ), b = -double(farZ) * nearZ / double(farZ - nearZ);
    const double d = a + b / z;
    return float(reversedZ ? 1.0 - d : d);
}

double Camera::viewZ(double d) const
{
    if (reversedZ)
        d = 1.0 - d;
    const double a = farZ / double(farZ - nearZ), b = -double(farZ) * nearZ / double(farZ - nearZ);
    return b / (d - a);
}

std::array<float, 16> Camera::viewProjection() const
{
    const Vec3 r = right(), u = up(), f = forward();
    const double sy = 1.0 / tanHalfY(), sx = sy / aspect();
    const double a = farZ / double(farZ - nearZ), b = -double(farZ) * nearZ / double(farZ - nearZ);
    // view rows
    const double view[3][4] = { { r[0], r[1], r[2], -dot(r, position) }, { u[0], u[1], u[2], -dot(u, position) },
        { f[0], f[1], f[2], -dot(f, position) } };
    std::array<float, 16> m{};
    for (int c = 0; c < 4; ++c) {
        m[0 + c] = float(sx * view[0][c]);
        m[4 + c] = float(sy * view[1][c]);
        const double zrow = a * view[2][c] + (c == 3 ? b : 0.0);
        const double wrow = view[2][c];
        m[8 + c] = float(reversedZ ? wrow - zrow : zrow);
        m[12 + c] = float(wrow);
    }
    return m;
}

std::array<float, 16> Camera::inverseViewProjection() const
{
    const auto m = viewProjection();
    double d[16], inv[16];
    for (int i = 0; i < 16; ++i)
        d[i] = m[i];
    invert4(d, inv);
    std::array<float, 16> out{};
    for (int i = 0; i < 16; ++i)
        out[i] = float(inv[i]);
    return out;
}

void Camera::pixelRay(uint32_t x, uint32_t y, Vec3& origin, Vec3& direction) const
{
    const float u = (float(x) + 0.5f) / float(width), v = (float(y) + 0.5f) / float(height);
    const float nx = (2.0f * u - 1.0f) * tanHalfY() * aspect(), ny = (1.0f - 2.0f * v) * tanHalfY();
    const Vec3 r = right(), up_ = up(), f = forward();
    origin = position;
    for (int i = 0; i < 3; ++i)
        direction[i] = f[i] + nx * r[i] + ny * up_[i];
}

std::array<double, 3> Camera::reconstruct(uint32_t x, uint32_t y, float d) const
{
    const double z = viewZ(d);
    const double u = (double(x) + 0.5) / width, v = (double(y) + 0.5) / height;
    const double nx = (2.0 * u - 1.0) * tanHalfY() * aspect(), ny = (1.0 - 2.0 * v) * tanHalfY();
    const Vec3 r = right(), up_ = up(), f = forward();
    std::array<double, 3> p{};
    for (int i = 0; i < 3; ++i)
        p[i] = position[i] + z * (f[i] + nx * r[i] + ny * up_[i]);
    return p;
}

std::optional<Hit> Scene::raycast(const Vec3& o, const Vec3& d, float tMax) const
{
    std::optional<Hit> best;
    // Plane (front face only: +y).
    if (d[1] < 0.0f && o[1] > planeY) {
        const float t = (planeY - o[1]) / d[1];
        const float x = o[0] + t * d[0], z = o[2] + t * d[2];
        if (t > 0.0f && t < tMax && std::abs(x) <= planeExtent && std::abs(z) <= planeExtent)
            best = Hit{ t, { 0.0f, 1.0f, 0.0f }, 1 };
    }
    // Box (slab test; normal of the entry face).
    float t0 = 0.0f, t1 = std::numeric_limits<float>::infinity();
    int axis = -1;
    float sign = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (d[i] == 0.0f) {
            if (o[i] < box.lo[i] || o[i] > box.hi[i])
                return best;
            continue;
        }
        float a = (box.lo[i] - o[i]) / d[i], b = (box.hi[i] - o[i]) / d[i];
        float s = -1.0f;
        if (a > b) {
            std::swap(a, b);
            s = 1.0f;
        }
        if (a > t0) {
            t0 = a;
            axis = i;
            sign = s;
        }
        t1 = std::min(t1, b);
    }
    if (axis >= 0 && t0 <= t1 && t0 > 0.0f && t0 < tMax && (!best || t0 < best->t)) {
        Vec3 n = { 0.0f, 0.0f, 0.0f };
        n[axis] = sign;
        best = Hit{ t0, n, 2 };
    }
    return best;
}

uint16_t floatToHalf(float v)
{
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const float a = std::abs(v);
    if (!(a > 0.0f))
        return uint16_t(sign);
    if (a >= 65520.0f)
        return uint16_t(sign | 0x7c00u);
    int e;
    std::frexp(a, &e); // a = m * 2^e, m in [0.5, 1)
    if (e - 1 < -14) {
        const uint32_t m = uint32_t(std::nearbyint(a * 16777216.0f));
        return uint16_t(sign | m);
    }
    const float scaled = std::ldexp(a, 10 - (e - 1)); // [1024, 2048)
    uint32_t m = uint32_t(std::nearbyint(scaled));    // round to nearest even (default rounding mode)
    int exp = e - 1;
    if (m == 2048u) {
        m = 1024u;
        ++exp;
    }
    return uint16_t(sign | (uint32_t(exp + 15) << 10) | (m & 0x3ffu));
}

float halfToFloat(uint16_t h)
{
    const float s = (h & 0x8000u) ? -1.0f : 1.0f;
    const uint32_t e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
    if (e == 0)
        return s * std::ldexp(float(m), -24);
    if (e == 31)
        return s * std::numeric_limits<float>::infinity();
    return s * std::ldexp(float(m | 0x400u), int(e) - 25);
}

Images render(const Scene& scene, const Camera& camera, float roughness)
{
    Images img;
    img.width = camera.width;
    img.height = camera.height;
    const size_t n = size_t(camera.width) * camera.height;
    img.depth.assign(n, camera.reversedZ ? 0.0f : 1.0f);
    img.normals.assign(n * 4, 0);
    img.surface.assign(n, 0);
    img.viewZ.assign(n, 0.0f);
    for (uint32_t y = 0; y < camera.height; ++y) {
        for (uint32_t x = 0; x < camera.width; ++x) {
            Vec3 o, d;
            camera.pixelRay(x, y, o, d);
            const auto hit = scene.raycast(o, d);
            const size_t i = size_t(y) * camera.width + x;
            if (!hit || hit->t > camera.farZ)
                continue;
            img.depth[i] = camera.deviceDepth(hit->t);
            img.viewZ[i] = hit->t;
            img.surface[i] = uint8_t(hit->surface);
            for (int c = 0; c < 3; ++c)
                img.normals[i * 4 + c] = floatToHalf(hit->normal[c]);
            img.normals[i * 4 + 3] = floatToHalf(roughness);
        }
    }
    return img;
}

} // namespace rch::scene
