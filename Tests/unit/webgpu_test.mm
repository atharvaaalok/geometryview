// The WebGPU renderer against the Metal one: the golden scenes, rendered by both from the same
// view, must match as the goldens must match Metal. Built only with GEO_WEBGPU, natively on Dawn.
// Set GEOMETRYVIEW_WEBGPU_IMAGES to a folder to keep both images of each scene.
#if defined(GEO_HAS_WEBGPU)
#include "core/look_state.h"
#include "core/offscreen_view.h"
#include "crease_fixture.h"
#include "cut_fixture.h"
#include "drive_fixture.h"
#include "engine.h"
#include "engine/png.h"
#include "extension_fixture.h"
#include "gpu/label_atlas.h"
#include "gpu/overlay_atlas.h"
#include "gpu/renderer.h"
#include "hidden_box_fixture.h"
#include "model/face_state.h"
#include "model/triangles.h"
#include "nav/camera.h"
#include "render/shell.h"
#include "render/style.h"
#include "scene/segment.h"
#include "tangent_fixture.h"
#include "ties_fixture.h"
#include "triangle_fixture.h"
#include "triangles_fixture.h"
#include "webgpu/renderer.h"
#include "webgpu/wgsl.h"

#import <Metal/Metal.h>
#include <cmath>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <format>
#include <functional>
#include <unistd.h>
#include <webgpu/webgpu_cpp.h>

using namespace geo;

#if defined(GEO_TEST_WORKER_PATH)

namespace {

constexpr u32 kWidth = 480;
constexpr u32 kHeight = 300;

struct Dawn {
    wgpu::Instance instance;
    wgpu::Device device;
};

// A Dawn device with the adapter's buffer limits, as the viewer asks for.
Dawn makeDawn() {
    static const auto kTimedWaitAny = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor instanceDescriptor{};
    instanceDescriptor.requiredFeatureCount = 1;
    instanceDescriptor.requiredFeatures = &kTimedWaitAny;
    Dawn dawn;
    dawn.instance = wgpu::CreateInstance(&instanceDescriptor);
    wgpu::RequestAdapterOptions options{};
    options.powerPreference = wgpu::PowerPreference::HighPerformance;
    wgpu::Adapter adapter;
    dawn.instance.WaitAny(
        dawn.instance.RequestAdapter(&options, wgpu::CallbackMode::WaitAnyOnly,
                                     [&](wgpu::RequestAdapterStatus, wgpu::Adapter a,
                                         wgpu::StringView) { adapter = std::move(a); }),
        UINT64_MAX);
    REQUIRE(adapter);
    wgpu::Limits adapterLimits{};
    adapter.GetLimits(&adapterLimits);
    wgpu::Limits limits{};
    limits.maxBufferSize = adapterLimits.maxBufferSize;
    limits.maxStorageBufferBindingSize = adapterLimits.maxStorageBufferBindingSize;
    wgpu::DeviceDescriptor descriptor{};
    descriptor.requiredLimits = &limits;
    descriptor.SetUncapturedErrorCallback(
        [](const wgpu::Device&, wgpu::ErrorType, wgpu::StringView message) {
            FAIL(std::string_view(message.data, message.length));
        });
    dawn.instance.WaitAny(
        adapter.RequestDevice(&descriptor, wgpu::CallbackMode::WaitAnyOnly,
                              [&](wgpu::RequestDeviceStatus, wgpu::Device d, wgpu::StringView) {
                                  dawn.device = std::move(d);
                              }),
        UINT64_MAX);
    REQUIRE(dawn.device);
    return dawn;
}

std::vector<std::shared_ptr<scene::Segment>> openBlob(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    std::string error;
    const bool opened = scene::openCacheFile(fd, segments, error);
    close(fd);
    REQUIRE_MESSAGE(opened, error);
    return segments;
}

std::vector<u8> renderWith(render::Backend& backend, const std::string& blob,
                           const GeoRenderOptions& options) {
    engine::OffscreenView frame;
    std::string error;
    REQUIRE_MESSAGE(engine::prepareOffscreen(backend, openBlob(blob), options, frame, error),
                    error);
    return backend.renderOffscreen(frame.view, nullptr, frame.detail ? &*frame.detail : nullptr);
}

// As the page does: the labels' atlas read the first time there are labels.
void giveLabelAtlas(webgpu::Renderer& web) {
    web.onLabelAtlasNeeded([&web] {
        std::vector<u8> pixels;
        REQUIRE(gpu::decodeLabelAtlas(pixels));
        web.setLabelAtlas(pixels);
    });
}

struct Difference {
    double mean = 0.0;    // mean absolute channel difference
    double changed = 0.0; // share of pixels with a channel more than 12 levels off
};

// Compares colour, or colour and alpha.
Difference compare(const std::vector<u8>& a, const std::vector<u8>& b, usize channels = 3) {
    Difference d;
    const usize pixels = a.size() / 4;
    u64 total = 0, changed = 0;
    for (usize p = 0; p < pixels; ++p) {
        int worst = 0;
        for (usize c = 0; c < channels; ++c) {
            const int delta = std::abs(int(a[p * 4 + c]) - int(b[p * 4 + c]));
            total += u64(delta);
            worst = std::max(worst, delta);
        }
        changed += worst > 12 ? 1 : 0;
    }
    d.mean = double(total) / double(pixels * channels);
    d.changed = double(changed) / double(pixels);
    return d;
}

} // namespace

TEST_CASE("every WGSL module compiles") {
    Dawn dawn = makeDawn();
    const std::string common = webgpu::wgsl::kCommon;
    const std::pair<const char*, const char*> modules[] = {
        {"cull", webgpu::wgsl::kCull},    {"surface", webgpu::wgsl::kSurface},
        {"edges", webgpu::wgsl::kEdges},  {"sheet", webgpu::wgsl::kSheet},
        {"post", webgpu::wgsl::kPost},    {"labels", webgpu::wgsl::kLabels},
        {"detail", webgpu::wgsl::kDetail}};
    for (const auto& [name, source] : modules) {
        CAPTURE(name);
        // Labels and the detail view's copy are modules of their own, with no common source.
        const bool alone = std::string_view(name) == "labels" || std::string_view(name) == "detail";
        const std::string code = (alone ? "" : common) + source;
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = code.c_str();
        wgpu::ShaderModuleDescriptor descriptor{};
        descriptor.nextInChain = &wgsl;
        dawn.device.PushErrorScope(wgpu::ErrorFilter::Validation);
        const wgpu::ShaderModule module = dawn.device.CreateShaderModule(&descriptor);
        std::string messages;
        dawn.instance.WaitAny(
            module.GetCompilationInfo(
                wgpu::CallbackMode::WaitAnyOnly,
                [&](wgpu::CompilationInfoRequestStatus, const wgpu::CompilationInfo* info) {
                    for (usize m = 0; info != nullptr && m < info->messageCount; ++m) {
                        const wgpu::CompilationMessage& message = info->messages[m];
                        if (message.type == wgpu::CompilationMessageType::Error) {
                            messages += std::format(
                                "{}:{}: {}\n", message.lineNum, message.linePos,
                                std::string_view(message.message.data, message.message.length));
                        }
                    }
                }),
            UINT64_MAX);
        dawn.instance.WaitAny(dawn.device.PopErrorScope(wgpu::CallbackMode::WaitAnyOnly,
                                                        [](wgpu::PopErrorScopeStatus,
                                                           wgpu::ErrorType, wgpu::StringView) {}),
                              UINT64_MAX);
        CHECK_MESSAGE(messages.empty(), messages);
    }
}

