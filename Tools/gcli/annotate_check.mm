// gcli annotate-check: an annotation layer, or an extension's drawings, held, in every picture its
// users might see it in, to what GeometryView holds its own layers to (Docs/EXTENDING.md):
//
//   - every target, and every drawn item's frame, resolves, nothing is skipped, and every label's
//     characters can be drawn;
//   - in each picture, no pin, label or count lies over another or over the view cube or scale
//     bar, none leaves the view, no leader crosses another, and every pin on the view is drawn or
//     counted;
//   - in each picture, no label or dimension's value lies over a line, no value over the model's
//     outline or between its line and what it measures, and no dimension's arrows cross in a line
//     too short for them;
//   - turning round once, as a person turns the view, no label goes back and forth or moves more
//     than four times, and every frame of the turn is as clean;
//   - a focused item can be seen: its pin drawn alone, with its label, and what it names on the
//     view;
//   - each picture looks as the one approved, when a folder of approved pictures is given.
//
//   gcli annotate-check [<layer.json>] <model> [--drawings FILE] [--golden DIR [--approve]
//       [--layouts-only]] [--out DIR] [--json] [--directions iso,back] [--styles all]
//       [--projections ortho,perspective]
//       [--sizes 960x600,390x844] [--ratios 1,2] [--focus 12|all|none|id,...]
//       [--context quiet|glass|hidden] [--colour C] [--plain] [--shaders P] [--worker P]
//
// The model is a STEP or STL file, imported for the run, or a cache file. The drawings are a JSON
// list of draw.set params, as a session sends them (protocol-2.md, "Drawing"), or one alone; with
// them, the layer may be left out. The pictures are drawn as the live view draws: with the view
// cube and scale bar, unless --plain.
#include "annotate_check.h"

#include "render_command.h"

