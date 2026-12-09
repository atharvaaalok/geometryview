// The engine in the browser: the core, the WebGPU renderer and a host made of the page's frame
// loop, timers and callbacks. Everything runs on the page's main thread. The page talks to it
// through the geo_web_* functions below, and it calls the page back through `Module.geoHost`:
//
//   geoHost.ready(format) / geoHost.failed(message)   once the GPU is set up, or cannot be
//   geoHost.runFrames(running)                         start or stop calling geo_web_frame
//   geoHost.event(kind, document, node, done, total, message)   a GeoEvent
//   geoHost.startImport(token, path) / cancelImport(token)      stream a file in, or stop
//   geoHost.startRefinement(token, path, level, definitions) / cancelRefinement()
//                                                      import definitions again, finer, or stop
//   geoHost.readFaces(read, path)                      stream an open file's cache file again,
//                                                      for the face records a layer names
//   geoHost.readBytes(read, path, source, offset, length)
//                                                      read a few bytes of an open file, or of
//                                                      its cache file, ending in
//                                                      geo_web_bytes_read
//   geoHost.packMeshes(token, pointer, size)           pack an annotation layer's meshes, the
//                                                      request at `pointer`, copied at once, and
//                                                      stream the cache file made, for `token`
//   geoHost.loadLabelAtlas()                           read the labels' atlas, the first time
//                                                      there are labels, and hand it over through
//                                                      geo_web_set_label_atlas
//
// A file arrives as a cache file's bytes, streamed through geo_web_stream_*: its segments go
// straight to GPU buffers as they arrive, and memory keeps only what the CPU reads.
#include "base/about.h"
#include "base/for_size.h"
#include "base/json.h"
#include "core/core.h"
#include "core/offscreen_view.h"
#include "render/style.h"
#include "render/style_data.h"
#include "scene/segment.h"
#include "webgpu/renderer.h"

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace geo;

namespace {

// How long the view must be still before its four samples are drawn, one a frame, so a touch that
// lands meanwhile waits for one sample's frame at most.
constexpr double kSettleSeconds = 0.35;

// JavaScript, which clang-format would break.
// clang-format off
EM_JS(void, jsReady, (u32 format), { Module.geoHost.ready(format); });
EM_JS(void, jsFailed, (const char* message), { Module.geoHost.failed(UTF8ToString(message)); });
EM_JS(void, jsRunFrames, (int running), { Module.geoHost.runFrames(running != 0); });
EM_JS(void, jsEvent, (u32 kind, u32 document, u32 node, u32 done, u32 total, const char* message),
      { Module.geoHost.event(kind, document, node, done, total, UTF8ToString(message)); });
EM_JS(void, jsStartImport, (double token, const char* path),
      { Module.geoHost.startImport(token, UTF8ToString(path)); });
EM_JS(void, jsCancelImport, (double token), { Module.geoHost.cancelImport(token); });
EM_JS(void, jsPackMeshes, (double token, const u8* request, u32 size),
      { Module.geoHost.packMeshes(token, request, size); });
EM_JS(void, jsStartRefinement,
      (double token, const char* path, u32 level, const u32* definitions, u32 count), {
          Module.geoHost.startRefinement(token, UTF8ToString(path), level,
                                         HEAPU32.slice(definitions >> 2, (definitions >> 2) + count));
      });
EM_JS(void, jsCancelRefinement, (), { Module.geoHost.cancelRefinement(); });
EM_JS(void, jsLoadLabelAtlas, (), { Module.geoHost.loadLabelAtlas(); });
EM_JS(void, jsReadFaces, (double read, const char* path),
      { Module.geoHost.readFaces(read, UTF8ToString(path)); });
EM_JS(void, jsReadBytes, (double read, const char* path, int source, double offset, u32 length),
      { Module.geoHost.readBytes(read, UTF8ToString(path), source != 0, offset, length); });
EM_JS(void, jsSnapshot, (const u8* pixels, u32 width, u32 height, int bgra),
      { Module.geoHost.snapshot(pixels, width, height, bgra != 0); });
// clang-format on

class WebHost;

struct Web {
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Surface surface;
    wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
    std::string canvas;
    std::unique_ptr<webgpu::Renderer> renderer;
    std::unique_ptr<engine::Host> host;
    std::unique_ptr<engine::Core> core;
    u32 width = 1, height = 1;
    float scale = 1.0f;
    bool reduceMotion = false;
    bool phone = false;

    // The frame clock: the core's wish, and whether the loop is running.
    bool coreWantsFrames = false;
    bool looping = false;
    bool covered = false; // the gallery covers the canvas: no frames until uncovered
    // The latest frame, kept to draw again with all its samples once the view is still.
    std::optional<engine::Frame> last;
    double lastDrawn = 0.0;
    bool settled = true;
    u32 settleStep = 0; // of the still view's four samples
    bool pointerMoved = false;
    bool probing = false; // a probe copied for the pointer is on its way (Renderer::refreshProbe)
    i32 pointerX = -1, pointerY = -1;
    // A click released before the probe under it came back, held until it has (releaseHeld).
    std::optional<GeoPointerEvent> held;
    double heldSince = 0.0;
    u64 framesDrawn = 0, settledFrames = 0;

    int refineTimer = 0;
    struct Stream {
        std::unique_ptr<scene::CacheStream> reader;
        // What the page knows of the file opened (geo_web_source): its size, and the hash an
        // import's cache file was written with, its header not read again here.
        std::optional<u64> sourceBytes;
        std::optional<std::array<u8, 16>> sourceHash;
    };
    std::unordered_map<u64, Stream> streams;
    // The refinement under way, one at a time: its segments join the document's.
    struct Refinement {
        u64 token = 0;
        u32 level = 0;
        u32 definitions = 0;
        double started = 0.0;
        std::unique_ptr<scene::CacheStream> reader;
    };
    std::optional<Refinement> refinement;
    // Cache files read again for the face records of `wanted` definitions, which resident
    // geometry keeps only on the GPU. Each segment is held only until they are copied out.
    struct FaceRead {
        u64 read = 0;
        std::unique_ptr<scene::CacheStream> reader;
        annotate::ReadFaces faces; // its definitions those wanted
    };
    std::vector<std::unique_ptr<FaceRead>> faceReads; // one or two at a time

    FaceRead* faceRead(u64 read) {
        for (const std::unique_ptr<FaceRead>& r : faceReads) {
            if (r->read == read) {
                return r.get();
            }
        }
        return nullptr;
    }

    // What the page reads back after the events that announce it.
    std::vector<std::shared_ptr<scene::Segment>> models;
    std::vector<u32> swatches, swatchBases;
    std::vector<std::vector<model::NodeVisibility>> nodeStates;
    engine::Summary summary;
    // Triangle mode's selected triangles, in the order clicked, and the one under the pointer.
    std::vector<GeoTriangleInfo> triangles;
    std::optional<GeoTriangleInfo> hoveredTriangle;
    // The detail card as published.
    bool detailShown = false;
    std::vector<GeoGalleryItem> detailItems;
    std::string detailText;
    std::string detailFacts; // the focused item's facts, as its Copy gives them
    float detailHeight = 0.0f;
    // The Programs view as published.
    bool programsShown = false;
    std::vector<GeoGalleryItem> programsItems;
    std::string programsText;
    float programsHeight = 0.0f;
    std::vector<u8> staging;
    std::string lastError; // the first GPU errors, for diagnosing
    u32 errors = 0;
    u32 adapterRequests = 0; // asked for the adapter, which may come only on a later try
};

Web web;

double nowSeconds() {
    return emscripten_get_now() / 1000.0;
}

void startLoop();

class WebHost final : public engine::Host {
public:
    double now() const override { return nowSeconds(); }
    bool reduceMotion() const override { return web.reduceMotion; }