// Reads fields of the uniforms back through WGSL, so a layout that drifts from C++ shows.
TEST_CASE("the WebGPU renderer draws annotation tones as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveTones();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        // Every style, then cut, where caps keep their part's look.
        for (u32 shot = 0; shot <= render::kStyleCount; ++shot) {
            const bool cut = shot == render::kStyleCount;
            options.look.style = cut ? GeoStyleIllustration : GeoStyle(shot);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.section.enabled[0] = cut;
            options.section.position[0] = 0.45f;
            options.azimuth_degrees = cut ? 62.0 : 35.0;
            const std::string name = std::format("tones-{}", cut ? 99 : shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer draws a focus and sections at any plane as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveFocus();
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        const std::vector<GeoPlane> box = test::driveBoxCut();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        // Glass in every style; then hidden, a face, an oblique cut, and a box of six, the last
        // also in perspective, where which planes the view enters through is the eye's to say.
        for (u32 shot = 0; shot < render::kStyleCount + 5; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            const bool styled = shot < render::kStyleCount;
            options.look.style = styled ? GeoStyle(shot) : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            const u32 extra = shot - render::kStyleCount;
            if (styled || extra < 2) {
                options.annotations = layer.data();
                options.annotations_length = layer.size();
                options.focus = styled || extra == 0 ? "core" : "front";
                options.focus_context = styled || extra == 1 ? GeoFocusGlass : GeoFocusHidden;
            } else {
                const std::vector<GeoPlane>& planes = extra == 2 ? oblique : box;
                options.section_planes = planes.data();
                options.section_plane_count = u32(planes.size());
                options.azimuth_degrees = extra == 2 ? 35.0 : 62.0;
                options.elevation_degrees = extra == 2 ? 25.0 : 30.0;
                options.perspective = extra == 4;
            }
            const std::string name = std::format("focus-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer draws a detail view as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = R"({"schema": "geometryview.annotations/1", "id": "d",
            "title": "D", "items": [{"id": "core", "title": "Core",
              "emphasis": [{"target": {"names": ["drive", "Stator_Core"]}, "tone": "caution"}],
              "view": {"detail": {"at": [19, 7, 20], "size": 3}}}]})";
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        // Large enough for one, a square of 180 points: in illustration, in blueprint, cut, and
        // in perspective; then focused on nothing, with none.
        for (u32 shot = 0; shot < 5; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = 2 * kWidth;
            options.height = 2 * kHeight;
            options.pixels_per_point = 1.0f;
            options.overlay = false;
            options.look.style = shot == 1 ? GeoStyleBlueprint : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.annotations = layer.data();
            options.annotations_length = layer.size();
            options.focus = shot < 4 ? "core" : nullptr;
            options.section.enabled[0] = shot == 2;
            options.section.position[0] = 0.45f;
            options.perspective = shot == 3;
            const std::string name = std::format("detail-{}", shot);
            CAPTURE(name);
            engine::OffscreenView frame;
            REQUIRE_MESSAGE(engine::prepareOffscreen(*metal, openBlob(blob), options, frame, error),
                            error);
            CHECK(frame.detail.has_value() == (shot < 4));
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 options.width, options.height);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image,
                                 options.width, options.height);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

TEST_CASE("the WGSL uniforms are laid out as the C++ ones") {
    Dawn dawn = makeDawn();
    const std::string code = std::string(webgpu::wgsl::kCommon) + R"wgsl(
@group(1) @binding(0) var<storage, read_write> fields: array<f32, 27>;
@compute @workgroup_size(1)
fn readFields() {
    fields[0] = frame.halfWidth;
    fields[1] = f32(frame.hoverHides);
    fields[2] = frame.viewport.y;
    fields[3] = f32(frame.aoSamples);
    fields[4] = frame.lightTravel.z;
    fields[5] = frame.ground;
    fields[6] = frame.shadowVisibility;
    fields[7] = frame.sectionPlanes[5].w;
    fields[8] = f32(frame.excludeShells);
    fields[9] = frame.forward.y;
    fields[10] = frame.viewRotation[2].z;
    fields[11] = f32(style.selection.w);
    fields[12] = style.strips.y;
    fields[13] = style.capInk;
    fields[14] = style.fillLight.z;
    fields[15] = f32(style.shadowOn);
    fields[16] = frame.sampleOffset.y;
    fields[17] = style.metalDiffuse;
    fields[18] = style.fold;
    fields[19] = style.ghostLine;
    fields[20] = style.sheetAlpha;
    fields[21] = style.triangleLine;
    fields[22] = f32(style.toneLooks);
    fields[23] = style.tangent;
    fields[24] = style.tangentInk;
    fields[25] = frame.tieStep;
    fields[26] = frame.steepAt;
}
)wgsl";
    FrameUniforms frame{};
    frame.halfWidth = 1.5f;
    frame.hoverHides = 7;
    frame.viewport = simd_make_float2(10.0f, 20.0f);
    frame.aoSamples = 12;
    frame.lightTravel = simd_make_float3(0.1f, 0.2f, -0.9f);
    frame.ground = -3.25f;
    frame.shadowVisibility = 0.75f;
    frame.sectionPlanes[5] = simd_make_float4(0, 0, 1, 4.5f);
    frame.excludeShells = 1;
    frame.sampleOffset = simd_make_float2(-0.125f, 0.375f);
    frame.forward = simd_make_float3(0.0f, 0.6f, -0.8f);
    frame.viewRotation.columns[2] = simd_make_float3(0.0f, 0.0f, 0.5f);
    frame.tieStep = 0.03125f;
    frame.steepAt = 5.5f;
    StyleUniforms style{};
    style.selection = simd_make_uint4(1, 2, 3, 9);
    style.strips = simd_make_float2(0.3f, 0.4f);
    style.capInk = 0.25f;
    style.fill = simd_make_float3(0.0f, 0.0f, 0.125f);
    style.shadowOn = 1;
    style.metalDiffuse = 0.375f;
    style.fold = 0.625f;
    style.ghostLine = 2.5f;
    style.sheetAlpha = 0.875f;
    style.triangleLine = 1.25f;
    style.toneLooks = 42;
    style.tangent = 1.75f;
    style.tangentInk = 0.4375f;
    const float expected[27] = {1.5f,   7,  20,     12,      -0.9f,    -3.25f, 0.75f,
                                4.5f,   1,  0.6f,   0.5f,    9,        0.4f,   0.25f,
                                0.125f, 1,  0.375f, 0.375f,  0.625f,   2.5f,   0.875f,
                                1.25f,  42, 1.75f,  0.4375f, 0.03125f, 5.5f};

    const wgpu::Device& device = dawn.device;
    const auto makeBuffer = [&](u64 size, wgpu::BufferUsage usage) {
        wgpu::BufferDescriptor d{};
        d.size = size;
        d.usage = usage;
        return device.CreateBuffer(&d);
    };
    using U = wgpu::BufferUsage;
    const wgpu::Buffer frameBuffer = makeBuffer(sizeof(frame), U::Uniform | U::CopyDst);
    const wgpu::Buffer styleBuffer = makeBuffer(sizeof(style), U::Uniform | U::CopyDst);
    const wgpu::Buffer out = makeBuffer(sizeof(expected), U::Storage | U::CopySrc);
    const wgpu::Buffer readback = makeBuffer(sizeof(expected), U::MapRead | U::CopyDst);
    device.GetQueue().WriteBuffer(frameBuffer, 0, &frame, sizeof(frame));
    device.GetQueue().WriteBuffer(styleBuffer, 0, &style, sizeof(style));

    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = code.c_str();
    wgpu::ShaderModuleDescriptor moduleDescriptor{};
    moduleDescriptor.nextInChain = &wgsl;
    wgpu::ComputePipelineDescriptor pipelineDescriptor{};
    pipelineDescriptor.compute.module = device.CreateShaderModule(&moduleDescriptor);
    pipelineDescriptor.compute.entryPoint = "readFields";
    const wgpu::ComputePipeline pipeline = device.CreateComputePipeline(&pipelineDescriptor);
    const auto group = [&](u32 index, std::vector<wgpu::BindGroupEntry> entries) {
        wgpu::BindGroupDescriptor d{};
        d.layout = pipeline.GetBindGroupLayout(index);
        d.entryCount = entries.size();
        d.entries = entries.data();
        return device.CreateBindGroup(&d);
    };
    const auto entry = [](u32 binding, const wgpu::Buffer& buffer) {
        wgpu::BindGroupEntry e{};
        e.binding = binding;
        e.buffer = buffer;
        return e;
    };
    const wgpu::BindGroup scene = group(0, {entry(0, frameBuffer), entry(1, styleBuffer)});
    const wgpu::BindGroup output = group(1, {entry(0, out)});
    const wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
    const wgpu::ComputePassEncoder pass = encoder.BeginComputePass();
    pass.SetPipeline(pipeline);
    pass.SetBindGroup(0, scene);
    pass.SetBindGroup(1, output);
    pass.DispatchWorkgroups(1);
    pass.End();
    encoder.CopyBufferToBuffer(out, 0, readback, 0, sizeof(expected));
    const wgpu::CommandBuffer commands = encoder.Finish();
    device.GetQueue().Submit(1, &commands);
    dawn.instance.WaitAny(readback.MapAsync(wgpu::MapMode::Read, 0, sizeof(expected),
                                            wgpu::CallbackMode::WaitAnyOnly,
                                            [](wgpu::MapAsyncStatus, wgpu::StringView) {}),
                          UINT64_MAX);
    const auto* fields =
        static_cast<const float*>(readback.GetConstMappedRange(0, sizeof(expected)));
    for (usize i = 0; i < std::size(expected); ++i) {
        CAPTURE(i);
        CHECK(fields[i] == doctest::Approx(expected[i]));
    }
    readback.Unmap();
}

TEST_CASE("the WebGPU renderer draws every style as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");

        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        const char* modes[] = {"material", "parts", "mono", "file"};
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            const u32 modeCount = render::styleNamed(render::StyleName(style)).colorModes ? 4 : 1;
            for (u32 mode = 0; mode < modeCount; ++mode) {
                const std::string name = std::format("{}-{}", styles[style], modes[mode]);
                CAPTURE(name);
                GeoRenderOptions options = geo_default_render_options();
                options.width = kWidth;
                options.height = kHeight;
                options.overlay = false;
                options.look.style = GeoStyle(style);
                options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
                options.look.color_mode = GeoColorMode(mode);
                const std::vector<u8> expected = renderWith(*metal, blob, options);
                const std::vector<u8> image = renderWith(*web, blob, options);
                REQUIRE(image.size() == expected.size());
                if (keep != nullptr) {
                    engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                     kWidth, kHeight);
                    engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image,
                                     kWidth, kHeight);
                }
                const Difference d = compare(image, expected);
                CAPTURE(d.mean);
                CAPTURE(d.changed);
                CHECK(d.mean < 1.0);
                CHECK(d.changed < 0.005);
            }
        }
        unlink(blob.c_str());
    }
}