#include "base/json.h"
#include "base/types.h"
#include "engine.h"
#include "format/blob.h"
#include "import.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mach-o/dyld.h>
#include <map>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace geo::gcli {
namespace {

namespace fs = std::filesystem;

struct Direction {
    std::string name;
    double azimuth, elevation;
};

// The views named; any other is given as azimuth:elevation, in degrees.
constexpr std::pair<std::string_view, std::pair<double, double>> kDirections[] = {
    {"iso", {35.0, 25.0}}, {"back", {215.0, 25.0}}, {"front", {0.0, 0.0}},
    {"side", {90.0, 0.0}}, {"top", {0.0, 89.0}},
};

constexpr const char* kStyles[] = {"illustration", "metal",     "clay",
                                   "blueprint",    "technical", "studio"};

struct Size {
    u32 width, height; // points
};

struct Options {
    std::string layerPath, model, golden, out, shaders, worker, colour, drawingsPath;
    bool approve = false, json = false, overlay = true;
    bool layoutsOnly = false; // keeps and compares the labels' layouts alone, not the pictures
    std::vector<Direction> directions;
    std::vector<u32> styles;
    std::vector<bool> perspective;
    std::vector<Size> sizes;
    std::vector<u32> ratios;
    std::string focus = "12";
    GeoFocusContext context = GeoFocusQuiet;
};

std::vector<std::string_view> commaList(std::string_view text) {
    std::vector<std::string_view> out;
    for (auto part : std::views::split(text, ',')) {
        const std::string_view word(part.begin(), part.end());
        if (!word.empty()) {
            out.push_back(word);
        }
    }
    return out;
}

std::optional<double> number(std::string_view text) {
    const std::string copy(text);
    char* end = nullptr;
    const double value = std::strtod(copy.c_str(), &end);
    return end != copy.c_str() && *end == '\0' && std::isfinite(value) ? std::optional(value)
                                                                       : std::nullopt;
}

// Reads the flags. Returns false, with the reason, on one it doesn't know or a bad value.
bool parseOptions(int argc, const char** argv, Options& o, std::string& error) {
    std::vector<std::string_view> positional;
    std::string_view directions = "iso,back", styles = "all", projections = "ortho,perspective",
                     sizes = "960x600,390x844", ratios = "1,2";
    for (int i = 2; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (!flag.starts_with("--")) {
            positional.push_back(flag);
            continue;
        }
        if (flag == "--approve") {
            o.approve = true;
            continue;
        }
        if (flag == "--json") {
            o.json = true;
            continue;
        }
        if (flag == "--layouts-only") {
            o.layoutsOnly = true;
            continue;
        }
        if (flag == "--plain") {
            o.overlay = false;
            continue;
        }
        if (i + 1 >= argc) {
            error = std::string(flag) + " needs a value";
            return false;
        }
        const std::string_view value = argv[++i];
        if (flag == "--golden") {
            o.golden = value;
        } else if (flag == "--drawings") {
            o.drawingsPath = value;
        } else if (flag == "--out") {
            o.out = value;
        } else if (flag == "--shaders") {
            o.shaders = value;
        } else if (flag == "--worker") {
            o.worker = value;
        } else if (flag == "--colour" || flag == "--color") {
            o.colour = value;
        } else if (flag == "--directions") {
            directions = value;
        } else if (flag == "--styles") {
            styles = value;
        } else if (flag == "--projections") {
            projections = value;
        } else if (flag == "--sizes") {
            sizes = value;
        } else if (flag == "--ratios") {
            ratios = value;
        } else if (flag == "--focus") {
            o.focus = value;
        } else if (flag == "--context") {
            const std::array<std::string_view, 3> names{"quiet", "glass", "hidden"};
            const auto at = std::ranges::find(names, value);
            if (at == names.end()) {
                error = "--context takes quiet, glass or hidden";
                return false;
            }
            o.context = GeoFocusContext(at - names.begin());
        } else {
            error = "unknown flag " + std::string(flag);
            return false;
        }
    }
    if (positional.size() == 1 && !o.drawingsPath.empty()) {
        o.model = positional[0];
    } else if (positional.size() == 2) {
        o.layerPath = positional[0];
        o.model = positional[1];
    } else {
        error = "give a layer and a model, or a model and --drawings";
        return false;
    }
    if (o.approve && o.golden.empty()) {
        error = "--approve needs --golden DIR, the folder to keep the approved pictures in";
        return false;
    }
    for (const std::string_view word : commaList(directions)) {
        const auto named =
            std::ranges::find(kDirections, word, [](const auto& d) { return d.first; });
        if (named != std::end(kDirections)) {
            o.directions.push_back({std::string(word), named->second.first, named->second.second});
            continue;
        }
        const usize colon = word.find(':');
        const std::optional<double> az = number(word.substr(0, colon)),
                                    el = colon == word.npos ? std::nullopt
                                                            : number(word.substr(colon + 1));
        if (!az || !el || std::abs(*el) > 89.0) {
            error = "a direction is iso, back, front, side or top, or azimuth:elevation in "
                    "degrees, the elevation within 89 of level";
            return false;
        }
        o.directions.push_back({std::format("az{}el{}", *az, *el), *az, *el});
    }
    for (const std::string_view word : commaList(styles)) {
        if (word == "all") {
            for (u32 s = 0; s < std::size(kStyles); ++s) {
                o.styles.push_back(s);
            }
            continue;
        }
        const auto named = std::ranges::find(kStyles, word);
        if (named == std::end(kStyles)) {
            error = "a style is all, illustration, metal, clay, blueprint, technical or studio";
            return false;
        }
        o.styles.push_back(u32(named - std::begin(kStyles)));
    }
    for (const std::string_view word : commaList(projections)) {
        if (word != "ortho" && word != "perspective") {
            error = "a projection is ortho or perspective";
            return false;
        }
        o.perspective.push_back(word == "perspective");
    }
    for (const std::string_view word : commaList(sizes)) {
        const usize x = word.find('x');
        const std::optional<double> w = number(word.substr(0, x)),
                                    h = x == word.npos ? std::nullopt : number(word.substr(x + 1));
        if (!w || !h || *w < 64 || *h < 64 || *w > 4096 || *h > 4096) {
            error = "a size is WIDTHxHEIGHT in points, each 64 to 4096";
            return false;
        }
        o.sizes.push_back({u32(*w), u32(*h)});
    }
    for (const std::string_view word : commaList(ratios)) {
        const std::optional<double> r = number(word);
        if (!r || *r < 1 || *r > 3 || *r != std::floor(*r)) {
            error = "a pixel ratio is 1, 2 or 3";
            return false;
        }
        o.ratios.push_back(u32(*r));
    }
    if (o.directions.empty() || o.styles.empty() || o.perspective.empty() || o.sizes.empty() ||
        o.ratios.empty()) {
        error = "the matrix is empty";
        return false;
    }
    return true;
}

std::string executableDirectory() {
    char path[4096];
    u32 size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0) {
        return ".";
    }
    std::error_code code;
    const fs::path real = fs::canonical(path, code);
    return (code ? fs::path(path) : real).parent_path().string();
}

