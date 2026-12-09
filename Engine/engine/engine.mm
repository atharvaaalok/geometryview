// Implements the C API on the Mac: the portable engine core (core/core.h) on its own thread, drawn
// with Metal on a display link, importing through helper processes.
#include "engine.h"

#include "base/about.h"
#include "base/assert.h"
#include "base/spsc_ring.h"
#include "base/time.h"
#include "base/trace.h"
#include "core/core.h"
#include "engine/allocation_counter.h"
#include "engine/latency_probe.h"
#include "engine/png.h"
#include "format/blob.h"
#include "gpu/frame_source.h"
#include "gpu/renderer.h"
#include "ipc/cache_eviction.h"
#include "ipc/import_job.h"
#include "library/gate.h"
#include "model/name_index.h"
#include "model/visibility.h"
#include "nav/pointer_controller.h"
#include "render/style.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <sys/proc_info.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <unordered_map>

namespace {

using namespace geo;

constexpr usize kCommandCapacity = 4096;
// The frame whose allocations GEOMETRYVIEW_ALLOCS=stacks prints: one well past startup.
constexpr u64 kStacksFrame = 300;

// Seconds since this process started, for measuring launch.
double secondsSinceProcessStart() {
    proc_bsdinfo info{};
    if (proc_pidinfo(getpid(), PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info)) {
        return -1.0;
    }
    timeval now{};
    gettimeofday(&now, nullptr);
    return double(now.tv_sec - i64(info.pbi_start_tvsec)) +
           double(now.tv_usec - i32(info.pbi_start_tvusec)) * 1e-6;
}

struct ResizeCommand {
    u32 width, height;
    float scale;
};

struct NodeCommand {
    u32 document, node;
    bool extend;
    GeoNodeAction action;
};

struct TextCommand {
    char* bytes; // owned, released by the engine thread
    usize length;
};

struct PlanesCommand {
    GeoPlane* planes; // owned, released by the engine thread
    u32 count;
};

struct DrawingCommand {
    char* owner; // both owned, released by the engine thread
    char* bytes;
    usize length;
    u32 request;
};

struct ClearCommand {
    char* owner; // both owned, released by the engine thread
    char* id;
};

struct FocusCommand {
    char* layer; // both owned, released by the engine thread
    char* item;
};

struct DetailCommand {
    float width;
    nav::Insets insets;
};

struct ShowLayerCommand {
    char* id; // owned, released by the engine thread
    bool shown;
};

struct AskCommand {
    u32 ask;
    GeoQuestion question;
    double x, y;
};

struct CameraCommand {
    GeoCamera camera;
    bool fly;
};

struct FrameCommand {
    double min[3], max[3], from[3];
    bool hasFrom, fly, turn;
};

struct Command {
    enum class Kind : u8 {
        AttachLayer,
        Resize,
        Pointer,
        OpenFile,
        AddFile,
        Close,
        Action,
        SetMode,
        SetTool,
        SelectNode,
        HoverNode,
        NodeAction,
        SetInsets,
        SetOverlay,
        SetLook,
        SetSection,
        SetTriangles,
        SetMouse,
        Snapshot,
        Picture,
        RequestFrame,
        SetCovered,
        SetAnnotations,
        ClearAnnotations,
        SetDrawing,
        ClearDrawings,
        SetAppearance,    // as SetDrawing, its `drawing`
        AnswerHook,       // as SetDrawing, its `drawing`, the ask's number its request
        Query,            // as SetDrawing, its `drawing`: the method its owner, the ask its request
        SetStyleData,     // as SetDrawing, its `drawing`: a style's JSON, or none
        Present,          // as SetDrawing, its `drawing`: the method, a newline, the params
        SetHooks,         // its `reports`, as GeoHook bits
        ClearAppearances, // as ClearDrawings, its `clear`
        SetSectionPlanes,
        Focus,
        HoverItem,
        FocusStep,
        FocusPlace,
        SetFocusContext,
        ShowAnnotations,
        SetDetail,
        SetDetailFolded, // `shown`: whether it is folded
        Ask,
        SetReports,
        SetPrograms,
        SetHookScopes, // its `text`
        SetTakenKeys,
        SetProgramsWidth,
        UseProgram,
        ProgramKey,
        SetCamera,
        FrameBox,
        CameraBack, // `shown`: whether it flies
        Stop
    };
    Kind kind;
    union {
        void* layer;
        ResizeCommand resize;
        GeoPointerEvent pointer;
        char* path; // owned, released by the engine thread
        TextCommand text;
        DrawingCommand drawing;
        ClearCommand clear;
        PlanesCommand planes;
        FocusCommand focus;
        DetailCommand detail;
        ShowLayerCommand showLayer;
        AskCommand ask;
        CameraCommand camera;
        FrameCommand frame;
        u32 reports;
        u32 target;
        float width;
        i32 step;
        GeoFocusContext context;
        GeoAction action;
        GeoSelectionMode mode;
        GeoTool tool;
        NodeCommand node;
        nav::Insets insets;
        bool shown;
        GeoLook look;
        GeoSection section;
        GeoMouseSettings mouse;
    };
};

} // namespace

/// A document's tree, shared with the app's thread. It holds the model's mapping.
struct GeoModel {
    std::shared_ptr<scene::Segment> segment;
    std::unique_ptr<model::NameIndex> names; // built on the first search
};

/// The engine on the Mac: the portable core on its own thread, with Metal, a display link and
/// import helper processes. The main thread only ever enqueues; the engine thread drains the
/// queue, which makes it the single writer of the core's state and removes most locking.
struct GeoEngine final : engine::Host {
    SpscRing<Command, kCommandCapacity> commands;
    CFRunLoopRef runLoop = nullptr;
    CFRunLoopSourceRef source = nullptr;
    CFRunLoopTimerRef refineTimer = nullptr;
    pthread_t thread{};
    std::atomic<bool> ready{false};
    bool stopping = false;

    id<MTLDevice> device = nil;
    std::unique_ptr<gpu::Renderer> renderer;
    gpu::DisplayLinkFrameSource frames;
    bool framesWanted = false;
    bool covered = false;
    std::unique_ptr<engine::Core> core;

    ipc::ImportPaths importPaths;
    GeoEventCallback eventCallback = nullptr;
    void* eventContext = nullptr;
    // Imports in flight, by document token, and the refinement, so closing can cancel them.
    std::unordered_map<u64, std::shared_ptr<ipc::ImportCancel>> imports;
    std::shared_ptr<ipc::ImportCancel> refineCancel;

    const bool traceLaunch = traceEnabled();
    engine::LatencyProbe latency;