// The gallery's pictures: small, with light lines, on a clear sheet, in colour and alpha.
TEST_CASE("the WebGPU renderer draws small pictures on a clear sheet as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            CAPTURE(style);
            GeoRenderOptions options = geo_default_render_options();
            options.width = 256;
            options.height = 256;
            options.overlay = false;
            options.elevation_degrees = 30.0;
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.look.color_mode = GeoColorParts;
            options.line_scale = 0.4f;
            options.first_color = 1;
            options.transparent = true;
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            CHECK(expected[3] == 0); // a clear corner
            const Difference d = compare(image, expected, 4);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// The browser cannot wait for the GPU, so pictures come back through a callback; natively the
// callback runs when events are processed.
TEST_CASE("an offscreen picture handed back later is the one drawn at once") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        GeoRenderOptions options = geo_default_render_options();
        options.width = 256;
        options.height = 256;
        options.overlay = false;
        options.line_scale = 0.5f;
        options.transparent = true;
        const std::vector<u8> expected = renderWith(*web, blob, options);

        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*web, openBlob(blob), options, frame, error),
                        error);
        std::optional<std::vector<u8>> later;
        web->renderOffscreenAsync(frame.view, nullptr,
                                  [&](std::vector<u8> pixels) { later = std::move(pixels); });
        CHECK_FALSE(later.has_value()); // not before the GPU has drawn it
        for (int i = 0; i < 10000 && !later; ++i) {
            dawn.instance.ProcessEvents();
            usleep(100);
        }
        REQUIRE(later.has_value());
        REQUIRE(later->size() == expected.size());
        const Difference d = compare(*later, expected, 4);
        CHECK(d.mean < 0.01);

        // A renderer gone before its picture arrives never calls back.
        bool called = false;
        web->renderOffscreenAsync(frame.view, nullptr, [&](std::vector<u8>) { called = true; });
        web.reset();
        for (int i = 0; i < 200; ++i) {
            dawn.instance.ProcessEvents();
            usleep(100);
        }
        CHECK_FALSE(called);
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer keeps hidden edges hidden, as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importHiddenBox(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const GeoRenderOptions options = test::hiddenBoxView();
        const std::vector<u8> expected = renderWith(*metal, blob, options);
        const std::vector<u8> image = renderWith(*web, blob, options);
        REQUIRE(image.size() == expected.size());
        test::checkNothingShowsThrough(test::grayOf(image), options.width, options.height);
        const Difference d = compare(image, expected);
        CAPTURE(d.mean);
        CAPTURE(d.changed);
        CHECK(d.mean < 1.0);
        CHECK(d.changed < 0.005);
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer inks every crease of a grooved block wherever it shows") {
    @autoreleasepool {
        const std::string blob = test::importGrooveBlock(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        // What hides a crease, read from Metal's picks of the same views: WebGPU's come back
        // frames late.
        const test::CreaseSweep sweep = test::sweepCreases(*web, blob, metal.get());
        unlink(blob.c_str());
        CAPTURE(sweep.views);
        CAPTURE(sweep.worstView);
        CHECK(sweep.views > 300);
        CHECK(sweep.short_ == 0);
    }
}

// Tangent edges in every style, as Metal draws them, and measured as tangent_test.mm measures
// Metal's: drawn all along, lighter than creases, and at a crease's weight around a hidden face.
TEST_CASE("the WebGPU renderer draws tangent edges as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importTangentBlock(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");

        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            const std::string name = std::format("tangents-{}", styles[style]);
            CAPTURE(name);
            GeoRenderOptions options = test::TangentView::options(GeoStyle(style));
            options.width = kWidth;
            options.height = kHeight;
            options.azimuth_degrees = 30.0;
            options.elevation_degrees = 30.0;
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }

        // The fillet to hide, from Metal's picks: WebGPU's come back frames late.
        test::TangentView picked(*metal, blob, GeoStyleTechnical);
        model::FaceState metalState;
        metalState.resize(picked.frame.scene.faceCounts());
        metal->syncState(metalState);
        metal->renderOffscreen(picked.frame.view, nullptr);
        const auto [fx, fy] = picked.pixelOf(test::frontFillet());
        const auto hit = metal->readPixel(fx, fy, picked.frame.view.depth);
        REQUIRE(hit.has_value());
        const auto fillet = picked.frame.scene.resolve(hit->id);
        REQUIRE(fillet.has_value());

        test::TangentView view(*web, blob, GeoStyleTechnical);
        unlink(blob.c_str());
        model::FaceState state;
        state.resize(view.frame.scene.faceCounts());
        web->syncState(state);
        const std::vector<u8> plain = web->renderOffscreen(view.frame.view, nullptr);
        for (const auto* line : {&test::kTopTangent, &test::kFrontTangent}) {
            CHECK(view.darker(plain, (*line)[0], (*line)[1], 200) > 0.9);
            CHECK(view.darker(plain, (*line)[0], (*line)[1], 40) < 0.1);
        }
        state.set({fillet->globalOccurrence, fillet->face}, kStateHidden, true);
        web->syncState(state);
        const std::vector<u8> opened = web->renderOffscreen(view.frame.view, nullptr);
        for (const auto* line : {&test::kTopTangent, &test::kFrontTangent}) {
            CHECK(view.darker(opened, (*line)[0], (*line)[1], 40) > 0.9);
        }
    }
}

TEST_CASE("the WebGPU renderer inks each triangle's sides while shown, only where they show") {
    @autoreleasepool {
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        const test::LineCheck check = test::checkTriangleLines(*web);
        CAPTURE(check.worst);
        CAPTURE(check.sides);
        CAPTURE(check.away);
        MESSAGE("a dense mesh's tint: ", check.tint);
        CHECK(check.sides == 40);
        CHECK(check.faint == 0);
        CHECK(check.drawnWhenOff == 0);
        CHECK(check.away > 10000);
        CHECK(check.changed == 0);
        CHECK(check.tint > 0.03);
        CHECK(check.tint < 0.3);
    }
}

TEST_CASE("the WebGPU renderer keeps a thin wall's inside hidden, as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importThinTube(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const GeoRenderOptions options = test::thinTubeView();
        const std::vector<u8> expected = renderWith(*metal, blob, options);
        const std::vector<u8> image = renderWith(*web, blob, options);
        REQUIRE(image.size() == expected.size());
        test::checkWallHidesItsInside(test::grayOf(image), options.width, options.height);
        const Difference d = compare(image, expected);
        CAPTURE(d.mean);
        CAPTURE(d.changed);
        CHECK(d.mean < 1.0);
        CHECK(d.changed < 0.005);
        unlink(blob.c_str());
    }
}

// What a scenario changes after the shared setup, on whichever renderer draws it.
using Scenario = std::function<void(engine::OffscreenView&, render::Backend&)>;

std::vector<u8> renderScenario(render::Backend& backend, const std::string& blob,
                               const GeoRenderOptions& options, const Scenario& change) {
    engine::OffscreenView frame;
    std::string error;
    REQUIRE_MESSAGE(engine::prepareOffscreen(backend, openBlob(blob), options, frame, error),
                    error);
    change(frame, backend);
    return backend.renderOffscreen(frame.view, nullptr);
}