// A file beside gcli: in a bundle, in the same folder; in a build, in its target's.
std::string besideGcli(std::string_view flat, std::string_view built) {
    const fs::path here = executableDirectory();
    std::error_code code;
    if (fs::exists(here / flat, code)) {
        return (here / flat).string();
    }
    return (here.parent_path() / built).string();
}

bool readFile(const std::string& path, std::vector<u8>& bytes) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// The model's cache file: the file itself if it is one, else imported into a temporary one, which
// `temporary` is set for.
bool cacheFor(const Options& o, std::string& blob, bool& temporary, std::string& error) {
    std::vector<u8> bytes;
    if (!readFile(o.model, bytes) || bytes.empty()) {
        error = "could not read " + o.model;
        return false;
    }
    if (bytes.size() >= format::kMagic.size() &&
        std::memcmp(bytes.data(), format::kMagic.data(), format::kMagic.size()) == 0) {
        blob = o.model;
        temporary = false;
        return true;
    }
    std::error_code code;
    std::string path =
        (fs::temp_directory_path(code) / "geometryview-check-XXXXXX.geoblob").string();
    const int fd = mkstemps(path.data(), int(std::strlen(".geoblob")));
    if (fd < 0) {
        error = "could not make a temporary cache file";
        return false;
    }
    blob = path;
    temporary = true;
    bool ok = false;
    if (import::looksLikeStep(bytes)) {
        import::StepOptions step;
        step.workerPath = o.worker.empty() ? besideGcli("geometryview-occt-worker",
                                                        "Import/geometryview-occt-worker")
                                           : o.worker;
        const int source = open(o.model.c_str(), O_RDONLY);
        step.sourceFd = source;
        import::StepStats stats;
        ok = import::importStep(bytes, fd, nullptr, step, stats, error);
        if (source >= 0) {
            close(source);
        }
    } else {
        import::ImportResult result;
        ok = import::importMesh(bytes, fd, nullptr, result, error);
    }
    close(fd);
    if (!ok) {
        error = o.model + ": " + error;
    }
    return ok;
}

// The ids of the layer's items, in order; none if it can't be read, which its report says.
std::vector<std::string> itemIds(const std::string& layer) {
    json::Value document;
    std::string error;
    std::vector<std::string> ids;
    if (json::parse(layer, document, error)) {
        for (const json::Value& item : document["items"].items()) {
            if (item["id"].isString()) {
                ids.push_back(item["id"].asString());
            }
        }
    }
    return ids;
}

// A name that is safe as a file name: letters, digits, dot, dash and underscore kept.
std::string fileSafe(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_'
                   ? c
                   : '_';
    }
    return out.substr(0, 80);
}

// BGRX pixels of a PNG, opaque, or nothing if it cannot be read.
std::vector<u8> readPng(const std::string& path, u32& width, u32& height) {
    NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
    if (source == nullptr) {
        return {};
    }
    CGImageRef image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
    CFRelease(source);
    if (image == nullptr) {
        return {};
    }
    width = u32(CGImageGetWidth(image));
    height = u32(CGImageGetHeight(image));
    std::vector<u8> pixels(usize(width) * height * 4);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context =
        CGBitmapContextCreate(pixels.data(), width, height, 8, usize(width) * 4, space,
                              kCGBitmapByteOrder32Little | u32(kCGImageAlphaNoneSkipFirst));
    CGContextDrawImage(context, CGRectMake(0, 0, width, height), image);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    CGImageRelease(image);
    return pixels;
}

