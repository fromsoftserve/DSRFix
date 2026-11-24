// Suite "selftest-scene".
//   selftest-scene: the analytic plane+box scene is self-consistent and uploads in the DLL's formats bit for bit.
//   (the probe fixture itself is in suite_probes.cpp)
#include "harness.h"
#include "rc_contract.h"
#include "rc_mirror.h"
#include "scene.h"

#include <iostream>
#include <set>

namespace rch {
namespace {

scene::Images uploadScene(Context& ctx, const scene::Scene& s, const scene::Camera& cam, Gpu::Texture& depth,
    Gpu::Texture& normals)
{
    auto img = scene::render(s, cam);
    depth = ctx.gpu->depthTexture(img.width, img.height, img.depth.data());
    normals = ctx.gpu->texture2d(DXGI_FORMAT_R16G16B16A16_FLOAT, img.width, img.height, img.width * 8,
        img.normals.data());
    return img;
}

void runSceneSelftest(Context& ctx)
{
    scene::Scene s;
    scene::Camera cam;
    const auto img = scene::render(s, cam);
    const uint32_t n = img.width * img.height;

    uint32_t plane = 0, box = 0, sky = 0;
    for (auto v : img.surface)
        (v == 1 ? plane : v == 2 ? box : sky)++;
    ctx.check(plane > n / 4 && box > n / 20 && sky > 0,
        "scene covers plane (" + std::to_string(plane) + "), box (" + std::to_string(box) + ") and sky (" +
            std::to_string(sky) + ") pixels");

    // Reconstruction from the stored float depth agrees with the analytic hit (relative to view z).
    uint32_t bad = 0, onSurface = 0;
    for (uint32_t y = 0; y < img.height; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            const size_t i = size_t(y) * img.width + x;
            if (!img.surface[i])
                continue;
            const auto p = cam.reconstruct(x, y, img.depth[i]);
            scene::Vec3 o, d;
            cam.pixelRay(x, y, o, d);
            const float z = img.viewZ[i];
            double err = 0;
            for (int c = 0; c < 3; ++c)
                err = std::max(err, std::abs(p[c] - double(o[c] + z * d[c])));
            bad += !(err <= 2e-3 * z);
            // The surface the pixel claims must actually contain the point.
            if (img.surface[i] == 1)
                onSurface += std::abs(o[1] + z * d[1] - s.planeY) > 1e-3f;
        }
    }
    ctx.checkMany(plane + box, bad, "depth -> world reconstruction matches the analytic hit within 0.2% of view z");
    ctx.checkMany(plane, onSurface, "plane pixels lie on the plane");

    // View-projection rows map the analytic hit to the stored device depth.
    {
        const auto m = cam.viewProjection();
        uint32_t vpBad = 0;
        for (uint32_t i = 0; i < n; i += 7) {
            if (!img.surface[i])
                continue;
            const uint32_t x = i % img.width, y = i / img.width;
            scene::Vec3 o, d;
            cam.pixelRay(x, y, o, d);
            const float z = img.viewZ[i];
            const float w[4] = { o[0] + z * d[0], o[1] + z * d[1], o[2] + z * d[2], 1.0f };
            float clip[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    clip[r] += m[r * 4 + c] * w[c];
            const float u = 0.5f * clip[0] / clip[3] + 0.5f, v = 0.5f - 0.5f * clip[1] / clip[3];
            vpBad += std::abs(clip[2] / clip[3] - img.depth[i]) > 1e-5f ||
                std::abs(u * img.width - (x + 0.5f)) > 1e-2f || std::abs(v * img.height - (y + 0.5f)) > 1e-2f;
        }
        ctx.check(vpBad == 0, "viewProjection() maps hits back to their pixel centre and device depth");
    }

    // Half conversion of normals is exact for axis normals.
    ctx.check(scene::floatToHalf(1.0f) == 0x3c00 && scene::floatToHalf(-1.0f) == 0xbc00 &&
            scene::floatToHalf(0.5f) == 0x3800 && scene::halfToFloat(scene::floatToHalf(0.1f)) == 0.0999755859375f,
        "signed half conversion");

    // GPU: upload in the DLL formats, read back through SRVs.
    std::string error;
    auto shader = ctx.gpu->compileCs("rc_texcopy.hlsl", "CS", {}, shaderDirs(ctx.options), error);
    if (!ctx.check(shader != nullptr, "rc_texcopy.hlsl compiles")) {
        std::cout << error << "\n";
        return;
    }
    Gpu::Texture depth, normals;
    uploadScene(ctx, s, cam, depth, normals);
    if (!ctx.check(depth.srv && normals.srv, "create D32 (R32_TYPELESS + R32_FLOAT SRV) and RGBA16F textures"))
        return;
    auto out = ctx.gpu->rawBuffer(n * 12);
    auto uav = ctx.gpu->rawUav(out.Get());
    const uint32_t cb[4] = { img.width, img.height, 0, 0 };
    auto cbuf = ctx.gpu->constantBuffer(sizeof(cb), cb);
    ctx.gpu->dispatch(shader.Get(), { cbuf.Get() }, { depth.srv.Get(), normals.srv.Get() }, { uav.Get() },
        (img.width + 7) / 8, (img.height + 7) / 8);
    const auto bytes = ctx.gpu->readBuffer(out.Get());
    const auto* w = reinterpret_cast<const uint32_t*>(bytes.data());
    uint32_t depthBad = 0, normalBad = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t want;
        std::memcpy(&want, &img.depth[i], 4);
        depthBad += w[3 * i] != want;
        const uint16_t* h = &img.normals[4 * i];
        normalBad += w[3 * i + 1] != (uint32_t(h[0]) | (uint32_t(h[1]) << 16)) ||
            w[3 * i + 2] != (uint32_t(h[2]) | (uint32_t(h[3]) << 16));
    }
    ctx.checkMany(n, depthBad, "GPU reads the D32 depth bit for bit");
    ctx.checkMany(n, normalBad, "GPU reads the RGBA16F world normals bit for bit");
}


Register selftest({ "selftest-scene", "analytic plane+box scene, DLL depth/normal formats round-trip", true, true,
    runSceneSelftest });

} // namespace
} // namespace rch