// The states the viewer shows, each drawn by both renderers: sections and their caps, ghosts,
// hiding, selection and hover, the hide tool, see-through and perspective.
TEST_CASE("the WebGPU renderer draws states as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");

        const auto whole = [](u32 occurrence) {
            return model::Target{occurrence, model::Target::kWholeOccurrence};
        };
        const auto withState = [](std::function<void(model::FaceState&)> edit) {
            return [edit](engine::OffscreenView& frame, render::Backend& backend) {
                model::FaceState state;
                state.resize(frame.scene.faceCounts());
                edit(state);
                backend.syncState(state);
            };
        };
        const auto hover = [](engine::OffscreenView& frame, u32 occurrence) {
            const u32 first = frame.scene.document(0).idBase(occurrence) + 1;
            frame.view.uniforms.hoverFirst = first;
            frame.view.uniforms.hoverEnd = first + 6;
        };
        struct Case {
            const char* name;
            GeoStyle style;
            bool perspective = false;
            std::array<bool, 3> section{};
            Scenario change = [](engine::OffscreenView&, render::Backend&) {};
            bool mustChange = false; // its picture differs from the plain one, or it tests nothing
        };
        const std::vector<Case> cases = {
            {"section-x", GeoStyleIllustration, false, {true, false, false}},
            {"section-xz-metal", GeoStyleMetal, false, {true, false, true}},
            {"ghosts", GeoStyleIllustration, false, {}, withState([&](model::FaceState& state) {
                 state.set(whole(1), kStateGhost, true);
                 state.set({2, 0}, kStateGhost, true);
             })},
            {"hidden-selected-hovered",
             GeoStyleIllustration,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 withState([&](model::FaceState& state) {
                     state.set(whole(3), kStateHidden, true);
                     state.set(whole(4), kStateSelected, true);
                     state.set({2, 1}, kStateSelected, true);
                 })(frame, backend);
                 hover(frame, 5);
             }},
            {"hide-tool",
             GeoStyleClay,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend&) {
                 hover(frame, 1);
                 frame.view.uniforms.hoverHides = 1;
             }},
            {"see-through",
             GeoStyleIllustration,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 engine::LookState looks;
                 looks.set(engine::lookSettings(geo_default_look()));
                 std::vector<u8> shells(frame.scene.occurrenceCount(), 0);
                 shells[0] = 1;
                 looks.setShells(shells);
                 looks.apply(backend, frame.scene);
                 frame.view.uniforms.seeThrough = 0.6f;
             }},
            {"perspective-metal", GeoStyleMetal, true},
            // A part opened by a hidden face draws both sides: its inside shows through the gap.
            {"hidden-face",
             GeoStyleIllustration,
             false,
             {},
             withState([&](model::FaceState& state) { state.set({2, 1}, kStateHidden, true); }),
             true},
            {"hidden-face-section-x",
             GeoStyleIllustration,
             false,
             {true, false, false},
             withState([&](model::FaceState& state) { state.set({2, 1}, kStateHidden, true); }),
             true},
            // Every part opened: the CPU sizes the open lists for them as the cull pass fills them.
            {"every-part-opened",
             GeoStyleIllustration,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 const auto faces = frame.scene.faceCounts();
                 withState([&](model::FaceState& state) {
                     for (u32 o = 0; o < frame.scene.occurrenceCount(); ++o) {
                         state.set({o, faces[o] > 1 ? 1u : 0u}, kStateHidden, true);
                     }
                 })(frame, backend);
             },
             true},
            // Studio draws no creases, but highlights the selected and the hovered.
            {"studio-selected-hovered",
             GeoStyleStudio,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 withState([&](model::FaceState& state) {
                     state.set(whole(4), kStateSelected, true);
                     state.set({2, 1}, kStateSelected, true);
                 })(frame, backend);
                 hover(frame, 5);
             }},
            {"studio-ghost-lines",
             GeoStyleStudio,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 engine::LookState looks;
                 GeoLook look = geo_default_look();
                 look.style = GeoStyleStudio;
                 look.ghost_style = GeoGhostLines;
                 looks.set(engine::lookSettings(look));
                 looks.apply(backend, frame.scene);
                 withState([&](model::FaceState& state) {
                     state.set(whole(1), kStateGhost, true);
                     state.set({2, 0}, kStateGhost, true);
                 })(frame, backend);
             }},
            // Ghosts as lines only: a part ghosted whole has no skin and dims nothing behind it,
            // and a face ghosted alone keeps its skin.
            {"ghost-face-lines",
             GeoStyleIllustration,
             false,
             {},
             [&](engine::OffscreenView& frame, render::Backend& backend) {
                 engine::LookState looks;
                 GeoLook look = geo_default_look();
                 look.ghost_style = GeoGhostLines;
                 looks.set(engine::lookSettings(look));
                 looks.apply(backend, frame.scene);
                 withState([&](model::FaceState& state) {
                     state.set(whole(1), kStateGhost, true);
                     state.set({2, 1}, kStateGhost, true);
                 })(frame, backend);
             },
             true},
        };
        for (const Case& c : cases) {
            const std::string caseName = c.name;
            CAPTURE(caseName);
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.perspective = c.perspective;
            options.look.style = c.style;
            options.look.cast_shadow = geo_style_casts_shadow(c.style);
            for (int axis = 0; axis < 3; ++axis) {
                options.section.enabled[axis] = c.section[axis];
                options.section.position[axis] = 0.4f;
            }
            const std::vector<u8> expected = renderScenario(*metal, blob, options, c.change);
            const std::vector<u8> image = renderScenario(*web, blob, options, c.change);
            REQUIRE(image.size() == expected.size());
            if (c.mustChange) {
                const std::vector<u8> plain = renderScenario(
                    *metal, blob, options, [](engine::OffscreenView&, render::Backend&) {});
                CHECK(compare(expected, plain).changed > 0.001);
            }
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, c.name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, c.name).c_str(), image,
                                 kWidth, kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Where bodies' faces lie in one plane, the two renderers agree on whose shows, pixel by pixel
// (render/ties.h): held to far fewer than a seam across the shared area would change.
TEST_CASE(
    "the WebGPU renderer shows one body where faces of several lie in one plane, as Metal does") {
    @autoreleasepool {
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const std::vector<test::TiedBox> boxes = test::tiedBoards();
        const nav::Viewport viewport{double(kWidth), double(kHeight)};
        for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
            const scene::Scene scene = test::tiedScene(boxes, frame);
            const Aabb bounds = scene.bounds().value();
            model::FaceState state;
            state.resize(scene.faceCounts());
            for (render::Backend* backend : {static_cast<render::Backend*>(metal.get()),
                                             static_cast<render::Backend*>(web.get())}) {
                backend->syncScene(scene);
                backend->syncState(state);
                backend->resize(kWidth, kHeight);
                test::drawInkOnly(*backend, u32(boxes.size()));
            }
            test::TiedCount count;
            for (const nav::Camera& camera : test::tiedViews(bounds, frame, viewport, 36)) {
                const render::ViewState view = render::makeView(camera, viewport, bounds);
                const std::vector<u8> expected = metal->renderOffscreen(view);
                const std::vector<u8> image = web->renderOffscreen(view);
                CHECK(compare(image, expected).changed < 0.002);
                test::countTied(count, boxes, frame, camera, viewport, 1,
                                [&](int x, int y, const test::TiedHit&) {
                                    return !test::isInk(image, kWidth, x, y);
                                });
            }
            CHECK(count.tied > 200000);
            CHECK(count.wrong == 0);
        }
    }
}