bool writePng(const std::string& path, const std::vector<u8>& pixels, u32 width, u32 height) {
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context =
        CGBitmapContextCreate(const_cast<u8*>(pixels.data()), width, height, 8, usize(width) * 4,
                              space, kCGBitmapByteOrder32Little | u32(kCGImageAlphaNoneSkipFirst));
    CGImageRef image = CGBitmapContextCreateImage(context);
    NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
    CGImageDestinationRef destination =
        CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
    bool written = false;
    if (destination != nullptr) {
        CGImageDestinationAddImage(destination, image, nullptr);
        written = CGImageDestinationFinalize(destination);
        CFRelease(destination);
    }
    CGImageRelease(image);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    return written;
}

// As GeometryView's own golden pictures are compared (Tests/unit/golden_test.mm): the mean channel
// difference under 1 level, and under half a percent of pixels with a channel 12 levels off.
constexpr double kMeanLimit = 1.0, kChangedLimit = 0.005;
constexpr int kChangedLevels = 12;

struct Difference {
    double mean = 0.0, changed = 0.0;
    bool same() const { return mean < kMeanLimit && changed < kChangedLimit; }
};

// Compares two pictures the same size, and draws where they differ: the approved one faint, what
// changed in red.
Difference compare(const std::vector<u8>& a, const std::vector<u8>& b, std::vector<u8>& marked) {
    Difference d;
    const usize pixels = a.size() / 4;
    marked.assign(a.size(), 255);
    u64 total = 0, changed = 0;
    for (usize p = 0; p < pixels; ++p) {
        int worst = 0;
        for (usize c = 0; c < 3; ++c) {
            const int delta = std::abs(int(a[p * 4 + c]) - int(b[p * 4 + c]));
            total += u64(delta);
            worst = std::max(worst, delta);
        }
        const bool off = worst > kChangedLevels;
        changed += off ? 1 : 0;
        const u8 grey = u8(191 + (int(b[p * 4]) + int(b[p * 4 + 1]) + int(b[p * 4 + 2])) / 12);
        marked[p * 4 + 0] = off ? 40 : grey;  // blue
        marked[p * 4 + 1] = off ? 40 : grey;  // green
        marked[p * 4 + 2] = off ? 230 : grey; // red
    }
    d.mean = double(total) / double(pixels * 3);
    d.changed = double(changed) / double(pixels);
    return d;
}

// One picture of the matrix.
struct Cell {
    std::string name;
    GeoRenderOptions options = geo_default_render_options();
    std::string focus;
    // What it found wrong, each said in a few words; none when it passed.
    std::vector<std::string> problems;
    json::Value layout; // what the picture measured of its labels
    std::optional<Difference> difference;
};

std::vector<Cell> matrix(const Options& o, const std::vector<std::string>& focused) {
    std::vector<Cell> cells;
    std::optional<GeoColorMode> colour;
    if (!o.colour.empty()) {
        const char* names[] = {"material", "parts", "mono", "file"};
        for (int i = 0; i < 4; ++i) {
            colour = o.colour == names[i] ? std::optional(GeoColorMode(i)) : colour;
        }
    }
    const auto base = [&](u32 style, bool perspective, Size size, u32 ratio) {
        GeoRenderOptions options = geo_default_render_options();
        options.width = size.width * ratio;
        options.height = size.height * ratio;
        options.pixels_per_point = float(ratio);
        options.perspective = perspective;
        options.overlay = o.overlay;
        options.look.style = GeoStyle(style);
        options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
        if (colour) {
            options.look.color_mode = *colour;
        }
        options.check_layout = GeoLayoutCheckLayout;
        return options;
    };
    for (const Direction& direction : o.directions) {
        for (const bool perspective : o.perspective) {
            for (const Size size : o.sizes) {
                for (const u32 ratio : o.ratios) {
                    for (const u32 style : o.styles) {
                        Cell cell;
                        cell.name = std::format(
                            "{}-{}-{}-{}x{}@{}x", direction.name, kStyles[style],
                            perspective ? "perspective" : "ortho", size.width, size.height, ratio);
                        cell.options = base(style, perspective, size, ratio);
                        cell.options.azimuth_degrees = direction.azimuth;
                        cell.options.elevation_degrees = direction.elevation;
                        // The turn doesn't depend on the style: measured in the first.
                        if (style == o.styles.front()) {
                            cell.options.check_layout = GeoLayoutCheckSteadiness;
                        }
                        cells.push_back(std::move(cell));
                    }
                }
            }
        }
    }
    // Each item focused, at each size, as the first of the rest gives.
    for (const std::string& id : focused) {
        for (const Size size : o.sizes) {
            Cell cell;
            cell.name = std::format("focus-{}-{}x{}", fileSafe(id), size.width, size.height);
            cell.options = base(o.styles.front(), o.perspective.front(), size, o.ratios.back());
            cell.options.azimuth_degrees = o.directions.front().azimuth;
            cell.options.elevation_degrees = o.directions.front().elevation;
            cell.options.focus_context = o.context;
            cell.focus = id;
            cells.push_back(std::move(cell));
        }
    }
    return cells;
}