    // What the app's thread reads.
    std::atomic<u64> framesRendered{0};
    std::atomic<double> lastFrameSeconds{0.0};
    std::atomic<u64> frameAllocations{0};
    std::atomic<u64> frameOwnAllocations{0};
    std::atomic<u32> publishedHover{0};
    std::atomic<u32> selectedCount{0};
    std::atomic<u32> hiddenCount{0};
    std::mutex summaryMutex;
    GeoSelectionSummary summary{0, 0, 0, GEO_NO_NODE, GeoSelectFaces, 0, false};
    // Triangle mode: the selected triangles and the one under the pointer, under summaryMutex.
    std::vector<GeoTriangleInfo> selectedTriangles;
    std::optional<GeoTriangleInfo> hoveredTriangle;
    std::mutex modelsMutex;
    std::vector<std::shared_ptr<scene::Segment>> publishedModels;
    // Swatch colours: one per occurrence in global order, and each document's first occurrence.
    std::mutex swatchMutex;
    std::vector<u32> publishedSwatches;
    std::vector<u32> swatchBases;
    std::mutex nodeStateMutex;
    std::vector<std::vector<model::NodeVisibility>> publishedNodeStates;
    // The detail card as published, and the copy the app's thread last read.
    std::mutex detailMutex;
    bool detailShown = false;
    std::vector<GeoGalleryItem> detailItems;
    std::string detailText;
    float detailHeight = 0.0f;
    std::vector<GeoGalleryItem> readDetailItems;
    std::string readDetailText;
    std::string detailFacts, readDetailFacts; // the focused item's facts, as its Copy gives them
    // The Programs view as published, and the copy the app's thread last read.
    std::mutex programsMutex;
    bool programsShown = false;
    std::vector<GeoGalleryItem> programsItems, readProgramsItems;
    std::string programsText, readProgramsText;
    float programsHeight = 0.0f;

    void post(const Command& command) {
        if (commands.tryPush(command)) {
            CFRunLoopSourceSignal(source);
            CFRunLoopWakeUp(runLoop);
            return;
        }
        // Dropped: what it owned is released here instead.
        switch (command.kind) {
        case Command::Kind::OpenFile:
        case Command::Kind::AddFile:
        case Command::Kind::Snapshot:
        case Command::Kind::Picture:
        case Command::Kind::ClearAnnotations:
        case Command::Kind::SetTakenKeys:
        case Command::Kind::ProgramKey:
            std::free(command.path);
            break;
        case Command::Kind::SetAnnotations:
        case Command::Kind::SetPrograms:
        case Command::Kind::SetHookScopes:
            std::free(command.text.bytes);
            break;
        case Command::Kind::SetDrawing:
        case Command::Kind::SetAppearance:
        case Command::Kind::AnswerHook:
        case Command::Kind::Query:
        case Command::Kind::SetStyleData:
        case Command::Kind::Present:
            std::free(command.drawing.owner);
            std::free(command.drawing.bytes);
            break;
        case Command::Kind::ClearDrawings:
        case Command::Kind::ClearAppearances:
            std::free(command.clear.owner);
            std::free(command.clear.id);
            break;
        case Command::Kind::SetSectionPlanes:
            std::free(command.planes.planes);
            break;
        case Command::Kind::Focus:
        case Command::Kind::HoverItem:
            std::free(command.focus.layer);
            std::free(command.focus.item);
            break;
        case Command::Kind::ShowAnnotations:
            std::free(command.showLayer.id);
            break;
        default:
            break;
        }
    }

    // Runs `work` on the engine thread.
    template <typename Work> void onEngineThread(Work work) {
        CFRunLoopPerformBlock(runLoop, kCFRunLoopCommonModes, ^{
            @autoreleasepool {
                work();
            }
        });
        CFRunLoopWakeUp(runLoop);
    }

    // ---- engine::Host --------------------------------------------------------------------------

    double now() const override { return nowSeconds(); }

    bool reduceMotion() const override {
        return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    }

    // The core asks for frames; they run only while the view is not covered, as by the gallery.
    void runFrames(bool running) override {
        framesWanted = running;
        frames.setRunning(running && !covered);
    }

    void scheduleRefinement(double delaySeconds) override {
        if (refineTimer != nullptr) {
            CFRunLoopTimerSetNextFireDate(refineTimer, CFAbsoluteTimeGetCurrent() + delaySeconds);
        }
    }

    // Delivers import results to the engine thread, tagged so a closed document's are ignored.
    class ImportBridge final : public ipc::ImportListener {
    public:
        ImportBridge(GeoEngine* engine, u64 token) : engine_(engine), token_(token) {}

        void segmentReady(std::shared_ptr<scene::Segment> segment) override {
            GeoEngine* engine = engine_;
            const u64 token = token_;
            engine->onEngineThread([=] { engine->core->addSegment(token, segment); });
        }
        void progress(u32 done, u32 total) override {
            GeoEngine* engine = engine_;
            const u64 token = token_;
            engine->onEngineThread([=] { engine->core->importProgress(token, done, total); });
        }
        void warning(const std::string& text) override {
            std::fprintf(stderr, "import: %s\n", text.c_str());
        }

    private:
        GeoEngine* engine_;
        u64 token_;
    };

    // Reads, on the importing thread, what is known of the source file: its size, and the hash its
    // cache file's header keeps.
    static engine::ImportResult resultOf(const ipc::ImportOutcome& outcome,
                                         const std::string& file) {
        engine::ImportResult result{outcome.ok, outcome.fromCache, outcome.message,
                                    outcome.blobPath};
        if (!outcome.ok) {
            return result;
        }
        struct stat info{};
        if (stat(file.c_str(), &info) == 0) {
            result.sourceBytes = u64(info.st_size);
        }
        const int fd = outcome.blobPath.empty() ? -1 : ::open(outcome.blobPath.c_str(), O_RDONLY);
        if (fd >= 0) {
            format::Header header{};
            if (pread(fd, &header, sizeof(header), 0) == ssize_t(sizeof(header)) &&
                header.magic == format::kMagic && header.version == format::kVersion) {
                result.sourceHash = header.sourceHash;
            }
            ::close(fd);
        }
        return result;
    }