    void runFrames(bool running) override {
        web.coreWantsFrames = running;
        if (running) {
            startLoop();
        }
    }

    void scheduleRefinement(double delaySeconds) override {
        if (web.refineTimer != 0) {
            emscripten_clear_timeout(web.refineTimer);
        }
        web.refineTimer = emscripten_set_timeout(
            [](void*) {
                web.refineTimer = 0;
                web.core->refinementDue();
            },
            delaySeconds * 1000.0, nullptr);
    }

    void startImport(u64 token, const std::string& path) override {
        web.streams[token].reader = std::make_unique<scene::CacheStream>(
            web.renderer.get(), [token](std::shared_ptr<scene::Segment> segment) {
                web.core->addSegment(token, segment);
            });
        jsStartImport(double(token), path.c_str());
    }

    // The page packs them in an import worker of its own, and streams the cache file back as an
    // import's, through geo_web_stream_*.
    bool packsMeshes() const override { return true; }
    void packMeshes(u64 token, std::vector<u8> request) override {
        web.streams[token].reader = std::make_unique<scene::CacheStream>(
            web.renderer.get(), [token](std::shared_ptr<scene::Segment> segment) {
                web.core->addSegment(token, segment);
            });
        jsPackMeshes(double(token), request.data(), u32(request.size()));
    }

    // The page imports the definitions again, finer, with OCCT in its workers, and hands their
    // segments over through geo_web_refine_segment, ending with geo_web_refine_end.
    void startRefinement(u64 token, const std::string& path, u32 level,
                         std::vector<u32> definitions) override {
        web.refinement.emplace();
        Web::Refinement& r = *web.refinement;
        r.token = token;
        r.level = level;
        r.definitions = u32(definitions.size());
        r.started = nowSeconds();
        r.reader = std::make_unique<scene::CacheStream>(
            web.renderer.get(), [token](std::shared_ptr<scene::Segment> segment) {
                web.core->addSegment(token, segment);
            });
        jsStartRefinement(double(token), path.c_str(), level, definitions.data(),
                          u32(definitions.size()));
    }

    void cancelImport(u64 token) override {
        if (web.streams.erase(token) != 0) {
            jsCancelImport(double(token));
        }
    }
    void cancelRefinement() override {
        if (web.refinement) {
            web.refinement.reset();
            jsCancelRefinement();
        }
    }
    void evictCache(std::vector<std::string>) override {}

    // The page streams the file's cache file through geo_web_faces_*.
    GEO_FOR_SIZE bool readFaces(u64 read, const std::string& path,
                                std::vector<u32> definitions) override {
        Web::FaceRead& r = *web.faceReads.emplace_back(std::make_unique<Web::FaceRead>());
        r.read = read;
        r.faces.faces.resize(definitions.size());
        r.faces.definitions = std::move(definitions);
        r.reader = std::make_unique<scene::CacheStream>(
            nullptr,
            [read](std::shared_ptr<scene::Segment> segment) { takeFaces(read, *segment); });
        jsReadFaces(double(read), path.c_str());
        return true;
    }

    // The page reads them from the cache file or the file it opened, if it has them.
    bool readBytes(u64 read, const std::string& path, bool source, u64 offset,
                   u32 length) override {
        jsReadBytes(double(read), path.c_str(), source ? 1 : 0, double(offset), length);
        return true;
    }

    // Copies the face records of the definitions wanted out of one segment read again, the first
    // found of each.
    GEO_FOR_SIZE static void takeFaces(u64 read, const scene::Segment& segment) {
        Web::FaceRead* r = web.faceRead(read);
        if (r == nullptr) {
            return;
        }
        annotate::ReadFaces& faces = r->faces;
        const format::SegmentView& view = segment.view();
        for (const format::DefinitionRecord& record : view.definitions) {
            const auto at = std::lower_bound(faces.definitions.begin(), faces.definitions.end(),
                                             record.definition);
            std::vector<format::FaceRecord>* into =
                at != faces.definitions.end() && *at == record.definition
                    ? &faces.faces[usize(at - faces.definitions.begin())]
                    : nullptr;
            if (into == nullptr || !into->empty() || record.firstFace > view.faces.size() ||
                record.faceCount > view.faces.size() - record.firstFace) {
                continue;
            }
            const auto first = view.faces.begin() + record.firstFace;
            into->assign(first, first + record.faceCount);
        }
    }

    void emit(const GeoEvent& event) override {
        jsEvent(u32(event.kind), event.document, event.node, event.done, event.total,
                event.message != nullptr ? event.message : "");
    }