// A cut through a part that another reaches into from behind: the cut face is the part's own in
// both renderers, found by each part's count of the surfaces behind the cut, which WebGPU keeps in
// a pass of its own where Metal keeps it in tile memory.
TEST_CASE("the WebGPU renderer cuts parts that reach into each other as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importBoxes(test::reachingBoxes(), GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        for (const GeoStyle style : {GeoStyleIllustration, GeoStyleMetal}) {
            CAPTURE(int(style));
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.azimuth_degrees = 210.0;
            options.elevation_degrees = 55.0;
            options.look.style = style;
            options.look.cast_shadow = false;
            options.section.enabled[2] = true;
            options.section.position[2] = 0.5f;
            const auto nothing = [](engine::OffscreenView&, render::Backend&) {};
            const std::vector<u8> expected = renderScenario(*metal, blob, options, nothing);
            const std::vector<u8> image = renderScenario(*web, blob, options, nothing);
            REQUIRE(image.size() == expected.size());
            if (const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES")) {
                const int n = int(style);
                engine::writePng(std::format("{}/reaching-{}-metal.png", keep, n).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/reaching-{}-webgpu.png", keep, n).c_str(), image,
                                 kWidth, kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Cuts through bodies that hold the same points: in each scene, at each pixel a body holds, the two
// renderers show the same one, which ties_gpu_test.mm checks is the right one, and no line of
// another shows through it. The scenes take from one to all of the targets WebGPU counts the
// surfaces behind a cut in.
TEST_CASE("the WebGPU renderer cuts parts that overlap as Metal does") {
    @autoreleasepool {
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const nav::Viewport viewport{double(kWidth), double(kHeight)};
        for (const test::TiedCut& cut : test::tiedCuts()) {
            for (const test::TiedFrame& frame : {test::TiedFrame{}, test::turnedFrame()}) {
                CAPTURE(std::string(cut.name));
                CAPTURE(frame.origin.x);
                const scene::Scene scene = test::tiedScene(cut, frame);
                const Aabb bounds = scene.bounds().value();
                model::FaceState state;
                state.resize(scene.faceCounts());
                for (render::Backend* backend : {static_cast<render::Backend*>(metal.get()),
                                                 static_cast<render::Backend*>(web.get())}) {
                    backend->syncScene(scene);
                    backend->syncState(state);
                    backend->resize(kWidth, kHeight);
                    test::drawInColours(*backend, u32(cut.boxes.size()));
                }
                test::TiedCount count, inked;
                std::mt19937 random(11);
                for (const nav::Camera& camera : test::tiedViews(bounds, frame, viewport, 16)) {
                    const std::vector<test::TiedPlane> planes =
                        test::tiedPlanes(cut, frame, camera, random);
                    render::Section section;
                    for (const test::TiedPlane& plane : planes) {
                        REQUIRE(section.addPlane(plane.point, plane.normal));
                    }
                    render::ViewState view = render::makeView(camera, viewport, bounds);
                    render::applySection(section, bounds, view.uniforms);
                    const std::vector<u8> expected = metal->renderOffscreen(view);
                    const std::vector<u8> image = web->renderOffscreen(view);
                    test::countCut(count, cut, frame, planes, camera, viewport, 2,
                                   [&](int x, int y, int, Vec3) {
                                       return test::sameColour(image, expected, kWidth, x, y);
                                   });
                    test::drawInkOnly(*web, u32(cut.boxes.size()));
                    const std::vector<u8> lines = web->renderOffscreen(view);
                    test::drawInColours(*web, u32(cut.boxes.size()));
                    test::countCut(inked, cut, frame, planes, camera, viewport, 1,
                                   [&](int x, int y, int, Vec3) {
                                       return !test::isInk(lines, kWidth, x, y, 160);
                                   });
                }
                CAPTURE(count.shown);
                CHECK(count.tied > 5000);
                CHECK(count.wrong == 0);
                CHECK(inked.tied > 5000);
                CHECK(inked.wrong == 0);
            }
        }
    }
}

// A smooth edge beside a hidden or ghosted face is inked in both renderers: each face of a box
// whose top is two faces meeting smoothly hidden alone, ghosted alone, and hidden in a part ghosted
// whole as dashed lines.
TEST_CASE("the WebGPU renderer inks the rim of a hidden or ghosted face as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importBoxes(test::splitTopBox(), GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.azimuth_degrees = 20.0;
        options.elevation_degrees = 50.0;
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        struct Way {
            const char* name;
            u8 flag;
            bool inGhostLines; // the part ghosted whole, its ghost drawn as dashed lines
        };
        for (const Way way : {Way{"hidden", kStateHidden, false}, Way{"ghost", kStateGhost, false},
                              Way{"hidden-in-ghost-lines", kStateHidden, true}}) {
            for (u32 face = 0; face < 7; ++face) {
                const std::string wayName = way.name;
                CAPTURE(wayName);
                CAPTURE(face);
                const auto change = [&](engine::OffscreenView& frame, render::Backend& backend) {
                    model::FaceState state;
                    state.resize(frame.scene.faceCounts());
                    REQUIRE(frame.scene.faceCounts()[0] == 7);
                    if (way.inGhostLines) {
                        engine::LookState looks;
                        GeoLook look = options.look;
                        look.ghost_style = GeoGhostLines;
                        looks.set(engine::lookSettings(look));
                        looks.apply(backend, frame.scene);
                        state.set({0, model::Target::kWholeOccurrence}, kStateGhost, true);
                    }
                    state.set({0, face}, way.flag, true);
                    backend.syncState(state);
                };
                const std::vector<u8> expected = renderScenario(*metal, blob, options, change);
                const std::vector<u8> image = renderScenario(*web, blob, options, change);
                REQUIRE(image.size() == expected.size());
                if (const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES")) {
                    engine::writePng(
                        std::format("{}/rim-{}-{}-metal.png", keep, way.name, face).c_str(),
                        expected, kWidth, kHeight);
                    engine::writePng(
                        std::format("{}/rim-{}-{}-webgpu.png", keep, way.name, face).c_str(), image,
                        kWidth, kHeight);
                }
                // The two agree to the pixel here, and a rim is about 0.25% of the picture.
                const Difference d = compare(image, expected);
                CAPTURE(d.mean);
                CAPTURE(d.changed);
                CHECK(d.mean < 0.05);
                CHECK(d.changed < 0.0005);
            }
        }
        unlink(blob.c_str());
    }
}

// An opened part resting on another: its inside gives way to the face it lies on in both
// renderers. Each face of the small box hidden in turn, so its bottom is seen from inside on the
// wide box's top, and from below through the wide box's own hidden bottom.
TEST_CASE("the WebGPU renderer draws an opened part's inside behind a face it touches") {
    @autoreleasepool {
        const std::string blob = test::importBoxes(test::restingBoxes(), GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        for (const bool perspective : {false, true}) {
            for (u32 face = 0; face < 6; ++face) {
                CAPTURE(perspective);
                CAPTURE(face);
                GeoRenderOptions options = geo_default_render_options();
                options.width = kWidth;
                options.height = kHeight;
                options.overlay = false;
                options.perspective = perspective;
                options.azimuth_degrees = 30.0;
                options.elevation_degrees = 50.0;
                options.look.cast_shadow = false;
                const auto change = [&](engine::OffscreenView& frame, render::Backend& backend) {
                    model::FaceState state;
                    state.resize(frame.scene.faceCounts());
                    REQUIRE(frame.scene.faceCounts()[1] == 6);
                    state.set({1, face}, kStateHidden, true);
                    backend.syncState(state);
                };
                const std::vector<u8> expected = renderScenario(*metal, blob, options, change);
                const std::vector<u8> image = renderScenario(*web, blob, options, change);
                REQUIRE(image.size() == expected.size());
                if (const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES")) {
                    const std::string name = std::format("resting-{}-{}", int(perspective), face);
                    engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                     kWidth, kHeight);
                    engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image,
                                     kWidth, kHeight);
                }
                const Difference d = compare(image, expected);
                CAPTURE(d.mean);
                CAPTURE(d.changed);
                CHECK(d.mean < 0.05);
                CHECK(d.changed < 0.0005);
            }
        }
        unlink(blob.c_str());
    }
}

// Picking reads ids and depths back a few frames late, but what it reads must be what Metal
// reads at once: the same face and nearly the same depth, across the view and the cube's grid.
// Marks, seen and hidden, in every style; then focused, cut, and in perspective, where lines are
// cut at the near plane.
TEST_CASE("the WebGPU renderer draws marks as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveShapes();
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (u32 shot = 0; shot < render::kStyleCount + 3; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.annotations = layer.data();
            options.annotations_length = layer.size();
            const bool styled = shot < render::kStyleCount;
            options.look.style = styled ? GeoStyle(shot) : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            const u32 extra = shot - render::kStyleCount;
            if (!styled && extra == 0) {
                options.focus = "ring";
                options.focus_context = GeoFocusGlass;
            } else if (!styled && extra == 1) {
                options.section_planes = oblique.data();
                options.section_plane_count = u32(oblique.size());
            } else if (!styled) {
                options.perspective = true;
                options.azimuth_degrees = 62.0;
                options.elevation_degrees = 30.0;
            }
            const std::string name = std::format("marks-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Extensions' drawings over the drive (ADR 0023, "Drawing"): lines in their own colours, widths,
// patterns, opacity and hidden looks, lifted; dots of each shape and a cross; fixed text and the
// label service's; and a frame, a dot and text on the view, over the outlines. Light, technical and
// dark, with the kit's layer under them, cut, and in perspective.

TEST_CASE("the WebGPU renderer draws extensions' drawings as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveShapes();
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        const std::string drawings = test::driveDrawings();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (u32 shot = 0; shot < 6; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.look.style = shot == 1   ? GeoStyleTechnical
                                 : shot == 2 ? GeoStyleBlueprint
                                             : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.drawings = drawings.data();
            options.drawings_length = drawings.size();
            options.pack_meshes = test::packMeshesHere;
            if (shot == 3) {
                options.annotations = layer.data();
                options.annotations_length = layer.size();
            } else if (shot == 4) {
                options.section_planes = oblique.data();
                options.section_plane_count = u32(oblique.size());
            } else if (shot == 5) {
                options.perspective = true;
                options.azimuth_degrees = 62.0;
                options.elevation_degrees = 30.0;
            }
            const std::string name = std::format("drawings-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Dimensions and arrows drawn over the drive, beside parts in the style's quiet look (protocol
// 2.3): a value on the far side, short spans with their arrows outside, a side given in the model,
// and arrows on lines. Technical, light, and from behind, where the side still holds.
TEST_CASE("the WebGPU renderer draws dimensions and arrows as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string drawings = test::driveDrawnDimensions();
        const std::string appearances = test::driveQuiet();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (u32 shot = 0; shot < 3; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.look.style = shot == 0 ? GeoStyleTechnical : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.drawings = drawings.data();
            options.drawings_length = drawings.size();
            options.appearances = appearances.data();
            options.appearances_length = appearances.size();
            if (shot == 2) {
                options.azimuth_degrees = 215.0;
            }
            const std::string name = std::format("dimensions-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        // A short dimension on the housing's front, which comes toward the eye: drawn hidden where
        // the model hides it, its arrows outside and the line past them are seen, as on Metal.
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        const auto red = [&](const char* hidden) {
            const std::string drawn = std::format(
                R"([{{"id": "short", "items": [{{"kind": "dimension", "from": [30, 0, 3],
                    "to": [32, 0, 3], "colour": "#ff0000", "hidden": "{}"}}]}}])",
                hidden);
            options.drawings = drawn.data();
            options.drawings_length = drawn.size();
            const std::vector<u8> pixels = renderWith(*web, blob, options);
            usize count = 0;
            for (usize p = 0; p + 3 < pixels.size(); p += 4) { // BGRA
                count += pixels[p + 2] > 180 && pixels[p + 1] < 90 && pixels[p] < 90 ? 1 : 0;
            }
            return count;
        };
        const usize over = red("over");
        const usize seen = red("hide");
        CAPTURE(over);
        CAPTURE(seen);
        REQUIRE(over > 100);
        CHECK(double(seen) > 0.95 * double(over));
        unlink(blob.c_str());
    }
}

// Extensions' appearances over the drive (ADR 0023): parts in colours of their own, in every style,
// fainter, lit in the style's colour or their own, hidden and toned, and a face toned and lit, in
// five styles, cut and in perspective.
TEST_CASE("the WebGPU renderer shows extensions' appearances as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        const std::string appearances = test::driveAppearances();
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (u32 shot = 0; shot < 6; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.look.style = shot == 1   ? GeoStyleTechnical
                                 : shot == 2 ? GeoStyleBlueprint
                                 : shot == 3 ? GeoStyleMetal
                                             : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.appearances = appearances.data();
            options.appearances_length = appearances.size();
            if (shot == 4) {
                options.section_planes = oblique.data();
                options.section_plane_count = u32(oblique.size());
            } else if (shot == 5) {
                options.perspective = true;
                options.azimuth_degrees = 62.0;
                options.elevation_degrees = 30.0;
            }
            const std::string name = std::format("appearances-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Fields on drawn meshes keyed by legends, and the example styles as data over their bases: what
// golden_test.mm approves on Metal, drawn the same by Dawn.
TEST_CASE("the WebGPU renderer draws fields, legends and extensions' styles as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string fields = test::driveFields();
        const std::string night = test::exampleStyle("night-studio"),
                          sepia = test::exampleStyle("sepia-print");
        REQUIRE((!night.empty() && !sepia.empty()));
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (u32 shot = 0; shot < 5; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.look.style = shot == 1                ? GeoStyleBlueprint
                                 : shot == 2 || shot == 3 ? GeoStyleStudio
                                                          : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            if (shot < 3) {
                options.drawings = fields.data();
                options.drawings_length = fields.size();
                options.pack_meshes = test::packMeshesHere;
            } else {
                const std::string& style = shot == 3 ? night : sepia;
                options.style_data = style.data();
                options.style_data_length = style.size();
            }
            const std::string name = std::format("extension-looks-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Dimensions' values, and pins with their labels, leaders and a count, over the drive, at two
// pixels a point, in a light style and a dark one: where Metal's labels change the picture, Dawn's
// draw the same.
TEST_CASE("the WebGPU renderer draws labels as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        giveLabelAtlas(*web);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        const std::string dimensions = test::driveDimensions(), pins = test::drivePins();
        const std::pair<const std::string*, GeoStyle> cases[] = {
            {&dimensions, GeoStyleIllustration},
            {&dimensions, GeoStyleBlueprint},
            {&pins, GeoStyleIllustration},
            {&pins, GeoStyleBlueprint}};
        for (usize which = 0; which < std::size(cases); ++which) {
            const std::string& layer = *cases[which].first;
            const GeoStyle style = cases[which].second;
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.pixels_per_point = 2.0f;
            options.look.style = style;
            options.look.cast_shadow = false;
            options.annotations = layer.data();
            options.annotations_length = layer.size();
            CAPTURE(which);
            CAPTURE(int(style));
            // Each picture with its labels, and again without them, for where they are.
            const auto both = [&](render::Backend& backend) {
                engine::OffscreenView frame;
                std::string why;
                REQUIRE_MESSAGE(
                    engine::prepareOffscreen(backend, openBlob(blob), options, frame, why), why);
                std::vector<u8> with = backend.renderOffscreen(frame.view, nullptr);
                backend.syncLabels({});
                return std::pair{std::move(with), backend.renderOffscreen(frame.view, nullptr)};
            };
            const auto [expected, expectedBare] = both(*metal);
            const auto [image, imageBare] = both(*web);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(
                    std::format("{}/labels-{}-{}-metal.png", keep, which, int(style)).c_str(),
                    expected, kWidth, kHeight);
                engine::writePng(
                    std::format("{}/labels-{}-{}-webgpu.png", keep, which, int(style)).c_str(),
                    image, kWidth, kHeight);
            }
            usize labelled = 0, off = 0;
            u64 total = 0;
            for (usize p = 0; p < expected.size(); p += 4) {
                int drawn = 0, delta = 0;
                for (usize c = 0; c < 3; ++c) {
                    drawn =
                        std::max(drawn, std::abs(int(expected[p + c]) - int(expectedBare[p + c])));
                    delta = std::max(delta, std::abs(int(image[p + c]) - int(expected[p + c])));
                }
                if (drawn > 24) {
                    ++labelled;
                    total += u64(delta);
                    off += delta > 24 ? 1 : 0;
                }
            }
            CAPTURE(labelled);
            CAPTURE(off);
            CHECK(labelled > 1000); // the labels drew
            CHECK(double(total) / double(labelled) < 4.0);
            CHECK(double(off) / double(labelled) < 0.01);
            // And Dawn's own labels drew where Metal's did.
            usize dawnDrew = 0;
            for (usize p = 0; p < image.size(); p += 4) {
                dawnDrew += std::abs(int(image[p + 2]) - int(imageBare[p + 2])) > 24 ? 1 : 0;
            }
            CHECK(dawnDrew > labelled / 2);
        }
        unlink(blob.c_str());
    }
}

// Annotation meshes, packed in this process: drawn as parts in three styles, in a focus's glass,
// and cut through the ball, capped.
TEST_CASE("the WebGPU renderer draws annotation meshes as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveMeshes();
        const GeoPlane cut{{0.0, 5.0, 0.0}, {0.0, -1.0, 0.0}};
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        const GeoStyle styles[] = {GeoStyleIllustration, GeoStyleTechnical, GeoStyleStudio};
        for (u32 shot = 0; shot < 5; ++shot) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.color_mode = GeoColorParts;
            options.annotations = layer.data();
            options.annotations_length = layer.size();
            options.pack_meshes = test::packMeshesHere;
            options.look.style = shot < 3 ? styles[shot] : GeoStyleIllustration;
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            if (shot == 3) {
                options.focus = "block";
                options.focus_context = GeoFocusGlass;
            } else if (shot == 4) {
                options.section_planes = &cut;
                options.section_plane_count = 1;
            }
            const std::string name = std::format("meshes-{}", shot);
            CAPTURE(name);
            const std::vector<u8> expected = renderWith(*metal, blob, options);
            const std::vector<u8> image = renderWith(*web, blob, options);
            REQUIRE(image.size() == expected.size());
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), expected,
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), image, kWidth,
                                 kHeight);
            }
            const Difference d = compare(image, expected);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer picks as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        engine::OffscreenView metalFrame, webFrame;
        REQUIRE(engine::prepareOffscreen(*metal, openBlob(blob), options, metalFrame, error));
        REQUIRE(engine::prepareOffscreen(*web, openBlob(blob), options, webFrame, error));
        metal->renderOffscreen(metalFrame.view, nullptr);

        wgpu::TextureDescriptor descriptor{};
        descriptor.size = {kWidth, kHeight, 1};
        descriptor.format = wgpu::TextureFormat::BGRA8Unorm;
        descriptor.usage = wgpu::TextureUsage::RenderAttachment;
        const wgpu::Texture target = dawn.device.CreateTexture(&descriptor);
        const render::DepthDecoder& decoder = webFrame.view.depth;
        // Four samples, so the ids left are sample 0's, as Metal's are.
        web->setSamples(4);
        u32 hits = 0, checked = 0;
        for (int y = 30; y < int(kHeight); y += 60) {
            for (int x = 30; x < int(kWidth); x += 60) {
                CAPTURE(x);
                CAPTURE(y);
                // Asking moves the probe here; a few frames later it has come back.
                web->readPixel(x, y, decoder);
                for (int frame = 0; frame < 4; ++frame) {
                    web->render(target, webFrame.view);
                    dawn.instance.WaitAny(dawn.device.GetQueue().OnSubmittedWorkDone(
                                              wgpu::CallbackMode::WaitAnyOnly,
                                              [](wgpu::QueueWorkDoneStatus, wgpu::StringView) {}),
                                          UINT64_MAX);
                }
                web->render(target, webFrame.view); // processes the last readback's arrival
                const std::optional<render::PixelHit> expected =
                    metal->readPixel(x, y, metalFrame.view.depth);
                const std::optional<render::PixelHit> got = web->readPixel(x, y, decoder);
                ++checked;
                REQUIRE(got.has_value() == expected.has_value());
                if (got) {
                    ++hits;
                    CHECK(got->id == expected->id);
                    CHECK(got->viewDepth == doctest::Approx(expected->viewDepth).epsilon(1e-3));
                }
            }
        }
        CHECK(hits > checked / 4);
        unlink(blob.c_str());
    }
}