    void startImport(u64 token, const std::string& path) override {
        const std::shared_ptr<ipc::ImportCancel> cancel = std::make_shared<ipc::ImportCancel>();
        imports[token] = cancel;
        const ipc::ImportPaths paths = importPaths;
        const std::string file = path; // by value: the block outlives the caller's string
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            // Granted at once; gallery imports start nothing more until it is done.
            const library::ImportGate::Ticket ticket = library::ImportGate::shared().open();
            ImportBridge bridge(this, token);
            const ipc::ImportOutcome outcome = ipc::importFile(file, paths, bridge, cancel.get());
            onEngineThread([=, this] {
                imports.erase(token);
                core->importFinished(token, resultOf(outcome, file));
            });
        });
    }

    bool packsMeshes() const override { return true; }

    void packMeshes(u64 token, std::vector<u8> request) override {
        const std::shared_ptr<ipc::ImportCancel> cancel = std::make_shared<ipc::ImportCancel>();
        imports[token] = cancel;
        const ipc::ImportPaths paths = importPaths;
        auto bytes = std::make_shared<const std::vector<u8>>(std::move(request));
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            ImportBridge bridge(this, token);
            const ipc::ImportOutcome outcome = ipc::packMeshes(*bytes, paths, bridge, cancel.get());
            onEngineThread([=, this] {
                imports.erase(token);
                core->importFinished(token,
                                     engine::ImportResult(outcome.ok, outcome.fromCache,
                                                          outcome.message, outcome.blobPath));
            });
        });
    }

    void startRefinement(u64 token, const std::string& path, u32 level,
                         std::vector<u32> definitions) override {
        refineCancel = std::make_shared<ipc::ImportCancel>();
        const std::shared_ptr<ipc::ImportCancel> cancel = refineCancel;
        const ipc::ImportPaths paths = importPaths;
        const std::string file = path;
        const double started = nowSeconds();
        const u32 count = u32(definitions.size());
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            const library::ImportGate::Ticket ticket = library::ImportGate::shared().open();
            ImportBridge bridge(this, token);
            const ipc::ImportOutcome outcome =
                ipc::refineFile(file, paths, level, definitions, bridge, cancel.get());
            onEngineThread([=, this] {
                core->refinementFinished(token, outcome.ok, count, level, started);
            });
        });
    }

    void cancelImport(u64 token) override {
        if (const auto it = imports.find(token); it != imports.end()) {
            it->second->cancel();
            imports.erase(it);
        }
    }

    void cancelRefinement() override {
        if (refineCancel) {
            refineCancel->cancel();
        }
    }

    // Keeps the cache within its budget, on a background thread, sparing what is open.
    void evictCache(std::vector<std::string> keep) override {
        const std::string directory = importPaths.cacheDirectory;
        __block std::vector<std::string> spared = std::move(keep);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            ipc::evictCache(directory, ipc::cacheBudget(directory), spared);
        });
    }

    // A cache file is mapped, so only the open file itself is read, off the engine thread: a few
    // bytes, but the file may be on a network volume.
    bool readBytes(u64 read, const std::string& path, bool fromSource, u64 offset,
                   u32 length) override {
        if (!fromSource) {
            return false;
        }
        GeoEngine* engine = this;
        const std::string file = path; // by value: the block outlives the caller's string
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            std::optional<std::vector<u8>> bytes;
            const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                std::vector<u8> got(length);
                if (pread(fd, got.data(), length, off_t(offset)) == ssize_t(length)) {
                    bytes = std::move(got);
                }
                close(fd);
            }
            engine->onEngineThread([engine, read, bytes] {
                if (engine->core) {
                    engine->core->bytesRead(read, bytes ? std::optional<std::span<const u8>>(*bytes)
                                                        : std::nullopt);
                }
            });
        });
        return true;
    }

    void emit(const GeoEvent& event) override {
        if (eventCallback != nullptr) {
            eventCallback(eventContext, &event);
        }
    }

    void publishModel(u32 document, std::shared_ptr<scene::Segment> model) override {
        std::lock_guard lock(modelsMutex);
        publishedModels.resize(std::max<usize>(publishedModels.size(), document + 1));
        publishedModels[document] = std::move(model);
    }

    void clearModels() override {
        std::lock_guard lock(modelsMutex);
        publishedModels.clear();
    }

    void publishSwatches(std::vector<u32> swatches, std::vector<u32> bases) override {
        std::lock_guard lock(swatchMutex);
        publishedSwatches = std::move(swatches);
        swatchBases = std::move(bases);
    }

    void publishNodeStates(std::vector<std::vector<model::NodeVisibility>> states) override {
        std::lock_guard lock(nodeStateMutex);
        publishedNodeStates = std::move(states);
    }

    void publishPrograms(const gallery::Display* programs, float height) override {
        std::lock_guard lock(programsMutex);
        programsShown = programs != nullptr;
        programsItems = programs != nullptr ? programs->items() : std::vector<GeoGalleryItem>{};
        programsText = programs != nullptr ? programs->textBuffer() : std::string();
        programsHeight = height;
    }

    void publishDetail(const gallery::Display* detail, float height,
                       std::string_view facts) override {
        std::lock_guard lock(detailMutex);
        detailFacts = facts;
        detailShown = detail != nullptr;
        detailItems = detail != nullptr ? detail->items() : std::vector<GeoGalleryItem>{};
        detailText = detail != nullptr ? detail->textBuffer() : std::string();
        detailHeight = height;
    }

    void publishTriangles(std::vector<GeoTriangleInfo> selected,
                          std::optional<GeoTriangleInfo> hovered) override {
        std::lock_guard lock(summaryMutex);
        selectedTriangles = std::move(selected);
        hoveredTriangle = hovered;
    }

    void publishSummary(const engine::Summary& counts) override {
        selectedCount.store(counts.selectedOccurrences, std::memory_order_relaxed);
        hiddenCount.store(counts.hiddenOccurrences, std::memory_order_relaxed);
        std::lock_guard lock(summaryMutex);
        summary = counts.selection;
    }

    void traceMemory(const char* label) override { geo_trace_memory(label); }

    // ---- The engine thread ---------------------------------------------------------------------

    void drainCommands() {
        bool pointerMoved = false;
        while (auto command = commands.tryPop()) {
            switch (command->kind) {
            case Command::Kind::AttachLayer:
                attachLayer((__bridge_transfer CAMetalLayer*)command->layer);
                break;
            case Command::Kind::Resize:
                core->resize(command->resize.width, command->resize.height, command->resize.scale);
                break;
            case Command::Kind::Pointer:
                core->pointer(command->pointer);
                pointerMoved = true;
                break;
            case Command::Kind::OpenFile:
            case Command::Kind::AddFile:
                core->openFile(command->path, command->kind == Command::Kind::AddFile);
                std::free(command->path);
                break;
            case Command::Kind::Close:
                core->close();
                break;
            case Command::Kind::SetAnnotations:
                core->setAnnotations({command->text.bytes, command->text.length});
                std::free(command->text.bytes);
                break;
            case Command::Kind::ClearAnnotations:
                core->clearAnnotations(command->path);
                std::free(command->path);
                break;
            case Command::Kind::SetDrawing:
                core->setDrawing(command->drawing.owner, command->drawing.request,
                                 {command->drawing.bytes, command->drawing.length});
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            case Command::Kind::SetStyleData:
                core->setStyleData({command->drawing.bytes, command->drawing.length});
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            case Command::Kind::Present: {
                const std::string_view text(command->drawing.bytes, command->drawing.length);
                const usize line = std::min(text.find('\n'), text.size());
                core->present(command->drawing.owner, text.substr(0, line),
                              text.substr(std::min(line + 1, text.size())));
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            }
            case Command::Kind::ClearDrawings:
                core->clearDrawings(command->clear.owner, command->clear.id);
                std::free(command->clear.owner);
                std::free(command->clear.id);
                break;
            case Command::Kind::SetAppearance:
                core->setAppearance(command->drawing.owner, command->drawing.request,
                                    {command->drawing.bytes, command->drawing.length});
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            case Command::Kind::AnswerHook:
                core->answerHook(command->drawing.owner, command->drawing.request,
                                 {command->drawing.bytes, command->drawing.length});
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            case Command::Kind::Query:
                core->query(command->drawing.request, command->drawing.owner,
                            {command->drawing.bytes, command->drawing.length});
                std::free(command->drawing.owner);
                std::free(command->drawing.bytes);
                break;
            case Command::Kind::SetHooks:
                core->setHooks(command->reports);
                break;
            case Command::Kind::ClearAppearances:
                core->clearAppearances(command->clear.owner, command->clear.id);
                std::free(command->clear.owner);
                std::free(command->clear.id);
                break;
            case Command::Kind::SetSectionPlanes:
                core->setSectionPlanes({command->planes.planes, command->planes.count});
                std::free(command->planes.planes);
                break;
            case Command::Kind::Focus:
                core->focus(command->focus.layer, command->focus.item);
                std::free(command->focus.layer);
                std::free(command->focus.item);
                break;
            case Command::Kind::HoverItem:
                core->hoverItem(command->focus.layer, command->focus.item);
                std::free(command->focus.layer);
                std::free(command->focus.item);
                break;
            case Command::Kind::ShowAnnotations:
                core->showAnnotations(command->showLayer.id, command->showLayer.shown);
                std::free(command->showLayer.id);
                break;
            case Command::Kind::FocusStep:
                core->focusStep(command->step);
                break;
            case Command::Kind::FocusPlace:
                core->focusPlace(u32(command->step));
                break;
            case Command::Kind::SetFocusContext:
                core->setFocusContext(command->context);
                break;
            case Command::Kind::Action:
                core->perform(command->action);
                break;
            case Command::Kind::SetMode:
                core->setSelectionMode(command->mode);
                break;
            case Command::Kind::SetTool:
                core->setTool(command->tool);
                break;
            case Command::Kind::SelectNode:
                core->selectNode(command->node.document, command->node.node, command->node.extend);
                break;
            case Command::Kind::NodeAction:
                core->nodeAction(command->node.document, command->node.node, command->node.action);
                break;
            case Command::Kind::HoverNode:
                core->hoverNode(command->node.document, command->node.node);
                break;
            case Command::Kind::SetMouse:
                core->setMouse(command->mouse);
                break;
            case Command::Kind::SetSection:
                core->setSection(command->section);
                break;
            case Command::Kind::SetLook:
                core->setLook(command->look);
                break;
            case Command::Kind::SetTriangles:
                core->setTriangleLines(command->shown);
                break;
            case Command::Kind::SetInsets:
                core->setInsets(command->insets);
                break;
            case Command::Kind::SetDetail:
                core->setDetail(command->detail.width, command->detail.insets);
                break;
            case Command::Kind::SetDetailFolded:
                core->setDetailFolded(command->shown);
                break;
            case Command::Kind::Ask:
                core->ask(command->ask.ask, command->ask.question, command->ask.x, command->ask.y);
                break;
            case Command::Kind::SetPrograms:
                core->setPrograms({command->text.bytes, command->text.length});
                std::free(command->text.bytes);
                break;
            case Command::Kind::SetHookScopes:
                core->setHookScopes({command->text.bytes, command->text.length});
                std::free(command->text.bytes);
                break;
            case Command::Kind::SetTakenKeys:
                core->setTakenKeys(command->path);
                std::free(command->path);
                break;
            case Command::Kind::SetProgramsWidth:
                core->setProgramsWidth(command->width);
                break;
            case Command::Kind::UseProgram:
                core->useProgram(command->target);
                break;
            case Command::Kind::ProgramKey:
                core->programKey(command->path);
                std::free(command->path);
                break;
            case Command::Kind::SetReports:
                core->setReports(command->reports);
                break;
            case Command::Kind::SetCamera:
                core->setCamera(command->camera.camera, command->camera.fly);
                break;
            case Command::Kind::FrameBox: {
                const FrameCommand& f = command->frame;
                const Aabb box{simd_make_double3(f.min[0], f.min[1], f.min[2]),
                               simd_make_double3(f.max[0], f.max[1], f.max[2])};
                core->frameBox(
                    box,
                    f.hasFrom ? std::optional(simd_make_double3(f.from[0], f.from[1], f.from[2]))
                              : std::nullopt,
                    f.fly, f.turn);
                break;
            }
            case Command::Kind::CameraBack:
                core->cameraBack(command->shown);
                break;
            case Command::Kind::SetOverlay:
                core->setOverlayShown(command->shown);
                break;
            case Command::Kind::Snapshot:
            case Command::Kind::Picture:
                writeSnapshot(command->path, command->kind == Command::Kind::Snapshot);
                std::free(command->path);
                break;
            case Command::Kind::RequestFrame:
                core->requestFrame();
                break;
            case Command::Kind::SetCovered:
                covered = command->shown;
                frames.setRunning(framesWanted && !covered);
                if (!covered) {
                    core->requestFrame(); // what changed meanwhile
                }
                break;
            case Command::Kind::Stop:
                stopping = true;
                CFRunLoopStop(runLoop);
                break;
            }
        }
        if (pointerMoved) {
            core->pointerSettled();
        }
    }

    // Draws the current view offscreen and saves it, written to a temporary name first so the file
    // only ever appears whole.
    void writeSnapshot(const std::string& path, bool overlay) {
        const std::vector<u8> pixels = core->snapshot(overlay);
        const nav::Viewport viewport = core->viewport();
        const std::string temporary = path + ".partial";
        if (engine::writePng(temporary.c_str(), pixels, u32(viewport.width),
                             u32(viewport.height))) {
            rename(temporary.c_str(), path.c_str());
        }
    }

    void attachLayer(CAMetalLayer* layer) {
        renderer->attachLayer(layer);
        frames.attach(layer, [this](const gpu::FrameTick& tick) { onFrame(tick); });
        core->requestFrame();
    }

    void onFrame(const gpu::FrameTick& tick) {
        const std::optional<engine::Frame> frame = core->frame();
        if (!frame) {
            return;
        }
        publishedHover.store(core->hoveredId(), std::memory_order_relaxed);
        if (traceLaunch && framesRendered.load(std::memory_order_relaxed) == 0) {
            [tick.drawable addPresentedHandler:^(id<MTLDrawable> drawable) {
                (void)drawable;
                std::fprintf(stderr, "trace: first frame presented %.1f ms after process start\n",
                             secondsSinceProcessStart() * 1e3);
                geo_trace_memory("first frame presented");
            }];
        }
        if (latency.enabled() && frame->inputTime != 0.0) {
            latency.track(tick.drawable, frame->inputTime, frame->started, tick.commitDeadline,
                          tick.presentationTime);
        }
        // GEOMETRYVIEW_ALLOCS=stacks prints where a frame well past startup allocates.
        const bool printStacks = framesRendered.load(std::memory_order_relaxed) == kStacksFrame;
        if (printStacks) {
            engine::keepAllocationStacks();
        }
        const u64 allocationsBefore = engine::allocationCount();
        const u64 ownBefore = engine::ownAllocationCount();
        renderer->render(tick.drawable, frame->view, &frame->overlay,
                         frame->detail ? &*frame->detail : nullptr);
        lastFrameSeconds.store(nowSeconds() - frame->started, std::memory_order_relaxed);
        framesRendered.fetch_add(1, std::memory_order_relaxed);
        frameAllocations.store(engine::allocationCount() - allocationsBefore,
                               std::memory_order_relaxed);
        frameOwnAllocations.store(engine::ownAllocationCount() - ownBefore,
                                  std::memory_order_relaxed);
        if (printStacks) {
            engine::printAllocationStacks(STDERR_FILENO);
        }
    }

    void run() {
        pthread_setname_np("geometry.engine");
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        if (engine::allocationCountingEnabled()) {
            engine::startCountingAllocations();
        }
        @autoreleasepool {
            runLoop = CFRunLoopGetCurrent();
            CFRunLoopSourceContext context{};
            context.info = this;
            context.perform = [](void* info) {
                @autoreleasepool {
                    static_cast<GeoEngine*>(info)->drainCommands();
                }
            };
            source = CFRunLoopSourceCreate(nullptr, 0, &context);
            CFRunLoopAddSource(runLoop, source, kCFRunLoopCommonModes);
            refineTimer = CFRunLoopTimerCreateWithHandler(nullptr, CFAbsoluteTimeGetCurrent() + 1e9,
                                                          1e9, 0, 0, ^(CFRunLoopTimerRef) {
                                                              @autoreleasepool {
                                                                  core->refinementDue();
                                                              }
                                                          });
            CFRunLoopAddTimer(runLoop, refineTimer, kCFRunLoopCommonModes);
            ready.store(true, std::memory_order_release);
            ready.notify_one();
            while (!stopping) {
                CFRunLoopRun();
            }
            CFRunLoopRemoveSource(runLoop, source, kCFRunLoopCommonModes);
            CFRelease(source);
            CFRunLoopTimerInvalidate(refineTimer);
            CFRelease(refineTimer);
        }
    }
};