// What the layer's report says is wrong with it as a whole.
std::vector<std::string> reportProblems(const json::Value& report) {
    std::vector<std::string> out;
    if (report["refused"].isString()) {
        out.push_back("the layer was refused: " + report["refused"].asString());
        return out;
    }
    const json::Value& targets = report["targets"];
    for (const char* status : {"missing", "ambiguous", "stale", "unsupported"}) {
        if (const double n = targets[status].asNumber(); n > 0) {
            out.push_back(std::format("{} target{} {}", n, n == 1 ? "" : "s", status));
        }
    }
    if (report["stale"].asBool()) {
        out.push_back("the layer was made for another version of the model");
    }
    if (const usize n = report["skipped"].size(); n > 0) {
        out.push_back(
            std::format("{} thing{} skipped as the layer was read", n, n == 1 ? "" : "s"));
    }
    if (const usize n = report["missingGlyphs"].size(); n > 0) {
        out.push_back(std::format("{} label{} with characters drawn as ?", n, n == 1 ? "" : "s"));
    }
    return out;
}

// What the drawings' reports say is wrong with them: items whose frame didn't resolve, items
// skipped as they were read, and text with characters drawn as question marks.
std::vector<std::string> drawingProblems(const json::Value& reports) {
    std::vector<std::string> out;
    for (const json::Value& d : reports.items()) {
        const std::string id = d["drawing"].isString() ? d["drawing"].asString() : "?";
        const std::pair<const char*, const char*> lists[] = {
            {"problems", "whose frame didn't resolve"},
            {"skipped", "skipped as it was read"},
            {"missingGlyphs", "with characters drawn as ?"}};
        for (const auto& [key, words] : lists) {
            if (const usize n = d[key].size(); n > 0) {
                out.push_back(
                    std::format("drawing {}: {} item{} {}", id, n, n == 1 ? "" : "s", words));
            }
        }
    }
    return out;
}

// What one picture's measure of its labels says is wrong.
void layoutProblems(Cell& cell) {
    const json::Value& l = cell.layout;
    const std::pair<const char*, const char*> counts[] = {
        {"overlaps", "overlapping"},
        {"outside", "outside the view or over its cube"},
        {"crossings", "crossing leaders"},
        {"missing", "pins left out"},
        {"stray", "pins off the view drawn"},
        {"crowded", "dimensions' values left out for want of room"},
        {"crossedArrows", "dimensions whose arrows cross, their line too short for them"},
        {"valuesInside", "dimensions' values between their line and what they measure"},
        {"valuesOverStrokes", "dimensions' values over a line"},
        {"valuesOverOutline", "dimensions' values over the model's outline"},
        {"labelsOverStrokes", "labels over a line"}};
    for (const auto& [key, words] : counts) {
        if (const double n = l[key].asNumber(); n > 0) {
            cell.problems.push_back(std::format("{} {}", n, words));
        }
    }
    const json::Value& s = l["steadiness"];
    if (s.isObject()) {
        if (const double n = s["backAndForth"].asNumber(); n > 0) {
            cell.problems.push_back(
                std::format("turning, {} label{} went back and forth", n, n == 1 ? "" : "s"));
        }
        if (const double n = s["mostMoves"].asNumber(); n > 4) {
            cell.problems.push_back(std::format("turning, a label moved {} times", n));
        }
        if (const double n = s["unclean"].asNumber(); n > 0) {
            cell.problems.push_back(
                std::format("turning, {} of {} frames not clean", n, s["frames"].asNumber()));
        }
    }
    const json::Value& f = l["focus"];
    if (!cell.focus.empty() && f.isObject() && !f["seen"].asBool()) {
        if (f["pinned"].asBool() && !f["shown"].asBool()) {
            cell.problems.push_back("the focused item's pin or label isn't shown");
        } else if (const double n = f["valuesLeftOut"].asNumber(); n > 0) {
            cell.problems.push_back(std::format("{} of the focused item's values left out", n));
        } else {
            cell.problems.push_back(std::format("only {:.0f}% of the focused item is on the view",
                                                f["onView"].asNumber() * 100.0));
        }
    }
}