// An extension's fade is no ghost: the pointer finds the faded part where it found it before, on
// both renderers, so a hover answer that fades the part under the pointer leaves it there.
TEST_CASE("the WebGPU renderer picks a part faded by an opacity of its own, as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        engine::OffscreenView plainFrame;
        REQUIRE(engine::prepareOffscreen(*metal, openBlob(blob), options, plainFrame, error));
        const std::vector<u8> plainImage = metal->renderOffscreen(plainFrame.view, nullptr);
        std::vector<std::pair<int, int>> points;
        std::vector<std::optional<u32>> plain;
        for (int y = 30; y < int(kHeight); y += 60) {
            for (int x = 30; x < int(kWidth); x += 60) {
                points.emplace_back(x, y);
                const auto hit = metal->readPixel(x, y, plainFrame.view.depth);
                plain.push_back(hit ? std::optional<u32>(hit->id) : std::nullopt);
            }
        }

        const std::string appearances =
            R"([{"id": "fade", "items": [{"target": {"names": ["drive", "housing"]},
                                          "opacity": 0.3}]}])";
        options.appearances = appearances.data();
        options.appearances_length = appearances.size();
        engine::OffscreenView metalFrame, webFrame;
        REQUIRE(engine::prepareOffscreen(*metal, openBlob(blob), options, metalFrame, error));
        REQUIRE(engine::prepareOffscreen(*web, openBlob(blob), options, webFrame, error));
        const std::vector<u8> faded = metal->renderOffscreen(metalFrame.view, nullptr);
        wgpu::TextureDescriptor descriptor{};
        descriptor.size = {kWidth, kHeight, 1};
        descriptor.format = wgpu::TextureFormat::BGRA8Unorm;
        descriptor.usage = wgpu::TextureUsage::RenderAttachment;
        const wgpu::Texture target = dawn.device.CreateTexture(&descriptor);
        web->setSamples(4);
        u32 hits = 0;
        for (usize k = 0; k < points.size(); ++k) {
            const auto [x, y] = points[k];
            CAPTURE(x);
            CAPTURE(y);
            const auto hit = metal->readPixel(x, y, metalFrame.view.depth);
            CHECK(hit.has_value() == plain[k].has_value());
            if (hit && plain[k]) {
                CHECK(hit->id == *plain[k]);
            }
            web->readPixel(x, y, webFrame.view.depth);
            for (int frame = 0; frame < 4; ++frame) {
                web->render(target, webFrame.view);
                dawn.instance.WaitAny(dawn.device.GetQueue().OnSubmittedWorkDone(
                                          wgpu::CallbackMode::WaitAnyOnly,
                                          [](wgpu::QueueWorkDoneStatus, wgpu::StringView) {}),
                                      UINT64_MAX);
            }
            web->render(target, webFrame.view);
            const auto got = web->readPixel(x, y, webFrame.view.depth);
            CHECK(got.has_value() == plain[k].has_value());
            if (got && plain[k]) {
                CHECK(got->id == *plain[k]);
                ++hits;
            }
        }
        CHECK(hits > points.size() / 4);
        // And it is drawn faded: the picture is not the plain one.
        CHECK(faded != plainImage);
        unlink(blob.c_str());
    }
}