const char* geo_engine_version(void) {
    static const std::string version(geo::about::version());
    return version.c_str();
}

const char* geo_citation(GeoCitationFormat format) {
    static const std::string text = geo::about::citationText();
    static const std::string bibtex = geo::about::citationBibtex();
    return format == GeoCitationBibTeX ? bibtex.c_str() : text.c_str();
}

bool geo_tag_picture(const uint8_t* png, size_t size, GeoPng* out) {
    *out = {};
    const std::vector<geo::u8> tagged = geo::about::taggedPicture({png, size});
    if (tagged.empty()) {
        return false;
    }
    out->bytes = static_cast<uint8_t*>(std::malloc(tagged.size()));
    if (out->bytes == nullptr) {
        return false;
    }
    std::memcpy(out->bytes, tagged.data(), tagged.size());
    out->size = tagged.size();
    return true;
}

void geo_png_free(GeoPng* png) {
    std::free(png->bytes);
    *png = {};
}

GeoEngine* geo_engine_create(const GeoEngineDescriptor* descriptor) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    std::unique_ptr<gpu::Renderer> renderer =
        device ? gpu::Renderer::create(device, descriptor->shader_library_path) : nullptr;
    if (!renderer) {
        return nullptr;
    }
    auto* engine = new GeoEngine;
    engine->device = device;
    engine->renderer = std::move(renderer);
    engine->core = std::make_unique<engine::Core>(*engine->renderer, *engine);
    engine->importPaths = {descriptor->import_helper_path, descriptor->cache_directory};
    engine->eventCallback = descriptor->event_callback;
    engine->eventContext = descriptor->event_context;

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    const int result = pthread_create(
        &engine->thread, &attributes,
        [](void* argument) -> void* {
            static_cast<GeoEngine*>(argument)->run();
            return nullptr;
        },
        engine);
    pthread_attr_destroy(&attributes);
    GEO_ASSERT(result == 0);
    engine->ready.wait(false, std::memory_order_acquire);
    return engine;
}