int usage(const std::string& error) {
    if (!error.empty()) {
        std::println(stderr, "gcli annotate-check: {}", error);
    }
    std::println(stderr,
                 "usage: gcli annotate-check [<layer.json>] <model> [--drawings FILE] [--golden "
                 "DIR [--approve] [--layouts-only]] [--out DIR] [--json] [--directions iso,back] "
                 "[--styles all] "
                 "[--projections ortho,perspective] [--sizes 960x600,390x844] [--ratios 1,2] "
                 "[--focus 12|all|none|id,...] [--context quiet|glass|hidden] [--colour C] "
                 "[--plain] [--shaders P] [--worker P]");
    return 2;
}

} // namespace

int annotateCheckCommand(int argc, const char** argv) {
    Options o;
    std::string error;
    if (!parseOptions(argc, argv, o, error)) {
        return usage(error);
    }
    std::string layer, drawings;
    if (!o.layerPath.empty()) {
        std::vector<u8> bytes;
        if (!readFile(o.layerPath, bytes)) {
            return usage("could not read " + o.layerPath);
        }
        layer.assign(bytes.begin(), bytes.end());
    }
    if (!o.drawingsPath.empty()) {
        std::vector<u8> bytes;
        if (!readFile(o.drawingsPath, bytes)) {
            return usage("could not read " + o.drawingsPath);
        }
        drawings.assign(bytes.begin(), bytes.end());
        json::Value given;
        std::string why;
        if (!json::parse(drawings, given, why) || !(given.isArray() || given.isObject())) {
            return usage(o.drawingsPath + " is not a list of draw.set params, or one: " + why);
        }
        if (given.isObject()) {
            drawings = "[" + drawings + "]";
        }
    }
    const auto start = std::chrono::steady_clock::now();
    std::string blob;
    bool temporary = false;
    if (!cacheFor(o, blob, temporary, error)) {
        std::println(stderr, "{}", error);
        if (temporary) {
            unlink(blob.c_str());
        }
        return 1;
    }

    // The items to focus.
    const std::vector<std::string> ids = itemIds(layer);
    std::vector<std::string> focused;
    if (o.focus == "all") {
        focused = ids;
    } else if (const std::optional<double> n = number(o.focus); n && *n >= 0) {
        focused.assign(ids.begin(), ids.begin() + std::min(ids.size(), usize(*n)));
    } else if (o.focus != "none") {
        for (const std::string_view id : commaList(o.focus)) {
            focused.emplace_back(id);
        }
    }
    if (layer.empty() && !focused.empty()) {
        if (temporary) {
            unlink(blob.c_str());
        }
        return usage("--focus focuses a layer's items: give a layer");
    }

    std::error_code code;
    const fs::path out = o.out.empty()
                             ? fs::temp_directory_path(code) / "geometryview-annotate-check"
                             : fs::path(o.out);
    fs::create_directories(out, code);
    if (!o.golden.empty() && o.approve) {
        fs::create_directories(o.golden, code);
    }
    const std::string shaders =
        o.shaders.empty() ? besideGcli("default.metallib", "shaders/default.metallib") : o.shaders;
    GeoThumbnailer* thumbnailer = geo_thumbnailer_create(shaders.c_str());
    if (thumbnailer == nullptr) {
        if (temporary) {
            unlink(blob.c_str());
        }
        return 1;
    }

    // The approved pictures' label layouts, by name: kept beside them, one line each.
    const fs::path approvedLayouts = fs::path(o.golden) / "approved.json";
    std::map<std::string, std::string> layouts;
    if (!o.golden.empty()) {
        std::vector<u8> bytes;
        json::Value kept;
        std::string why;
        if (readFile(approvedLayouts.string(), bytes) &&
            json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                        kept, why)) {
            for (const auto& [name, value] : kept.members()) {
                layouts[name] = value["layout"].isString() ? value["layout"].asString() : "";
            }
        }
    }

    std::vector<Cell> cells = matrix(o, focused);
    json::Value report, drawingReports;
    bool reported = false, drawingsReported = false;
    usize failed = 0, compared = 0, approved = 0;
    for (Cell& cell : cells)
        @autoreleasepool {
            cell.options.annotations = layer.empty() ? nullptr : layer.data();
            cell.options.annotations_length = layer.size();
            cell.options.drawings = drawings.empty() ? nullptr : drawings.data();
            cell.options.drawings_length = drawings.size();
            cell.options.focus = cell.focus.empty() ? nullptr : cell.focus.c_str();
            cell.options.pack_meshes = packMeshesInProcess;
            GeoThumbnail picture{};
            char message[512] = {};
            const std::string png = (out / (cell.name + ".png")).string();
            if (!geo_thumbnailer_render(thumbnailer, blob.c_str(), &cell.options, &picture, message,
                                        sizeof(message))) {
                cell.problems.emplace_back(message);
            } else if (!geo_thumbnail_write_png(&picture, png.c_str())) {
                cell.problems.push_back("could not write " + png);
            } else {
                std::string why;
                if (!reported && picture.annotation_report != nullptr &&
                    json::parse(picture.annotation_report, report, why)) {
                    reported = report.isObject(); // "null" is no report, which fails below
                }
                if (!drawingsReported && picture.drawing_report != nullptr &&
                    json::parse(picture.drawing_report, drawingReports, why)) {
                    drawingsReported = drawingReports.isArray();
                }
                if (picture.layout_report != nullptr) {
                    json::parse(picture.layout_report, cell.layout, why);
                }
                layoutProblems(cell);
                if (!o.golden.empty()) {
                    const fs::path approvedPng = fs::path(o.golden) / (cell.name + ".png");
                    const std::string hash =
                        cell.layout["hash"].isString() ? cell.layout["hash"].asString() : "";
                    if (o.approve) {
                        if (!o.layoutsOnly) {
                            fs::copy_file(png, approvedPng, fs::copy_options::overwrite_existing,
                                          code);
                        }
                        approved += code ? 0 : 1;
                        layouts[cell.name] = hash;
                    } else {
                        // The labels, exactly: a label changed by a few letters changes too few
                        // pixels for the picture's tolerance, which allows for the GPU.
                        const auto kept = layouts.find(cell.name);
                        if (kept == layouts.end()) {
                            cell.problems.push_back("no approved layout (--approve keeps these)");
                        } else if (kept->second != hash) {
                            cell.problems.push_back(
                                "its labels are laid out differently from the approved picture's");
                        }
                        u32 w = 0, h = 0, gw = 0, gh = 0;
                        const std::vector<u8> drawn =
                            o.layoutsOnly ? std::vector<u8>{} : readPng(png, w, h);
                        const std::vector<u8> wanted = o.layoutsOnly
                                                           ? std::vector<u8>{}
                                                           : readPng(approvedPng.string(), gw, gh);
                        if (o.layoutsOnly) {
                            compared += kept != layouts.end() ? 1 : 0; // the layout alone, above
                        } else if (wanted.empty()) {
                            cell.problems.push_back("no approved picture (--approve keeps these)");
                        } else if (w != gw || h != gh) {
                            cell.problems.push_back(std::format(
                                "the approved picture is {}x{}, not {}x{}", gw, gh, w, h));
                        } else {
                            std::vector<u8> marked;
                            cell.difference = compare(drawn, wanted, marked);
                            ++compared;
                            if (!cell.difference->same()) {
                                cell.problems.push_back(std::format(
                                    "looks different from the approved picture: {:.2f} levels on "
                                    "average, {:.2f}% of pixels",
                                    cell.difference->mean, cell.difference->changed * 100.0));
                            }
                            if (!cell.problems.empty()) {
                                writePng((out / (cell.name + ".diff.png")).string(), marked, w, h);
                            }
                        }
                    }
                }
            }
            geo_thumbnail_free(&picture);
            failed += cell.problems.empty() ? 0 : 1;
        }
    geo_thumbnailer_destroy(thumbnailer);
    if (temporary) {
        unlink(blob.c_str());
    }
    if (o.approve) {
        std::ofstream file(approvedLayouts, std::ios::trunc);
        file << "{\n";
        usize n = 0;
        for (const auto& [name, hash] : layouts) {
            file << std::format("  \"{}\": {{\"layout\": \"{}\"}}{}\n", name, hash,
                                ++n < layouts.size() ? "," : "");
        }
        file << "}\n";
    }

    std::vector<std::string> whole;
    if (!layer.empty()) {
        whole = reported ? reportProblems(report)
                         : std::vector<std::string>{"the layer was not reported on"};
    }
    if (!drawings.empty()) {
        const std::vector<std::string> drawn =
            drawingsReported ? drawingProblems(drawingReports)
                             : std::vector<std::string>{"the drawings were not reported on"};
        whole.insert(whole.end(), drawn.begin(), drawn.end());
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const bool passed = failed == 0 && whole.empty();
    if (o.json) {
        json::Value result = json::Value::object();
        result.set("passed", passed);
        result.set("pictures", u64(cells.size()));
        result.set("failed", u64(failed));
        result.set("compared", u64(compared));
        result.set("approved", u64(approved));
        result.set("out", out.string());
        result.set("seconds", std::round(seconds * 10.0) / 10.0);
        json::Value problems = json::Value::array();
        for (const std::string& p : whole) {
            problems.push(p);
        }
        result.set("problems", problems);
        result.set("report", report);
        if (!drawings.empty()) {
            result.set("drawings", drawingReports);
        }
        json::Value list = json::Value::array();
        for (const Cell& cell : cells) {
            json::Value c = json::Value::object();
            c.set("name", cell.name);
            c.set("passed", cell.problems.empty());
            json::Value p = json::Value::array();
            for (const std::string& problem : cell.problems) {
                p.push(problem);
            }
            c.set("problems", p);
            c.set("layout", cell.layout);
            if (cell.difference) {
                json::Value d = json::Value::object();
                d.set("mean", cell.difference->mean);
                d.set("changed", cell.difference->changed);
                c.set("difference", d);
            }
            list.push(c);
        }
        result.set("cells", list);
        std::println("{}", result.write());
        return passed ? 0 : 1;
    }
    for (const Cell& cell : cells) {
        if (cell.problems.empty()) {
            std::println("ok    {}", cell.name);
            continue;
        }
        std::print("FAIL  {}:", cell.name);
        for (usize i = 0; i < cell.problems.size(); ++i) {
            std::print("{} {}", i == 0 ? "" : ";", cell.problems[i]);
        }
        std::println("");
    }
    if (!layer.empty()) {
        const json::Value& targets = report["targets"];
        std::println("layer {}: {} items, {} targets resolved{}",
                     report["layer"].isString() ? report["layer"].asString() : o.layerPath,
                     report["items"].asNumber(), targets["ok"].asNumber(),
                     whole.empty() ? ", nothing skipped, every character drawn" : "");
    }
    for (const json::Value& d : drawingReports.items()) {
        std::println("drawing {}: {} items, {} drawn",
                     d["drawing"].isString() ? d["drawing"].asString() : "?", d["items"].asNumber(),
                     d["drawn"].asNumber());
    }
    for (const std::string& p : whole) {
        std::println("FAIL  {}", p.starts_with("drawing") ? p : "the layer: " + p);
    }
    std::println("{} pictures ({} focused), {} failed; {} in {:.1f} s; pictures in {}",
                 cells.size(), focused.size() * o.sizes.size(), failed,
                 o.golden.empty() ? std::string("no approved pictures given")
                 : o.approve      ? std::format("{} approved into {}", approved, o.golden)
                                  : std::format("{} compared with {}", compared, o.golden),
                 seconds, out.string());
    if (!focused.empty() && focused.size() < ids.size()) {
        std::println("focused the first {} of {} items; --focus all focuses every one",
                     focused.size(), ids.size());
    }
    return passed ? 0 : 1;
}

} // namespace geo::gcli