// A pointer that moves over a still view: no frame is drawn to take a probe where it went, so one
// is copied out of the frame already drawn, and picks there as a drawn frame's would.
TEST_CASE("the WebGPU renderer probes the frame already drawn where the pointer went") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        engine::OffscreenView metalFrame, webFrame;
        REQUIRE(engine::prepareOffscreen(*metal, openBlob(blob), options, metalFrame, error));
        REQUIRE(engine::prepareOffscreen(*web, openBlob(blob), options, webFrame, error));
        metal->renderOffscreen(metalFrame.view, nullptr);

        wgpu::TextureDescriptor descriptor{};
        descriptor.size = {kWidth, kHeight, 1};
        descriptor.format = wgpu::TextureFormat::BGRA8Unorm;
        descriptor.usage = wgpu::TextureUsage::RenderAttachment;
        const wgpu::Texture target = dawn.device.CreateTexture(&descriptor);
        const render::DepthDecoder& decoder = webFrame.view.depth;
        const auto settle = [&] {
            dawn.instance.WaitAny(dawn.device.GetQueue().OnSubmittedWorkDone(
                                      wgpu::CallbackMode::WaitAnyOnly,
                                      [](wgpu::QueueWorkDoneStatus, wgpu::StringView) {}),
                                  UINT64_MAX);
            dawn.instance.ProcessEvents();
        };
        web->setSamples(4);
        // The view drawn and still, its probe in the middle.
        web->readPixel(int(kWidth / 2), int(kHeight / 2), decoder);
        for (int frame = 0; frame < 4; ++frame) {
            web->render(target, webFrame.view);
            settle();
        }
        CHECK(web->probeCovers(int(kWidth / 2), int(kHeight / 2)));
        CHECK_FALSE(web->refreshProbe(int(kWidth / 2), int(kHeight / 2)));

        // A point on the model well outside that window, off the grid of samples.
        int x = -1, y = -1;
        for (int py = 7; py < int(kHeight) && x < 0; py += 11) {
            for (int px = 7; px < int(kWidth); px += 11) {
                if ((std::abs(px - int(kWidth / 2)) > 48 || std::abs(py - int(kHeight / 2)) > 48) &&
                    metal->readPixel(px, py, metalFrame.view.depth)) {
                    x = px;
                    y = py;
                    break;
                }
            }
        }
        REQUIRE(x >= 0);
        CAPTURE(x);
        CAPTURE(y);
        CHECK_FALSE(web->readPixel(x, y, decoder).has_value()); // nothing there yet
        CHECK_FALSE(web->probeCovers(x, y));
        const std::array<u64, 2> before = web->probeCounts();
        CHECK(web->refreshProbe(x, y));
        CHECK(web->refreshProbe(x, y)); // still on its way: none copied twice
        settle();
        CHECK(web->probeCounts()[0] == before[0] + 1);
        CHECK(web->probeCovers(x, y));
        CHECK_FALSE(web->refreshProbe(x, y));
        const std::optional<render::PixelHit> expected =
            metal->readPixel(x, y, metalFrame.view.depth);
        const std::optional<render::PixelHit> got = web->readPixel(x, y, decoder);
        REQUIRE(expected.has_value());
        REQUIRE(got.has_value());
        CHECK(got->id == expected->id);
        CHECK(got->viewDepth == doctest::Approx(expected->viewDepth).epsilon(1e-3));
        // Off the view there is nothing to read.
        CHECK(web->probeCovers(-5, 3));
        CHECK(web->probeCovers(int(kWidth), 3));
        CHECK_FALSE(web->refreshProbe(-5, 3));
        unlink(blob.c_str());
    }
}