void geo_engine_destroy(GeoEngine* engine) {
    if (!engine) {
        return;
    }
    Command command{};
    command.kind = Command::Kind::Stop;
    engine->post(command);
    pthread_join(engine->thread, nullptr);
    delete engine;
}

void geo_engine_attach_layer(GeoEngine* engine, void* metal_layer) {
    Command command{};
    command.kind = Command::Kind::AttachLayer;
    command.layer = (__bridge_retained void*)(__bridge CAMetalLayer*)metal_layer;
    engine->post(command);
}

void geo_engine_resize(GeoEngine* engine, uint32_t width, uint32_t height, float scale) {
    Command command{};
    command.kind = Command::Kind::Resize;
    command.resize = {width, height, scale};
    engine->post(command);
}

void geo_engine_post_pointer(GeoEngine* engine, const GeoPointerEvent* event) {
    Command command{};
    command.kind = Command::Kind::Pointer;
    command.pointer = *event;
    engine->post(command);
}

void geo_engine_open_file(GeoEngine* engine, const char* path) {
    Command command{};
    command.kind = Command::Kind::OpenFile;
    command.path = strdup(path);
    engine->post(command);
}

void geo_engine_add_file(GeoEngine* engine, const char* path) {
    Command command{};
    command.kind = Command::Kind::AddFile;
    command.path = strdup(path);
    engine->post(command);
}