    void publishModel(u32 document, std::shared_ptr<scene::Segment> model) override {
        web.models.resize(std::max<usize>(web.models.size(), document + 1));
        web.models[document] = std::move(model);
    }
    void clearModels() override { web.models.clear(); }
    void publishSwatches(std::vector<u32> swatches, std::vector<u32> bases) override {
        web.swatches = std::move(swatches);
        web.swatchBases = std::move(bases);
    }
    void publishNodeStates(std::vector<std::vector<model::NodeVisibility>> states) override {
        web.nodeStates = std::move(states);
    }
    void publishSummary(const engine::Summary& summary) override { web.summary = summary; }
    void publishTriangles(std::vector<GeoTriangleInfo> selected,
                          std::optional<GeoTriangleInfo> hovered) override {
        web.triangles = std::move(selected);
        web.hoveredTriangle = hovered;
    }
    void publishPrograms(const gallery::Display* programs, float height) override {
        web.programsShown = programs != nullptr;
        web.programsItems = programs != nullptr ? programs->items() : std::vector<GeoGalleryItem>{};
        web.programsText = programs != nullptr ? programs->textBuffer() : std::string();
        web.programsHeight = height;
    }
    void publishDetail(const gallery::Display* detail, float height,
                       std::string_view facts) override {
        web.detailFacts = facts;
        web.detailShown = detail != nullptr;
        web.detailItems = detail != nullptr ? detail->items() : std::vector<GeoGalleryItem>{};
        web.detailText = detail != nullptr ? detail->textBuffer() : std::string();
        web.detailHeight = height;
    }
};

void configureSurface() {
    wgpu::SurfaceConfiguration configuration{};
    configuration.device = web.device;
    configuration.format = web.format;
    configuration.width = web.width;
    configuration.height = web.height;
    configuration.alphaMode = wgpu::CompositeAlphaMode::Opaque;
    web.surface.Configure(&configuration);
}

// Draws a frame with one sample, or a still view's step of its four.
void draw(const engine::Frame& frame, std::optional<u32> step = std::nullopt) {
    wgpu::SurfaceTexture surfaceTexture;
    web.surface.GetCurrentTexture(&surfaceTexture);
    if (!surfaceTexture.texture) {
        return;
    }
    if (step) {
        web.renderer->renderStep(surfaceTexture.texture, frame.view, &frame.overlay, *step,
                                 frame.detail ? &*frame.detail : nullptr);
    } else {
        web.renderer->render(surfaceTexture.texture, frame.view, &frame.overlay,
                             frame.detail ? &*frame.detail : nullptr);
    }
}

// A click released before the probe under it came back is held until it has, a quarter second at
// most, so it picks what is under it however quickly it was made; anything else the pointer does
// releases it first, in order.
void releaseHeld(bool now) {
    if (!web.held) {
        return;
    }
    const GeoPointerEvent up = *web.held;
    if (!now && !web.renderer->probeCovers(i32(up.x), i32(up.y)) &&
        nowSeconds() - web.heldSince < 0.25) {
        return;
    }
    web.held.reset();
    web.core->pointer(up);
}

// One display refresh. The core decides whether anything changed; once the view has been still a
// moment, its four samples are drawn, one a frame, and then nothing is submitted until something
// changes again.
bool tick(double, void*) {
    if (web.covered) {
        web.looping = false;
        jsRunFrames(0);
        return false;
    }
    if (web.pointerMoved) {
        web.pointerMoved = false;
        web.core->pointerSettled();
    }
    releaseHeld(false);
    const double now = nowSeconds();
    if (std::optional<engine::Frame> frame = web.core->frame()) {
        web.renderer->setSamples(1);
        draw(*frame);
        web.last = std::move(frame);
        web.lastDrawn = now;
        web.settled = false;
        web.settleStep = 0;
        ++web.framesDrawn;
    } else if (!web.settled && web.last && now - web.lastDrawn >= kSettleSeconds) {
        draw(*web.last, web.settleStep);
        if (++web.settleStep == 4) {
            web.settled = true;
            ++web.settledFrames;
        }
    } else if (web.settled) {
        // Nothing moves, so no frame takes a probe where the pointer went: one is copied out of
        // the frame already drawn, and hover reads it once it is back. A pick a program asked for
        // goes first.
        const std::optional<std::pair<double, double>> pick = web.core->pendingPick();
        const bool waiting = pick ? web.renderer->refreshProbe(i32(pick->first), i32(pick->second))
                                  : web.renderer->refreshProbe(web.pointerX, web.pointerY);
        if (web.probing && !waiting) {
            releaseHeld(false);
            web.core->pointerSettled();
        }
        web.probing = waiting;
    }
    web.looping = web.coreWantsFrames || !web.settled || web.probing || web.held.has_value() ||
                  web.core->pendingPick().has_value();
    if (!web.looping) {
        jsRunFrames(0);
    }
    return web.looping;
}

void startLoop() {
    if (!web.looping && web.core && !web.covered) {
        web.looping = true;
        jsRunFrames(1);
        emscripten_request_animation_frame_loop(tick, nullptr);
    }
}

GEO_FOR_SIZE void deviceReady() {
    wgpu::EmscriptenSurfaceSourceCanvasHTMLSelector canvas{};
    canvas.selector = web.canvas.c_str();
    wgpu::SurfaceDescriptor surfaceDescriptor{};
    surfaceDescriptor.nextInChain = &canvas;
    web.surface = web.instance.CreateSurface(&surfaceDescriptor);
    wgpu::SurfaceCapabilities capabilities;
    web.surface.GetCapabilities(web.adapter, &capabilities);
    web.format = capabilities.formats[0];
    configureSurface();
    std::string error;
    web.renderer = webgpu::Renderer::create(web.instance, web.device, web.format, error);
    if (!web.renderer) {
        jsFailed(error.c_str());
        return;
    }
    web.renderer->onLabelAtlasNeeded([] { jsLoadLabelAtlas(); });
    web.host = std::make_unique<WebHost>();
    web.core = std::make_unique<engine::Core>(*web.renderer, *web.host);
    if (web.phone) {
        // A phone draws about 3 million triangles a frame at 60 Hz: more waits until still.
        web.core->setDetailBudget(3'000'000, 400'000);
        // Refined geometry stays on the GPU beside the coarser: a phone, with far less memory,
        // goes to a quarter of the coarsest chord error, rather than a sixteenth.
        web.core->setRefinementLimit(2);
    }
    web.core->resize(web.width, web.height, web.scale);
    jsReady(u32(web.format));
}

// Asks for the GPU's adapter, then its device, and starts the engine on it.
void requestAdapter() {
    ++web.adapterRequests;
    wgpu::RequestAdapterOptions options{};
    options.powerPreference = wgpu::PowerPreference::HighPerformance;
    web.instance.RequestAdapter(
        &options, wgpu::CallbackMode::AllowSpontaneous,
        [](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView message) {
            if (status != wgpu::RequestAdapterStatus::Success) {
                // Chrome on Linux answers a page that asks in the first moments after the browser
                // starts, as when the launcher has just opened it, with no adapter, and with the
                // GPU's a moment later: ask again, for up to two seconds.
                if (status == wgpu::RequestAdapterStatus::Unavailable && web.adapterRequests < 8) {
                    emscripten_async_call([](void*) { requestAdapter(); }, nullptr, 250);
                    return;
                }
                jsFailed(std::string(message.data, message.length).c_str());
                return;
            }
            web.adapter = std::move(adapter);
            wgpu::Limits adapterLimits{};
            web.adapter.GetLimits(&adapterLimits);
            static std::vector<wgpu::FeatureName> features;
            if (web.adapter.HasFeature(wgpu::FeatureName::TimestampQuery)) {
                features.push_back(wgpu::FeatureName::TimestampQuery);
            }
            static wgpu::Limits limits{};
            limits.maxBufferSize = adapterLimits.maxBufferSize;
            limits.maxStorageBufferBindingSize = adapterLimits.maxStorageBufferBindingSize;
            static wgpu::DeviceDescriptor descriptor{};
            descriptor.requiredFeatureCount = features.size();
            descriptor.requiredFeatures = features.data();
            descriptor.requiredLimits = &limits;
            descriptor.SetUncapturedErrorCallback(
                [](const wgpu::Device&, wgpu::ErrorType, wgpu::StringView error) {
                    if (web.errors < 3) {
                        web.lastError += std::string(error.data, error.length) + " | ";
                    }
                    ++web.errors;
                    std::fprintf(stderr, "webgpu: %.*s\n", int(error.length), error.data);
                });
            web.adapter.RequestDevice(
                &descriptor, wgpu::CallbackMode::AllowSpontaneous,
                [](wgpu::RequestDeviceStatus status, wgpu::Device device,
                   wgpu::StringView message) {
                    if (status != wgpu::RequestDeviceStatus::Success) {
                        jsFailed(std::string(message.data, message.length).c_str());
                        return;
                    }
                    web.device = std::move(device);
                    deviceReady();
                });
        });
}

} // namespace

namespace {
// A style from an extension's facts, for the chrome, or why it can't be read: JSON.
std::string styleFacts(std::string_view text) {
    std::string error;
    const std::optional<render::StyleData> data = render::parseStyle(text, error);
    json::Value answer = json::Value::object();
    if (!data) {
        answer.set("error", error);
        return answer.write();
    }
    const render::Style& s = data->style;
    answer.set("name", data->name);
    answer.set("base", u32(s.name));
    answer.set("onDark", s.dark);
    answer.set("castsShadow", s.shadow.on);
    answer.set("usesColour", s.colorModes);
    answer.set("grain", s.sheet.grain);
    answer.set("wobble", s.wobble);
    return answer.write();
}
std::string styleAnswer;
} // namespace

extern "C" {

/// Starts the engine on the canvas `selector`, `width` by `height` pixels at `scale` pixels per
/// CSS pixel. `flags`: 1 reduce motion, 2 a phone. Answers through geoHost.ready or .failed.
EMSCRIPTEN_KEEPALIVE void geo_web_start(const char* selector, u32 width, u32 height, float scale,
                                        u32 flags) {
    web.canvas = selector;
    web.width = std::max(width, 1u);
    web.height = std::max(height, 1u);
    web.scale = scale;
    web.reduceMotion = (flags & 1) != 0;
    web.phone = (flags & 2) != 0;
    web.instance = wgpu::CreateInstance(nullptr);
    requestAdapter();
}

EMSCRIPTEN_KEEPALIVE void geo_web_resize(u32 width, u32 height, float scale) {
    web.width = std::max(width, 1u);
    web.height = std::max(height, 1u);
    web.scale = scale;
    if (web.core) {
        configureSurface();
        web.core->resize(web.width, web.height, scale);
        web.core->requestFrame();
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_insets(float left, float top, float right, float bottom) {
    web.core->setInsets({left, top, right, bottom});
}

/// The detail card's content width and what it covers while focused, as geo_engine_set_detail.
EMSCRIPTEN_KEEPALIVE void geo_web_set_detail(float width, float left, float top, float right,
                                             float bottom) {
    web.core->setDetail(width, {left, top, right, bottom});
}

/// Folds the detail card to its head, or opens it, as geo_engine_set_detail_folded.
EMSCRIPTEN_KEEPALIVE void geo_web_set_detail_folded(u32 folded) {
    web.core->setDetailFolded(folded != 0);
}

/// The detail card as last laid out, as geo_engine_detail: its items, their count, its text and
/// the text's length into `out`, its height into `height`. 0 while nothing is focused.
EMSCRIPTEN_KEEPALIVE int geo_web_detail(u32* out, float* height) {
    out[0] = u32(reinterpret_cast<uintptr_t>(web.detailItems.data()));
    out[1] = u32(web.detailItems.size());
    out[2] = u32(reinterpret_cast<uintptr_t>(web.detailText.data()));
    out[3] = u32(web.detailText.size());
    *height = web.detailHeight;
    return web.detailShown ? 1 : 0;
}

/// The focused item's facts, as the detail card's Copy gives them (geo_engine_detail_facts).
EMSCRIPTEN_KEEPALIVE const char* geo_web_detail_facts() {
    return web.detailFacts.c_str();
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_overlay_shown(u32 shown) {
    web.core->setOverlayShown(shown != 0);
}

EMSCRIPTEN_KEEPALIVE void geo_web_pointer(u32 kind, u32 button, float x, float y, float delta,
                                          u32 modifiers, double timestamp) {
    const GeoPointerEvent event{
        GeoPointerKind(kind), GeoPointerButton(button), x, y, delta, modifiers, timestamp};
    releaseHeld(true);
    if (event.kind != GeoPointerLeave) {
        web.pointerX = i32(x);
        web.pointerY = i32(y);
    }
    if (event.kind == GeoPointerUp && web.core->pointerClicking() &&
        !web.renderer->probeCovers(i32(x), i32(y))) {
        web.held = event;
        web.heldSince = nowSeconds();
    } else {
        web.core->pointer(event);
    }
    web.pointerMoved = true;
    startLoop();
}

EMSCRIPTEN_KEEPALIVE void geo_web_perform(u32 action) {
    web.core->perform(GeoAction(action));
}
EMSCRIPTEN_KEEPALIVE void geo_web_set_selection_mode(u32 mode) {
    web.core->setSelectionMode(GeoSelectionMode(mode));
}
EMSCRIPTEN_KEEPALIVE void geo_web_set_tool(u32 tool) {
    web.core->setTool(GeoTool(tool));
}

/// The look every app starts with: style, colour mode, ghost style, shadow (0 or 1), grain and
/// wobble, as six doubles.
/// The cache file version this engine reads: an older kept import must be made again.
EMSCRIPTEN_KEEPALIVE u32 geo_web_cache_version() {
    return format::kVersion;
}

/// The release, as the Mac app gives it.
EMSCRIPTEN_KEEPALIVE const char* geo_web_version() {
    static const std::string version(about::version());
    return version.c_str();
}

/// How to cite GeometryView (GeoCitationFormat): a line of text, or a BibTeX entry.
GEO_FOR_SIZE EMSCRIPTEN_KEEPALIVE const char* geo_web_citation(u32 format) {
    static const std::string text = about::citationText();
    static const std::string bibtex = about::citationBibtex();
    return format == GeoCitationBibTeX ? bibtex.c_str() : text.c_str();
}

/// A picture to save or share, tagged with what made it (base/about.h): a new buffer the page
/// frees, its size in `outSize`. Null if `png` is not a PNG.
EMSCRIPTEN_KEEPALIVE u8* geo_web_tag_picture(const u8* png, u32 size, u32* outSize) {
    const std::vector<u8> tagged = about::taggedPicture({png, size});
    *outSize = u32(tagged.size());
    if (tagged.empty()) {
        return nullptr;
    }
    u8* out = static_cast<u8*>(std::malloc(tagged.size()));
    if (out != nullptr) {
        std::memcpy(out, tagged.data(), tagged.size());
    }
    return out;
}

/// How the gallery's pictures are drawn (core/offscreen_view.h): part of a kept picture's key.
EMSCRIPTEN_KEEPALIVE u32 geo_web_picture_drawing() {
    return u32(engine::kPictureDrawing);
}

EMSCRIPTEN_KEEPALIVE void geo_web_default_look(double* out) {
    const GeoLook look = geo_default_look();
    out[0] = double(look.style);
    out[1] = double(look.color_mode);
    out[2] = double(look.ghost_style);
    out[3] = look.cast_shadow ? 1.0 : 0.0;
    out[4] = double(look.grain);
    out[5] = double(look.wobble);
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_look(u32 style, u32 colorMode, u32 ghostStyle, int castShadow,
                                           float grain, float wobble) {
    web.core->setLook({GeoStyle(style), GeoColorMode(colorMode), GeoGhostStyle(ghostStyle),
                       castShadow != 0, grain, wobble});
}

// Reads a style from an extension (render/style_data.h): its facts, or {error}, as JSON.
EMSCRIPTEN_KEEPALIVE const char* geo_web_read_style(const char* text, u32 length) {
    styleAnswer = styleFacts({text, length});
    return styleAnswer.c_str();
}

// Draws in a style from an extension, or the look's own with no text. Answers as
// geo_web_read_style; one that can't be read leaves the style before.
EMSCRIPTEN_KEEPALIVE const char* geo_web_set_style_data(const char* text, u32 length) {
    const std::string_view given(text, length);
    const std::string error = web.core->setStyleData(given);
    styleAnswer = error.empty() && !given.empty() ? styleFacts(given)
                  : error.empty() ? std::string("{}")
                                  : json::Value::object().set("error", error).write();
    return styleAnswer.c_str();
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_triangles(int shown) {
    web.core->setTriangleLines(shown != 0);
}

/// Bits 0-2 enable cuts across x, y and z; bits 4-6 flip them.
EMSCRIPTEN_KEEPALIVE void geo_web_set_section(u32 bits, float x, float y, float z) {
    GeoSection section{};
    const float position[3] = {x, y, z};
    for (int axis = 0; axis < 3; ++axis) {
        section.enabled[axis] = (bits & (1u << axis)) != 0;
        section.flip[axis] = (bits & (16u << axis)) != 0;
        section.position[axis] = position[axis];
    }
    web.core->setSection(section);
}

/// The section as `count` planes in millimetres, six numbers each: a point, then a normal
/// pointing to the side cut away.
EMSCRIPTEN_KEEPALIVE void geo_web_set_section_planes(const double* values, u32 count) {
    std::array<GeoPlane, kMaxSectionPlanes> planes{};
    count = std::min<u32>(count, kMaxSectionPlanes);
    for (u32 p = 0; p < count; ++p) {
        std::copy(values + 6 * p, values + 6 * p + 3, planes[p].point);
        std::copy(values + 6 * p + 3, values + 6 * p + 6, planes[p].normal);
    }
    web.core->setSectionPlanes({planes.data(), count});
}

EMSCRIPTEN_KEEPALIVE void geo_web_select_node(u32 document, u32 node, int extend) {
    web.core->selectNode(document, node, extend != 0);
}
EMSCRIPTEN_KEEPALIVE void geo_web_hover_node(u32 document, u32 node) {
    web.core->hoverNode(document, node);
}
EMSCRIPTEN_KEEPALIVE void geo_web_node_action(u32 document, u32 node, u32 action) {
    web.core->nodeAction(document, node, GeoNodeAction(action));
}

/// Opens a file the page knows by `path`, replacing what is open or added to it. The core
/// answers with geoHost.startImport.
EMSCRIPTEN_KEEPALIVE void geo_web_open(const char* path, int add) {
    web.core->openFile(path, add != 0);
}

/// Closes everything open, stopping its imports, and draws the empty view.
EMSCRIPTEN_KEEPALIVE void geo_web_close() {
    web.core->close();
}

/// Shows an annotation layer, `length` bytes of a document at `text`, as geo_engine_set_annotations
/// does. Its report comes as an event.
EMSCRIPTEN_KEEPALIVE void geo_web_set_annotations(const char* text, u32 length) {
    web.core->setAnnotations({text, length});
}

/// Takes away the annotation layer `id`, or every layer if it is empty.
EMSCRIPTEN_KEEPALIVE void geo_web_clear_annotations(const char* id) {
    web.core->clearAnnotations(id);
}

/// Shows `owner`'s drawing, `length` bytes of draw.set's params at `text`, as
/// geo_engine_set_drawing does. Its report comes as an event, with `request` as its done.
EMSCRIPTEN_KEEPALIVE void geo_web_set_drawing(const char* owner, u32 request, const char* text,
                                              u32 length) {
    web.core->setDrawing(owner, request, {text, length});
}

/// Takes away `owner`'s drawing `id`, or all of its drawings if `id` is empty.
EMSCRIPTEN_KEEPALIVE void geo_web_clear_drawings(const char* owner, const char* id) {
    web.core->clearDrawings(owner, id);
}

/// Shows `owner`'s appearance, `length` bytes of appearance.set's params at `text`, as
/// geo_engine_set_appearance does. Its report comes as a drawing's does, with `request` as its
/// done.
EMSCRIPTEN_KEEPALIVE void geo_web_set_appearance(const char* owner, u32 request, const char* text,
                                                 u32 length) {
    web.core->setAppearance(owner, request, {text, length});
}

/// Takes away `owner`'s appearance `id`, or all of its own if `id` is empty.
EMSCRIPTEN_KEEPALIVE void geo_web_clear_appearances(const char* owner, const char* id) {
    web.core->clearAppearances(owner, id);
}

/// Which hook points programs answer, as geo_engine_set_hooks.
EMSCRIPTEN_KEEPALIVE void geo_web_set_hooks(u32 hooks) {
    web.core->setHooks(hooks);
}

/// Whom each hook point is asked of, `length` bytes of JSON (geo_engine_set_hook_scopes).
EMSCRIPTEN_KEEPALIVE void geo_web_set_hook_scopes(const char* json, u32 length) {
    if (web.core) {
        web.core->setHookScopes({json, length});
    }
}

/// A session's say in what the view shows, as geo_engine_present: `method`, then `length` bytes
/// of its params as JSON at `json`.
EMSCRIPTEN_KEEPALIVE void geo_web_present(const char* owner, const char* method, const char* json,
                                          u32 length) {
    if (web.core) {
        web.core->present(owner, method, {json, length});
    }
}

/// `owner`'s answer to the hook ask `ask`, `length` bytes of JSON at `text`, as
/// geo_engine_answer_hook.
EMSCRIPTEN_KEEPALIVE void geo_web_answer_hook(const char* owner, u32 ask, const char* text,
                                              u32 length) {
    web.core->answerHook(owner, ask, {text, length});
}

/// Focuses item `item` of the annotation layer `layer`, or leaves the focus if `item` is empty.
EMSCRIPTEN_KEEPALIVE void geo_web_focus(const char* layer, const char* item) {
    web.core->focus(layer, item);
}

/// The item whose list row is under the pointer; empty for none (geo_engine_hover_item).
EMSCRIPTEN_KEEPALIVE void geo_web_hover_item(const char* layer, const char* item) {
    web.core->hoverItem(layer, item);
}

/// Focuses the next annotation item (1) or the one before (-1).
EMSCRIPTEN_KEEPALIVE void geo_web_focus_step(int step) {
    web.core->focusStep(step);
}

/// Frames the focused item's place `place`, from 1; 0 the whole item (geo_engine_focus_place).
EMSCRIPTEN_KEEPALIVE void geo_web_focus_place(unsigned place) {
    web.core->focusPlace(place);
}

/// Shows or hides the annotation layer `id`, as geo_engine_show_annotations does.
EMSCRIPTEN_KEEPALIVE void geo_web_show_annotations(const char* id, int shown) {
    web.core->showAnnotations(id, shown != 0);
}

/// The colour `style` marks annotation tone `tone` with, as geo_tone_swatch gives it.
EMSCRIPTEN_KEEPALIVE u32 geo_web_tone_swatch(u32 style, u32 tone) {
    return tone < render::kToneCount ? render::toneTable(render::StyleName(style)).swatches[tone]
                                     : 0;
}

/// Lands the camera's flight at once, for a picture of where it was going.
// For programs that drive the viewer (geo_engine_ask and the rest in engine.h).
EMSCRIPTEN_KEEPALIVE void geo_web_ask(u32 ask, u32 question, double x, double y) {
    if (web.core) {
        web.core->ask(ask, GeoQuestion(question), x, y);
        if (web.core->pendingPick()) {
            startLoop();
        }
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_query(u32 ask, const char* method, const char* params,
                                        u32 length) {
    if (web.core) {
        web.core->query(ask, method, {params, length});
        if (web.core->pendingPick()) {
            startLoop();
        }
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_reports(u32 reports) {
    if (web.core) {
        web.core->setReports(reports);
    }
}

// What programs declare for the person to use, as geo_engine_set_programs and the rest.
EMSCRIPTEN_KEEPALIVE void geo_web_set_programs(const char* json, u32 length) {
    if (web.core) {
        web.core->setPrograms({json, length});
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_taken_keys(const char* keys) {
    if (web.core) {
        web.core->setTakenKeys(keys);
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_set_programs_width(float width) {
    if (web.core) {
        web.core->setProgramsWidth(width);
    }
}

/// The Programs view as last laid out, as geo_web_detail gives the detail card.
EMSCRIPTEN_KEEPALIVE int geo_web_programs(u32* out, float* height) {
    out[0] = u32(reinterpret_cast<uintptr_t>(web.programsItems.data()));
    out[1] = u32(web.programsItems.size());
    out[2] = u32(reinterpret_cast<uintptr_t>(web.programsText.data()));
    out[3] = u32(web.programsText.size());
    *height = web.programsHeight;
    return web.programsShown ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void geo_web_use_program(u32 target) {
    if (web.core) {
        web.core->useProgram(target);
    }
}

EMSCRIPTEN_KEEPALIVE int geo_web_program_key(const char* key) {
    return web.core && web.core->programKey(key) ? 1 : 0;
}

// values: eye, target, up, then height and the field of view in degrees.
EMSCRIPTEN_KEEPALIVE void geo_web_set_camera(const double* values, u32 perspective, u32 fields,
                                             int fly) {
    if (web.core) {
        GeoCamera camera{};
        std::copy(values, values + 3, camera.eye);
        std::copy(values + 3, values + 6, camera.target);
        std::copy(values + 6, values + 9, camera.up);
        camera.height = values[9];
        camera.fov_degrees = values[10];
        camera.perspective = perspective;
        camera.fields = fields;
        web.core->setCamera(camera, fly != 0);
    }
}

// values: the box's least and greatest corners, then the direction it is seen from, if `from`.
EMSCRIPTEN_KEEPALIVE void geo_web_frame_box(const double* values, int from, int fly, int turn) {
    if (web.core) {
        const Aabb box{simd_make_double3(values[0], values[1], values[2]),
                       simd_make_double3(values[3], values[4], values[5])};
        web.core->frameBox(box,
                           from != 0
                               ? std::optional(simd_make_double3(values[6], values[7], values[8]))
                               : std::nullopt,
                           fly != 0, turn != 0);
    }
}

/// As geo_engine_camera_back.
EMSCRIPTEN_KEEPALIVE void geo_web_camera_back(int fly) {
    if (web.core) {
        web.core->cameraBack(fly != 0);
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_settle_camera() {
    web.core->settleCamera();
}

/// How a focused item shows what it doesn't name (GeoFocusContext): 0 quiet, 1 glass, 2 hidden.
EMSCRIPTEN_KEEPALIVE void geo_web_set_focus_context(u32 context) {
    web.core->setFocusContext(GeoFocusContext(context));
}

/// Where the page copies a file's bytes before handing them over: at least `size` bytes, reused.
EMSCRIPTEN_KEEPALIVE u8* geo_web_staging(u32 size) {
    if (web.staging.size() < size) {
        web.staging.resize(size);
    }
    return web.staging.data();
}

/// What the page knows of the file opened for `token`, before its stream or import ends: its size
/// in bytes, or -1 if it doesn't know, and the 16 bytes of its contents' hash at `hash`, as the
/// cache file's header keeps it, or null to take the header's. As the Mac's engine reads them
/// (ImportResult), for describe's files.
EMSCRIPTEN_KEEPALIVE void geo_web_source(double token, double bytes, const u8* hash) {
    const auto found = web.streams.find(u64(token));
    if (found == web.streams.end()) {
        return;
    }
    if (bytes >= 0.0) {
        found->second.sourceBytes = u64(bytes);
    }
    if (hash != nullptr) {
        std::array<u8, 16> copy{};
        std::memcpy(copy.data(), hash, copy.size());
        found->second.sourceHash = copy;
    }
}

/// The size of the file about to be streamed for `token`, where the page knows it.
EMSCRIPTEN_KEEPALIVE void geo_web_stream_size(double token, double size) {
    if (const auto found = web.streams.find(u64(token)); found != web.streams.end()) {
        found->second.reader->expectSize(u64(size));
    }
}

/// The next `size` bytes of the file being imported for `token`, at `bytes`. Returns 1 to go on,
/// 0 if the import was cancelled, -1 if the file proved invalid, which ends the import.
EMSCRIPTEN_KEEPALIVE int geo_web_stream_chunk(double token, const u8* bytes, u32 size) {
    const auto found = web.streams.find(u64(token));
    if (found == web.streams.end()) {
        return 0;
    }
    Web::Stream& stream = found->second;
    std::string error;
    if (!stream.reader->append({bytes, size}, error)) {
        web.streams.erase(found);
        web.core->importFinished(u64(token), {false, true, error, ""});
        return -1;
    }
    if (stream.reader->size() != 0) {
        web.core->importProgress(u64(token), u32(stream.reader->received() >> 10),
                                 u32(stream.reader->size() >> 10));
    }
    return 1;
}

/// One whole segment of a file being imported for `token`, as the importer wrote it, so the model
/// shows while it imports; `offset`, where it is in the cache file kept, or -1 if it isn't kept.
/// Returns 1 to go on, 0 if the import was cancelled, -1 if the segment proved invalid, which ends
/// the import.
EMSCRIPTEN_KEEPALIVE int geo_web_import_segment(double token, const u8* bytes, u32 size,
                                                double offset) {
    const auto found = web.streams.find(u64(token));
    if (found == web.streams.end()) {
        return 0;
    }
    std::string error;
    const u64 at = offset >= 0.0 ? u64(offset) : scene::Segment::kUnknownOffset;
    if (!found->second.reader->takeSegment({bytes, size}, error, at)) {
        web.streams.erase(found);
        web.core->importFinished(u64(token), {false, false, error, ""});
        return -1;
    }
    return 1;
}

/// The import of `token` has finished, every segment taken, or failed, as `message` says.
EMSCRIPTEN_KEEPALIVE void geo_web_import_end(double token, const char* message) {
    const auto found = web.streams.find(u64(token));
    if (found == web.streams.end()) {
        return;
    }
    const std::string error = message != nullptr ? message : "";
    engine::ImportResult result{error.empty(), false, error, ""};
    // The header the importer wrote last isn't streamed again: the page gives its hash.
    result.sourceBytes = found->second.sourceBytes;
    result.sourceHash = found->second.sourceHash;
    web.streams.erase(found);
    web.core->importFinished(u64(token), result);
}

/// One whole segment of the refinement of `token`'s document. Returns 1 to go on, 0 if the
/// refinement was cancelled, -1 if the segment proved invalid, which ends the refinement.
EMSCRIPTEN_KEEPALIVE int geo_web_refine_segment(double token, const u8* bytes, u32 size) {
    if (!web.refinement || web.refinement->token != u64(token)) {
        return 0;
    }
    std::string error;
    if (!web.refinement->reader->takeSegment({bytes, size}, error)) {
        const Web::Refinement r = std::move(*web.refinement);
        web.refinement.reset();
        web.core->refinementFinished(r.token, false, r.definitions, r.level, r.started);
        return -1;
    }
    return 1;
}

/// The refinement of `token`'s document has ended: every segment handed over if `ok`.
EMSCRIPTEN_KEEPALIVE void geo_web_refine_end(double token, int ok) {
    if (!web.refinement || web.refinement->token != u64(token)) {
        return;
    }
    const Web::Refinement r = std::move(*web.refinement);
    web.refinement.reset();
    web.core->refinementFinished(r.token, ok != 0, r.definitions, r.level, r.started);
}

/// The file has ended, or could not be read, as `message` says.
EMSCRIPTEN_KEEPALIVE void geo_web_stream_end(double token, const char* message) {
    const auto found = web.streams.find(u64(token));
    if (found == web.streams.end()) {
        return;
    }
    std::string error = message != nullptr ? message : "";
    const bool ok = error.empty() && found->second.reader->finish(error);
    engine::ImportResult result{ok, true, error, ""};
    result.sourceBytes = found->second.sourceBytes;
    result.sourceHash = found->second.reader->sourceHash();
    if (!result.sourceHash) {
        result.sourceHash = found->second.sourceHash;
    }
    web.streams.erase(found);
    web.core->importFinished(u64(token), result);
}

/// The size of the cache file being read again for `read`, where the page knows it.
EMSCRIPTEN_KEEPALIVE void geo_web_faces_size(double read, double size) {
    if (Web::FaceRead* r = web.faceRead(u64(read))) {
        r->reader->expectSize(u64(size));
    }
}

namespace {
// Ends the read `read`, with the face records it found if the whole file was valid.
GEO_FOR_SIZE void endFaceRead(u64 read, bool whole) {
    const auto found = std::find_if(web.faceReads.begin(), web.faceReads.end(),
                                    [read](const auto& r) { return r->read == read; });
    if (found == web.faceReads.end()) {
        return;
    }
    const std::unique_ptr<Web::FaceRead> r = std::move(*found);
    web.faceReads.erase(found);
    web.core->facesRead(read, r->reader->sourceHash(), whole ? r->faces : annotate::ReadFaces{});
}
} // namespace

/// The next `size` bytes of the cache file being read again for `read`, at `bytes`. Returns 1 to
/// go on, 0 if the read has ended, -1 if the file proved invalid, which ends it.
EMSCRIPTEN_KEEPALIVE int geo_web_faces_chunk(double read, const u8* bytes, u32 size) {
    Web::FaceRead* r = web.faceRead(u64(read));
    if (r == nullptr) {
        return 0;
    }
    std::string error;
    if (!r->reader->append({bytes, size}, error)) {
        endFaceRead(u64(read), false);
        return -1;
    }
    return 1;
}

/// The cache file read again for `read` has all arrived, if `ok`, or could not be read.
EMSCRIPTEN_KEEPALIVE void geo_web_faces_end(double read, int ok) {
    Web::FaceRead* r = web.faceRead(u64(read));
    if (r == nullptr) {
        return;
    }
    std::string error;
    endFaceRead(u64(read), ok != 0 && r->reader->finish(error));
}

/// The bytes geoHost.readBytes was asked for as `read`, `length` of them at `bytes`, or with a
/// negative length if they couldn't be read.
EMSCRIPTEN_KEEPALIVE void geo_web_bytes_read(double read, const u8* bytes, int length) {
    if (web.core) {
        web.core->bytesRead(u64(read), length >= 0 ? std::optional<std::span<const u8>>(
                                                         std::span(bytes, usize(length)))
                                                   : std::nullopt);
    }
}

/// Draws the current view with all its samples into a texture and reads it back, with the view
/// cube and scale bar if `overlay` is nonzero; the pixels arrive through geoHost.snapshot, valid
/// only during that call.
EMSCRIPTEN_KEEPALIVE void geo_web_snapshot(int overlay) {
    // The latest view, made here rather than waiting for the frame loop, which a browser pauses
    // while the page is out of sight, as it is when an AI app asks for a picture.
    if (std::optional<engine::Frame> frame = web.core->frame()) {
        web.last = std::move(frame);
    }
    if (!web.last) {
        jsSnapshot(nullptr, 0, 0, 0);
        return;
    }
    wgpu::TextureDescriptor descriptor{};
    descriptor.size = {web.width, web.height, 1};
    descriptor.format = web.format;
    descriptor.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc;
    const wgpu::Texture target = web.device.CreateTexture(&descriptor);
    web.device.PushErrorScope(wgpu::ErrorFilter::Validation);
    web.renderer->setSamples(4);
    const render::Overlay none;
    web.renderer->render(target, web.last->view, overlay != 0 ? &web.last->overlay : &none,
                         web.last->detail ? &*web.last->detail : nullptr);
    web.renderer->setSamples(1);
    web.device.PopErrorScope(wgpu::CallbackMode::AllowSpontaneous,
                             [](wgpu::PopErrorScopeStatus, wgpu::ErrorType type,
                                wgpu::StringView message) {
                                 if (type != wgpu::ErrorType::NoError && web.errors++ < 3) {
                                     web.lastError +=
                                         "snapshot: " + std::string(message.data, message.length);
                                 }
                             });
    const u32 stride = (web.width * 4 + 255) & ~255u;
    wgpu::BufferDescriptor bufferDescriptor{};
    bufferDescriptor.size = u64(stride) * web.height;
    bufferDescriptor.usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst;
    const wgpu::Buffer readback = web.device.CreateBuffer(&bufferDescriptor);
    wgpu::TexelCopyTextureInfo source{};
    source.texture = target;
    wgpu::TexelCopyBufferInfo destination{};
    destination.buffer = readback;
    destination.layout.bytesPerRow = stride;
    const wgpu::Extent3D extent = {web.width, web.height, 1};
    const wgpu::CommandEncoder encoder = web.device.CreateCommandEncoder();
    encoder.CopyTextureToBuffer(&source, &destination, &extent);
    const wgpu::CommandBuffer commands = encoder.Finish();
    web.device.GetQueue().Submit(1, &commands);
    const u32 width = web.width, height = web.height;
    readback.MapAsync(
        wgpu::MapMode::Read, 0, usize(bufferDescriptor.size), wgpu::CallbackMode::AllowSpontaneous,
        [readback, stride, width, height](wgpu::MapAsyncStatus status, wgpu::StringView message) {
            if (status != wgpu::MapAsyncStatus::Success) {
                // Said to the AI app that asked, since a picture failing has no other sign.
                web.lastError = "reading the picture back failed: " +
                                std::string(message.data, message.length);
                jsSnapshot(nullptr, 0, 0, 0);
                return;
            }
            const auto* bytes =
                static_cast<const u8*>(readback.GetConstMappedRange(0, usize(stride) * height));
            std::vector<u8> pixels(usize(width) * height * 4);
            for (u32 y = 0; y < height; ++y) {
                std::copy_n(bytes + usize(y) * stride, width * 4,
                            pixels.data() + usize(y) * width * 4);
            }
            readback.Unmap();
            jsSnapshot(pixels.data(), width, height,
                       web.format == wgpu::TextureFormat::BGRA8Unorm ? 1 : 0);
        });
}

/// The overlay's text, as the page drew it: kAtlasWidth by kAtlasHeight bytes of coverage.
EMSCRIPTEN_KEEPALIVE void geo_web_set_atlas(const u8* pixels, u32 size, float glyphAdvance) {
    web.renderer->setOverlayAtlas({pixels, size}, glyphAdvance);
    web.core->requestFrame();
}

/// The labels' atlas, as the page decoded label-atlas.png: its field, kLabelAtlasWidth by
/// kLabelAtlasHeight bytes, copied at once.
EMSCRIPTEN_KEEPALIVE void geo_web_set_label_atlas(const u8* pixels, u32 size) {
    web.renderer->setLabelAtlas({pixels, size});
    web.core->requestFrame();
}

EMSCRIPTEN_KEEPALIVE const char* geo_web_last_error() { return web.lastError.c_str(); }

EMSCRIPTEN_KEEPALIVE void geo_web_request_frame() {
    web.core->requestFrame();
}

/// Looks at what is shown from a direction, framed: for pictures an AI app asks for.
EMSCRIPTEN_KEEPALIVE void geo_web_set_view(double azimuthDegrees, double elevationDegrees,
                                           int perspective) {
    web.core->setViewDirection(azimuthDegrees, elevationDegrees, perspective != 0);
}

/// The scene's bounds (min x, y, z, then max), its face count and its triangle count; zeros while
/// nothing is open.
EMSCRIPTEN_KEEPALIVE void geo_web_scene_info(double* out) {
    const std::optional<Aabb> bounds = web.core->sceneBounds();
    const double values[8] = {bounds ? bounds->min.x : 0, bounds ? bounds->min.y : 0,
                              bounds ? bounds->min.z : 0, bounds ? bounds->max.x : 0,
                              bounds ? bounds->max.y : 0, bounds ? bounds->max.z : 0,
                              double(web.core->sceneFaces()), double(web.core->sceneTriangles())};
    std::copy(std::begin(values), std::end(values), out);
}

// ---- What the page reads back ----------------------------------------------------------------

EMSCRIPTEN_KEEPALIVE u32 geo_web_model_node_count(u32 document) {
    return document < web.models.size() && web.models[document]
               ? u32(web.models[document]->view().nodes.size())
               : 0;
}
/// Rows of eight words, as GeoNode lays them out.
EMSCRIPTEN_KEEPALIVE const format::NodeRecord* geo_web_model_nodes(u32 document) {
    return geo_web_model_node_count(document) != 0 ? web.models[document]->view().nodes.data()
                                                   : nullptr;
}
EMSCRIPTEN_KEEPALIVE const char* geo_web_model_strings(u32 document) {
    return geo_web_model_node_count(document) != 0 ? web.models[document]->view().strings.data()
                                                   : nullptr;
}
/// What the model keeps of the file's own ids: format::kModelSourceIds and kModelFaceIds.
EMSCRIPTEN_KEEPALIVE u32 geo_web_model_flags(u32 document) {
    return geo_web_model_node_count(document) != 0 ? web.models[document]->view().modelFlags() : 0;
}
EMSCRIPTEN_KEEPALIVE u32 geo_web_model_strings_size(u32 document) {
    return geo_web_model_node_count(document) != 0
               ? u32(web.models[document]->view().strings.size())
               : 0;
}
/// One NodeVisibility byte per tree row.
EMSCRIPTEN_KEEPALIVE const model::NodeVisibility* geo_web_node_states(u32 document) {
    return document < web.nodeStates.size() ? web.nodeStates[document].data() : nullptr;
}
EMSCRIPTEN_KEEPALIVE u32 geo_web_node_state_count(u32 document) {
    return document < web.nodeStates.size() ? u32(web.nodeStates[document].size()) : 0;
}
EMSCRIPTEN_KEEPALIVE const u32* geo_web_swatches() {
    return web.swatches.data();
}
EMSCRIPTEN_KEEPALIVE u32 geo_web_swatch_count() {
    return u32(web.swatches.size());
}
EMSCRIPTEN_KEEPALIVE const u32* geo_web_swatch_bases() {
    return web.swatchBases.data();
}
EMSCRIPTEN_KEEPALIVE u32 geo_web_swatch_base_count() {
    return u32(web.swatchBases.size());
}

/// The selection card's numbers: occurrences, faces, document, node, mode, then the selected and
/// hidden occurrence counts, the selected triangles, and whether a mesh file is open.
EMSCRIPTEN_KEEPALIVE void geo_web_summary(u32* out) {
    const GeoSelectionSummary& s = web.summary.selection;
    const u32 values[9] = {s.occurrences,
                           s.faces,
                           s.document,
                           s.node,
                           s.mode,
                           web.summary.selectedOccurrences,
                           web.summary.hiddenOccurrences,
                           s.triangles,
                           s.meshes ? 1u : 0u};
    std::copy(std::begin(values), std::end(values), out);
}

/// A triangle of triangle mode, as geo_engine_triangle gives it, into 17 numbers: document, node,
/// number (or -1), exact, the corners' nine, the normal's three, and the area. Returns 0 if there
/// is none.
EMSCRIPTEN_KEEPALIVE int geo_web_triangle(u32 index, double* out) {
    const GeoTriangleInfo* t = nullptr;
    if (index == GEO_HOVERED_TRIANGLE) {
        t = web.hoveredTriangle ? &*web.hoveredTriangle : nullptr;
    } else if (index < web.triangles.size()) {
        t = &web.triangles[index];
    }
    if (t == nullptr) {
        return 0;
    }
    out[0] = t->document;
    out[1] = t->node;
    out[2] = t->number == GEO_NO_TRIANGLE ? -1.0 : double(t->number);
    out[3] = t->exact ? 1.0 : 0.0;
    for (usize c = 0; c < 3; ++c) {
        for (usize k = 0; k < 3; ++k) {
            out[4 + c * 3 + k] = t->corners[c][k];
        }
    }
    for (usize k = 0; k < 3; ++k) {
        out[13 + k] = t->normal[k];
    }
    out[16] = t->area;
    return 1;
}

/// For tests and measurements: frames drawn moving and settled, GPU milliseconds of the latest
/// timed frame, GPU buffer and target megabytes, triangles and edge segments in the scene,
/// whether the frame loop is running and why, and the hovered pick id. The loop is 0 when stopped;
/// running, it is 1, plus 1 while the core wants frames (something moves, or it lingers after),
/// plus 2 while the still view's samples are yet to be drawn. The gallery covers the canvas: no
/// frames are drawn until it is uncovered, when one is.
EMSCRIPTEN_KEEPALIVE void geo_web_set_covered(int covered) {
    web.covered = covered != 0;
    if (!web.covered && web.core) {
        web.settled = false;
        web.core->requestFrame();
        startLoop();
    }
}

EMSCRIPTEN_KEEPALIVE void geo_web_stats(double* out) {
    const std::array<u64, 2> memory = web.renderer->memoryBytes();
    out[0] = double(web.framesDrawn);
    out[1] = double(web.settledFrames);
    out[2] = web.renderer->gpuMilliseconds();
    out[3] = double(memory[0]) / 1048576.0;
    out[4] = double(memory[1]) / 1048576.0;
    out[5] = double(web.renderer->sceneTriangles());
    out[6] = double(web.renderer->sceneEdgeSegments());
    out[7] = web.looping ? 1.0 + (web.coreWantsFrames ? 1.0 : 0.0) + (web.settled ? 0.0 : 2.0) : 0.0;
    out[8] = double(web.core->hoveredId());
}

} // extern "C"