// The view cube, hovered on one face, and the scale bar with its text, drawn by both renderers;
// WebGPU is given the atlas Metal draws for itself.
TEST_CASE("the WebGPU renderer draws the overlay as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::vector<u8> atlas;
        float advance = 0.0f;
        REQUIRE(gpu::drawOverlayAtlas(atlas, advance));
        web->setOverlayAtlas(atlas, advance);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const char* keep = std::getenv("GEOMETRYVIEW_WEBGPU_IMAGES");
        for (const GeoStyle style : {GeoStyleIllustration, GeoStyleBlueprint}) {
            const std::string name =
                style == GeoStyleIllustration ? "overlay" : "overlay-blueprint";
            CAPTURE(name);
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = true;
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            std::vector<u8> images[2];
            render::Backend* backends[2] = {metal.get(), web.get()};
            for (int r = 0; r < 2; ++r) {
                engine::OffscreenView frame;
                REQUIRE(
                    engine::prepareOffscreen(*backends[r], openBlob(blob), options, frame, error));
                frame.overlay.uniforms.cubeHover = 5; // the top face
                images[r] = backends[r]->renderOffscreen(frame.view, &frame.overlay);
            }
            if (keep != nullptr) {
                engine::writePng(std::format("{}/{}-metal.png", keep, name).c_str(), images[0],
                                 kWidth, kHeight);
                engine::writePng(std::format("{}/{}-webgpu.png", keep, name).c_str(), images[1],
                                 kWidth, kHeight);
            }
            const Difference d = compare(images[1], images[0]);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// Classifying the shell draws occurrence ids in square views, the front and what lies behind it,
// as the engine asks; WebGPU's must be Metal's, pixel for pixel but for a few at silhouettes.
TEST_CASE("the WebGPU renderer classifies the shell as Metal does") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        engine::OffscreenView metalFrame, webFrame;
        REQUIRE(engine::prepareOffscreen(*metal, openBlob(blob), options, metalFrame, error));
        REQUIRE(engine::prepareOffscreen(*web, openBlob(blob), options, webFrame, error));
        const Aabb all = *webFrame.scene.bounds();
        const double radius = all.radius();
        constexpr u32 kSize = 64;
        const nav::Viewport square{double(kSize), double(kSize)};
        usize pixels = 0, frontSame = 0, behindSame = 0, covered = 0;
        for (const bool exclude : {false, true}) {
            for (const Vec3 direction : render::shellViewDirections()) {
                nav::Camera camera;
                const Vec3 up = std::abs(direction.z) > 0.9 ? simd_make_double3(0, 1, 0)
                                                            : simd_make_double3(0, 0, 1);
                camera.lookAt(all.center() - direction * (2.0 * radius), all.center(), up);
                camera.orthoHalfHeight = radius;
                render::ViewState view = render::makeView(camera, square, all);
                view.uniforms.excludeShells = exclude ? 1 : 0;
                const render::OccurrenceIds expected = metal->renderOccurrenceIds(view, kSize);
                const render::OccurrenceIds got = web->renderOccurrenceIds(view, kSize);
                REQUIRE(got.front.size() == expected.front.size());
                for (usize p = 0; p < got.front.size(); ++p) {
                    ++pixels;
                    frontSame += got.front[p] == expected.front[p] ? 1 : 0;
                    behindSame += got.behind[p] == expected.behind[p] ? 1 : 0;
                    covered += expected.front[p] != 0 ? 1 : 0;
                }
            }
        }
        CAPTURE(pixels);
        CAPTURE(covered);
        CHECK(covered > pixels / 10);
        CHECK(double(frontSame) / double(pixels) > 0.995);
        CHECK(double(behindSame) / double(pixels) > 0.99);
        unlink(blob.c_str());
    }
}

// A cache file streamed into the renderer keeps its geometry on the GPU only, and draws exactly
// what the file read whole draws.
TEST_CASE("the WebGPU renderer draws a streamed file as it draws one read whole") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        const std::vector<u8> expected = renderWith(*web, blob, options);

        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<u8> file(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, file.data(), file.size(), 0) == ssize_t(file.size()));
        close(fd);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        scene::CacheStream stream(web.get(), [&](std::shared_ptr<scene::Segment> segment) {
            segments.push_back(std::move(segment));
        });
        // Pieces of odd sizes, as a network delivers them.
        REQUIRE(stream.append(std::span(file).first(10), error));
        for (usize at = 10; at < file.size(); at += 65537) {
            const usize piece = std::min<usize>(65537, file.size() - at);
            REQUIRE_MESSAGE(stream.append(std::span(file).subspan(at, piece), error), error);
        }
        REQUIRE_MESSAGE(stream.finish(error), error);
        REQUIRE(!segments.empty());
        usize held = 0;
        for (const std::shared_ptr<scene::Segment>& segment : segments) {
            CHECK(segment->data() == nullptr);
            CHECK(segment->view().vertices.empty());
            held += segment->view().meshlets.size_bytes();
        }
        CHECK(held < file.size() / 4);

        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*web, segments, options, frame, error), error);
        const std::vector<u8> image = web->renderOffscreen(frame.view, nullptr);
        REQUIRE(image.size() == expected.size());
        const Difference d = compare(image, expected);
        CHECK(d.mean == 0.0);
        unlink(blob.c_str());
    }
}

// A file shown while it imports syncs the scene again as each segment arrives; the looks the core
// sent before must hold, since it sends them again only when the model changes.
TEST_CASE("the WebGPU renderer keeps its looks when the scene syncs again") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*web, openBlob(blob), options, frame, error),
                        error);
        const std::vector<u8> before = web->renderOffscreen(frame.view, nullptr);
        // As the core's next frame does: the scene, then the states, then only looks that changed.
        web->syncScene(frame.scene);
        model::FaceState state;
        state.resize(frame.scene.faceCounts());
        web->syncState(state);
        const std::vector<u8> after = web->renderOffscreen(frame.view, nullptr);
        REQUIRE(after.size() == before.size());
        const Difference d = compare(after, before);
        CAPTURE(d.changed);
        CHECK(d.mean == 0.0);
        unlink(blob.c_str());
    }
}

// A still view's four samples drawn one a frame, as the browser draws them, end as four drawn at
// once do.
TEST_CASE("the WebGPU renderer's four samples one a frame end as four at once") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*web, openBlob(blob), options, frame, error),
                        error);
        const std::vector<u8> atOnce = web->renderOffscreen(frame.view, nullptr);
        const std::vector<u8> inSteps = web->renderOffscreen(frame.view, nullptr, true);
        REQUIRE(atOnce.size() == inSteps.size());
        const Difference d = compare(inSteps, atOnce);
        CAPTURE(d.mean);
        CHECK(d.mean < 0.05);
        CHECK(d.changed == 0.0);
        unlink(blob.c_str());
    }
}

TEST_CASE("the WebGPU renderer finds the triangle under a point, and draws it, as Metal does") {
    @autoreleasepool {
        const Dawn dawn = makeDawn();
        std::string error;
        std::unique_ptr<webgpu::Renderer> web = webgpu::Renderer::create(
            dawn.instance, dawn.device, wgpu::TextureFormat::BGRA8Unorm, error);
        REQUIRE_MESSAGE(web != nullptr, error);
        std::unique_ptr<gpu::Renderer> metal =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(metal != nullptr);
        const test::TriangleSheet sheet;
        test::TriangleView webView(*web, sheet);
        test::TriangleView metalView(*metal, sheet);
        model::FaceState state;
        state.resize(webView.frame.scene.faceCounts());
        web->syncState(state);
        metal->syncState(state);
        const std::vector<u8> plain = web->renderOffscreen(webView.frame.view, nullptr);

        // The probe is moved to the point, and has come back a frame later.
        const auto queryAt = [&](simd_float3 p, u32 serial) {
            const auto [x, y] = webView.pixelOf(p);
            web->readPixel(x, y, webView.frame.view.depth);
            web->renderOffscreen(webView.frame.view, nullptr);
            web->renderOffscreen(webView.frame.view, nullptr);
            return webView.queryAt(*web, p, serial);
        };
        u32 serial = 0;
        int found = 0, tried = 0;
        for (usize t = 0; t < sheet.triangles.size(); t += 37) {
            CAPTURE(t);
            const std::optional<TriangleQuery> query = queryAt(sheet.middle(t), ++serial);
            REQUIRE(query.has_value());
            web->queryTriangle(*query);
            web->renderOffscreen(webView.frame.view, nullptr);
            const std::optional<TriangleAnswer> answer = web->triangleAnswer();
            REQUIRE(answer.has_value());
            CHECK(answer->serial == serial);
            ++tried;
            found += answer->found == 1 && test::sameCorners(*answer, sheet.triangles[t]) ? 1 : 0;
            // Metal, asked the same, finds the same.
            metal->queryTriangle(*query);
            metal->renderOffscreen(metalView.frame.view, nullptr);
            const std::optional<TriangleAnswer> other = metal->triangleAnswer();
            REQUIRE(other.has_value());
            CHECK(other->winner == answer->winner);
        }
        CHECK(found == tried);

        // Drawn as hovered once the pointer is over it, and nothing else changes.
        const simd_float3 middle = sheet.middle(901);
        web->queryTriangle(*queryAt(middle, ++serial));
        web->syncTriangleMarks({}, true);
        const std::vector<u8> hovered = web->renderOffscreen(webView.frame.view, nullptr);
        CHECK(test::changeAt(plain, hovered, webView.pixelOf(middle)) > 30);
        CHECK(test::changeAt(plain, hovered, webView.pixelOf(sheet.middle(100))) == 0);
        web->syncTriangleMarks({}, false);
        CHECK(web->renderOffscreen(webView.frame.view, nullptr) == plain);

        // A selected triangle, drawn from its mark as Metal draws it.
        model::PickedTriangle picked{{0, 0, 0}, 0, 0, sheet.triangles[200]};
        const TriangleMark mark = model::markOf(picked, kTriangleMarkSelected);
        web->syncTriangleMarks({&mark, 1}, false);
        metal->syncTriangleMarks({&mark, 1}, false);
        const std::vector<u8> selected = web->renderOffscreen(webView.frame.view, nullptr);
        const std::vector<u8> metalSelected = metal->renderOffscreen(metalView.frame.view, nullptr);
        const std::array<int, 2> at = webView.pixelOf(sheet.middle(200));
        CHECK(test::changeAt(plain, selected, at) > 30);
        CHECK(test::changeAt(metalSelected, selected, at) <= 6);
        CHECK(test::changeAt(plain, selected, webView.pixelOf(sheet.middle(901))) == 0);
    }
}

#endif
#endif // GEO_HAS_WEBGPU