void geo_engine_close(GeoEngine* engine) {
    Command command{};
    command.kind = Command::Kind::Close;
    engine->post(command);
}

void geo_engine_set_annotations(GeoEngine* engine, const char* text, size_t length) {
    Command command{};
    command.kind = Command::Kind::SetAnnotations;
    command.text.bytes = static_cast<char*>(std::malloc(std::max<size_t>(length, 1)));
    if (command.text.bytes == nullptr) {
        return;
    }
    if (length != 0) {
        std::memcpy(command.text.bytes, text, length);
    }
    command.text.length = length;
    engine->post(command);
}

void geo_engine_clear_annotations(GeoEngine* engine, const char* id) {
    Command command{};
    command.kind = Command::Kind::ClearAnnotations;
    command.path = strdup(id != nullptr ? id : "");
    engine->post(command);
}

namespace {

// Posts an owner's document, a drawing's or an appearance's, copied.
void postOwned(GeoEngine* engine, Command::Kind kind, const char* owner, uint32_t request,
               const char* text, size_t length) {
    Command command{};
    command.kind = kind;
    command.drawing.owner = strdup(owner != nullptr ? owner : "");
    command.drawing.bytes = static_cast<char*>(std::malloc(std::max<size_t>(length, 1)));
    if (command.drawing.owner == nullptr || command.drawing.bytes == nullptr) {
        std::free(command.drawing.owner);
        std::free(command.drawing.bytes);
        return;
    }
    if (length != 0) {
        std::memcpy(command.drawing.bytes, text, length);
    }
    command.drawing.length = length;
    command.drawing.request = request;
    engine->post(command);
}

void postClear(GeoEngine* engine, Command::Kind kind, const char* owner, const char* id) {
    Command command{};
    command.kind = kind;
    command.clear.owner = strdup(owner != nullptr ? owner : "");
    command.clear.id = strdup(id != nullptr ? id : "");
    engine->post(command);
}

} // namespace

void geo_engine_set_drawing(GeoEngine* engine, const char* owner, uint32_t request,
                            const char* text, size_t length) {
    postOwned(engine, Command::Kind::SetDrawing, owner, request, text, length);
}

void geo_engine_clear_drawings(GeoEngine* engine, const char* owner, const char* id) {
    postClear(engine, Command::Kind::ClearDrawings, owner, id);
}

void geo_engine_set_appearance(GeoEngine* engine, const char* owner, uint32_t request,
                               const char* text, size_t length) {
    postOwned(engine, Command::Kind::SetAppearance, owner, request, text, length);
}

void geo_engine_clear_appearances(GeoEngine* engine, const char* owner, const char* id) {
    postClear(engine, Command::Kind::ClearAppearances, owner, id);
}

void geo_engine_set_hooks(GeoEngine* engine, uint32_t hooks) {
    Command command{};
    command.kind = Command::Kind::SetHooks;
    command.reports = hooks;
    engine->post(command);
}

void geo_engine_answer_hook(GeoEngine* engine, const char* owner, uint32_t ask, const char* text,
                            size_t length) {
    postOwned(engine, Command::Kind::AnswerHook, owner, ask, text, length);
}

void geo_engine_focus(GeoEngine* engine, const char* layer, const char* item) {
    Command command{};
    command.kind = Command::Kind::Focus;
    command.focus.layer = strdup(layer != nullptr ? layer : "");
    command.focus.item = strdup(item != nullptr ? item : "");
    engine->post(command);
}

void geo_engine_hover_item(GeoEngine* engine, const char* layer, const char* item) {
    Command command{};
    command.kind = Command::Kind::HoverItem;
    command.focus.layer = strdup(layer != nullptr ? layer : "");
    command.focus.item = strdup(item != nullptr ? item : "");
    engine->post(command);
}

void geo_engine_focus_step(GeoEngine* engine, int32_t step) {
    Command command{};
    command.kind = Command::Kind::FocusStep;
    command.step = step;
    engine->post(command);
}

void geo_engine_focus_place(GeoEngine* engine, uint32_t place) {
    Command command{};
    command.kind = Command::Kind::FocusPlace;
    command.step = i32(std::min<uint32_t>(place, INT32_MAX));
    engine->post(command);
}

void geo_engine_set_focus_context(GeoEngine* engine, GeoFocusContext context) {
    Command command{};
    command.kind = Command::Kind::SetFocusContext;
    command.context = context;
    engine->post(command);
}

void geo_engine_show_annotations(GeoEngine* engine, const char* id, bool shown) {
    Command command{};
    command.kind = Command::Kind::ShowAnnotations;
    command.showLayer.id = strdup(id != nullptr ? id : "");
    command.showLayer.shown = shown;
    engine->post(command);
}

uint32_t geo_tone_swatch(GeoStyle style, uint32_t tone) {
    return tone < render::kToneCount ? render::toneTable(render::StyleName(style)).swatches[tone]
                                     : 0;
}

void geo_engine_perform(GeoEngine* engine, GeoAction action) {
    Command command{};
    command.kind = Command::Kind::Action;
    command.action = action;
    engine->post(command);
}

void geo_engine_set_selection_mode(GeoEngine* engine, GeoSelectionMode mode) {
    Command command{};
    command.kind = Command::Kind::SetMode;
    command.mode = mode;
    engine->post(command);
}

void geo_engine_set_tool(GeoEngine* engine, GeoTool tool) {
    Command command{};
    command.kind = Command::Kind::SetTool;
    command.tool = tool;
    engine->post(command);
}

void geo_engine_select_node(GeoEngine* engine, uint32_t document, uint32_t node, bool extend) {
    Command command{};
    command.kind = Command::Kind::SelectNode;
    command.node = {document, node, extend, GeoNodeHide};
    engine->post(command);
}

void geo_engine_node_action(GeoEngine* engine, uint32_t document, uint32_t node,
                            GeoNodeAction action) {
    Command command{};
    command.kind = Command::Kind::NodeAction;
    command.node = {document, node, false, action};
    engine->post(command);
}

