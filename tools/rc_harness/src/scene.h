// Analytic test scene (ground plane + axis-aligned box) rendered on the CPU into the formats the DLL feeds the RC
// passes: depth (D32_FLOAT / R32_FLOAT device depth) and world normals (R16G16B16A16_FLOAT, xyz normal, w roughness).
// Also the CPU ray cast used as the tracer reference.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace rch::scene {

using Vec3 = std::array<float, 3>;

struct Camera {
    Vec3 position = { 0.5f, 3.0f, -6.0f };
    Vec3 target = { 0.0f, 0.5f, 3.0f };
    float fovY = 1.0f;          // radians
    float nearZ = 0.1f, farZ = 1000.0f;
    bool reversedZ = false;     // device depth convention (contract decides; default standard 0 = near)
    uint32_t width = 128, height = 96;

    // Orthonormal basis (LH: x right, y up, z forward).
    Vec3 right() const;
    Vec3 up() const;
    Vec3 forward() const;
    float tanHalfY() const;
    float aspect() const { return float(width) / float(height); }
    // Device depth of view-space z, and back.
    float deviceDepth(float viewZ) const;
    double viewZ(double deviceDepth) const;
    // Row-major view-projection rows (clip = M * (world, 1)), for constant buffers.
    std::array<float, 16> viewProjection() const;
    std::array<float, 16> inverseViewProjection() const;
    // World ray through the pixel centre (direction with view-space z component 1, i.e. t == view z).
    void pixelRay(uint32_t x, uint32_t y, Vec3& origin, Vec3& direction) const;
    // World position from pixel centre + device depth (double precision mirror of the shader reconstruction).
    std::array<double, 3> reconstruct(uint32_t x, uint32_t y, float deviceDepth) const;
};

struct Box {
    Vec3 lo = { -1.5f, 0.0f, 1.0f };
    Vec3 hi = { 1.75f, 2.0f, 3.5f };
};

struct Hit {
    float t;      // along the ray direction as given
    Vec3 normal;  // world
    uint32_t surface; // 1 plane, 2 box
};

struct Scene {
    float planeY = 0.0f;
    float planeExtent = 40.0f; // plane is the square |x|, |z| <= extent (beyond it: sky)
    Box box;
    std::optional<Hit> raycast(const Vec3& origin, const Vec3& direction, float tMax = 1e30f) const;
};

struct Images {
    uint32_t width = 0, height = 0;
    std::vector<float> depth;       // device depth, sky = far (1, or 0 when reversed)
    std::vector<uint16_t> normals;  // RGBA16F
    std::vector<uint8_t> surface;   // 0 sky, 1 plane, 2 box
    std::vector<float> viewZ;       // exact analytic view z (0 for sky)
};

Images render(const Scene& scene, const Camera& camera, float roughness = 0.5f);

uint16_t floatToHalf(float v); // signed, round to nearest even
float halfToFloat(uint16_t h);

} // namespace rch::scene