static_assert(u32(model::NodeVisibility::Hidden) == GeoNodeHidden &&
              u32(model::NodeVisibility::Ghosted) == GeoNodeGhosted &&
              u32(model::NodeVisibility::Mixed) == GeoNodeMixed);

GeoNodeState geo_engine_node_state(GeoEngine* engine, uint32_t document, uint32_t node) {
    std::lock_guard lock(engine->nodeStateMutex);
    if (document >= engine->publishedNodeStates.size() ||
        node >= engine->publishedNodeStates[document].size()) {
        return GeoNodeShown;
    }
    return GeoNodeState(engine->publishedNodeStates[document][node]);
}

void geo_engine_hover_node(GeoEngine* engine, uint32_t document, uint32_t node) {
    Command command{};
    command.kind = Command::Kind::HoverNode;
    command.node = {document, node, false, GeoNodeHide};
    engine->post(command);
}

void geo_engine_set_style_data(GeoEngine* engine, const char* json, size_t length) {
    postOwned(engine, Command::Kind::SetStyleData, "", 0, json, json != nullptr ? length : 0);
}

void geo_engine_set_look(GeoEngine* engine, const GeoLook* look) {
    Command command{};
    command.kind = Command::Kind::SetLook;
    command.look = *look;
    engine->post(command);
}

void geo_engine_set_triangles(GeoEngine* engine, bool shown) {
    Command command{};
    command.kind = Command::Kind::SetTriangles;
    command.shown = shown;
    engine->post(command);
}

GeoMouseSettings geo_default_mouse_settings(void) {
    GeoMouseSettings settings{};
    const auto defaults = nav::defaultMouseBindings();
    for (const nav::MouseBinding& b : defaults) {
        const u32 button = b.button == nav::Button::Left     ? GeoButtonLeft
                           : b.button == nav::Button::Right  ? GeoButtonRight
                           : b.button == nav::Button::Middle ? GeoButtonMiddle
                                                             : GeoButtonNone;
        settings.bindings[settings.binding_count++] = {button, b.modifiers, GeoGesture(b.gesture)};
    }
    settings.zoom_toward_pointer = true;
    settings.invert_wheel = false;
    settings.zoom_speed = 1.0f;
    return settings;
}

void geo_engine_set_mouse(GeoEngine* engine, const GeoMouseSettings* settings) {
    Command command{};
    command.kind = Command::Kind::SetMouse;
    command.mouse = *settings;
    engine->post(command);
}

void geo_engine_set_section(GeoEngine* engine, const GeoSection* section) {
    Command command{};
    command.kind = Command::Kind::SetSection;
    command.section = *section;
    engine->post(command);
}

void geo_engine_set_section_planes(GeoEngine* engine, const GeoPlane* planes, uint32_t count) {
    Command command{};
    command.kind = Command::Kind::SetSectionPlanes;
    count = planes != nullptr ? std::min<u32>(count, kMaxSectionPlanes) : 0;
    command.planes.planes = static_cast<GeoPlane*>(std::malloc(sizeof(GeoPlane) * (count + 1)));
    if (command.planes.planes == nullptr) {
        return;
    }
    std::copy(planes, planes + count, command.planes.planes);
    command.planes.count = count;
    engine->post(command);
}

void geo_engine_set_view_insets(GeoEngine* engine, float left, float top, float right,
                                float bottom) {
    Command command{};
    command.kind = Command::Kind::SetInsets;
    command.insets = {left, top, right, bottom};
    engine->post(command);
}

void geo_engine_set_detail(GeoEngine* engine, float width, float left, float top, float right,
                           float bottom) {
    Command command{};
    command.kind = Command::Kind::SetDetail;
    command.detail = {width, {left, top, right, bottom}};
    engine->post(command);
}

void geo_engine_set_detail_folded(GeoEngine* engine, bool folded) {
    Command command{};
    command.kind = Command::Kind::SetDetailFolded;
    command.shown = folded;
    engine->post(command);
}

bool geo_engine_detail(GeoEngine* engine, GeoPanel* panel) {
    std::lock_guard lock(engine->detailMutex);
    engine->readDetailItems = engine->detailItems;
    engine->readDetailText = engine->detailText;
    *panel = {engine->readDetailItems.data(), u32(engine->readDetailItems.size()),
              engine->readDetailText.data(), u32(engine->readDetailText.size()),
              engine->detailHeight};
    return engine->detailShown;
}

const char* geo_engine_detail_facts(GeoEngine* engine) {
    std::lock_guard lock(engine->detailMutex);
    engine->readDetailFacts = engine->detailFacts;
    return engine->readDetailFacts.c_str();
}

void geo_engine_set_overlay_shown(GeoEngine* engine, bool shown) {
    Command command{};
    command.kind = Command::Kind::SetOverlay;
    command.shown = shown;
    engine->post(command);
}

void geo_engine_write_snapshot(GeoEngine* engine, const char* path) {
    Command command{};
    command.kind = Command::Kind::Snapshot;
    command.path = strdup(path);
    engine->post(command);
}

void geo_engine_write_picture(GeoEngine* engine, const char* path) {
    Command command{};
    command.kind = Command::Kind::Picture;
    command.path = strdup(path);
    engine->post(command);
}

uint32_t geo_engine_swatch(GeoEngine* engine, uint32_t document, uint32_t occurrence) {
    std::lock_guard lock(engine->swatchMutex);
    if (document >= engine->swatchBases.size()) {
        return 0;
    }
    const u64 global = u64(engine->swatchBases[document]) + occurrence;
    return global < engine->publishedSwatches.size() ? engine->publishedSwatches[global] : 0;
}

void geo_engine_set_covered(GeoEngine* engine, bool covered) {
    Command command{};
    command.kind = Command::Kind::SetCovered;
    command.shown = covered;
    engine->post(command);
}

void geo_engine_request_frame(GeoEngine* engine) {
    Command command{};
    command.kind = Command::Kind::RequestFrame;
    engine->post(command);
}

void geo_engine_report_latency(GeoEngine* engine) { engine->latency.report(); }

GeoModel* geo_engine_copy_model(GeoEngine* engine, uint32_t document) {
    std::lock_guard lock(engine->modelsMutex);
    if (document >= engine->publishedModels.size() || !engine->publishedModels[document]) {
        return nullptr;
    }
    auto* model = new GeoModel;
    model->segment = engine->publishedModels[document];
    return model;
}

void geo_model_release(GeoModel* model) { delete model; }

uint32_t geo_model_node_count(const GeoModel* model) {
    return uint32_t(model->segment->view().nodes.size());
}

const GeoNode* geo_model_nodes(const GeoModel* model) {
    static_assert(sizeof(GeoNode) == sizeof(format::NodeRecord));
    return reinterpret_cast<const GeoNode*>(model->segment->view().nodes.data());
}

const char* geo_model_names(const GeoModel* model) { return model->segment->view().strings.data(); }

uint32_t geo_model_search(GeoModel* model, const char* query, uint32_t* results,
                          uint32_t capacity) {
    if (!model->names) {
        model->names = std::make_unique<model::NameIndex>(model->segment->view());
    }
    return model->names->search(query, std::span(results, capacity));
}

void geo_trace_memory(const char* label) {
    if (!traceEnabled()) {
        return;
    }
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    std::fprintf(stderr, "trace: %-28s footprint %7.1f MB, peak %7.1f MB\n", label,
                 double(info.phys_footprint) / 1e6, double(info.ledger_phys_footprint_peak) / 1e6);
}

void geo_engine_ask(GeoEngine* engine, uint32_t ask, GeoQuestion question, double x, double y) {
    Command command{};
    command.kind = Command::Kind::Ask;
    command.ask = {ask, question, x, y};
    engine->post(command);
}

void geo_engine_query(GeoEngine* engine, uint32_t ask, const char* method, const char* params,
                      size_t length) {
    postOwned(engine, Command::Kind::Query, method, ask, params, length);
}

void geo_engine_set_hook_scopes(GeoEngine* engine, const char* json, size_t length) {
    Command command{};
    command.kind = Command::Kind::SetHookScopes;
    command.text.bytes = static_cast<char*>(std::malloc(std::max<size_t>(length, 1)));
    if (command.text.bytes == nullptr) {
        return;
    }
    if (length != 0) {
        std::memcpy(command.text.bytes, json, length);
    }
    command.text.length = length;
    engine->post(command);
}

void geo_engine_set_programs(GeoEngine* engine, const char* json, size_t length) {
    Command command{};
    command.kind = Command::Kind::SetPrograms;
    command.text.bytes = static_cast<char*>(std::malloc(std::max<size_t>(length, 1)));
    if (command.text.bytes == nullptr) {
        return;
    }
    if (length != 0) {
        std::memcpy(command.text.bytes, json, length);
    }
    command.text.length = length;
    engine->post(command);
}

void geo_engine_set_taken_keys(GeoEngine* engine, const char* keys) {
    Command command{};
    command.kind = Command::Kind::SetTakenKeys;
    command.path = strdup(keys != nullptr ? keys : "");
    engine->post(command);
}

void geo_engine_set_programs_width(GeoEngine* engine, float width) {
    Command command{};
    command.kind = Command::Kind::SetProgramsWidth;
    command.width = width;
    engine->post(command);
}

bool geo_engine_programs(GeoEngine* engine, GeoPanel* panel) {
    std::lock_guard lock(engine->programsMutex);
    engine->readProgramsItems = engine->programsItems;
    engine->readProgramsText = engine->programsText;
    *panel = {engine->readProgramsItems.data(), u32(engine->readProgramsItems.size()),
              engine->readProgramsText.data(), u32(engine->readProgramsText.size()),
              engine->programsHeight};
    return engine->programsShown;
}

void geo_engine_use_program(GeoEngine* engine, uint32_t target) {
    Command command{};
    command.kind = Command::Kind::UseProgram;
    command.target = target;
    engine->post(command);
}

void geo_engine_program_key(GeoEngine* engine, const char* key) {
    if (key == nullptr) {
        return;
    }
    Command command{};
    command.kind = Command::Kind::ProgramKey;
    command.path = strdup(key);
    engine->post(command);
}

void geo_engine_set_reports(GeoEngine* engine, uint32_t reports) {
    Command command{};
    command.kind = Command::Kind::SetReports;
    command.reports = reports;
    engine->post(command);
}

void geo_engine_set_camera(GeoEngine* engine, const GeoCamera* camera, bool fly) {
    if (camera == nullptr) {
        return;
    }
    Command command{};
    command.kind = Command::Kind::SetCamera;
    command.camera = {*camera, fly};
    engine->post(command);
}

void geo_engine_frame_box(GeoEngine* engine, const double min[3], const double max[3],
                          const double* from, bool fly, bool turn) {
    if (min == nullptr || max == nullptr) {
        return;
    }
    Command command{};
    command.kind = Command::Kind::FrameBox;
    FrameCommand& f = command.frame;
    std::copy(min, min + 3, f.min);
    std::copy(max, max + 3, f.max);
    f.hasFrom = from != nullptr;
    if (from != nullptr) {
        std::copy(from, from + 3, f.from);
    }
    f.fly = fly;
    f.turn = turn;
    engine->post(command);
}

void geo_engine_camera_back(GeoEngine* engine, bool fly) {
    Command command{};
    command.kind = Command::Kind::CameraBack;
    command.shown = fly;
    engine->post(command);
}

void geo_engine_present(GeoEngine* engine, const char* owner, const char* method, const char* json,
                        size_t length) {
    if (method == nullptr || (json == nullptr && length != 0)) {
        return;
    }
    std::string text = method;
    text += '\n';
    text.append(json != nullptr ? json : "", length);
    postOwned(engine, Command::Kind::Present, owner, 0, text.data(), text.size());
}

GeoSelectionSummary geo_engine_selection(GeoEngine* engine) {
    std::lock_guard lock(engine->summaryMutex);
    return engine->summary;
}

bool geo_engine_triangle(GeoEngine* engine, uint32_t index, GeoTriangleInfo* out) {
    std::lock_guard lock(engine->summaryMutex);
    if (index == GEO_HOVERED_TRIANGLE) {
        if (!engine->hoveredTriangle) {
            return false;
        }
        *out = *engine->hoveredTriangle;
        return true;
    }
    if (index >= engine->selectedTriangles.size()) {
        return false;
    }
    *out = engine->selectedTriangles[index];
    return true;
}

GeoEngineStats geo_engine_stats(const GeoEngine* engine) {
    return {engine->framesRendered.load(std::memory_order_relaxed),
            engine->lastFrameSeconds.load(std::memory_order_relaxed),
            engine->frameAllocations.load(std::memory_order_relaxed),
            engine->frameOwnAllocations.load(std::memory_order_relaxed),
            engine->publishedHover.load(std::memory_order_relaxed),
            engine->selectedCount.load(std::memory_order_relaxed),
            engine->hiddenCount.load(std::memory_order_relaxed),
            engine->renderer ? engine->renderer->meanGpuSeconds() : 0.0,
            engine->renderer ? engine->renderer->gpuPercentileSeconds(0.99) : 0.0};
}
