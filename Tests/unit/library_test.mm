// The gallery's library through its C interface: a folder scanned, its files imported and drawn
// by the engine's thumbnailer, and its listing kept.
#include "library.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#if defined(GEO_TEST_SHADER_LIBRARY)

namespace fs = std::filesystem;

namespace {

struct Seen {
    std::mutex mutex;
    std::map<std::string, GeoFacts> facts;
    std::map<std::string, std::string> names;
    std::map<std::string, GeoPicture> pictures;
    std::map<std::string, std::string> pngs;
    std::vector<std::string> failures;
    std::vector<std::pair<uint32_t, GeoPicture>> turns; // a turntable's frames, as told
    std::vector<std::string> turnPngs;
    std::map<std::string, GeoPicture> details;
};

void receive(void* context, const GeoLibraryEvent* event) {
    Seen& seen = *static_cast<Seen*>(context);
    std::lock_guard lock(seen.mutex);
    switch (event->kind) {
    case GeoLibraryFacts:
        seen.facts[event->path] = event->facts;
        seen.names[event->path] = event->facts.name;
        break;
    case GeoLibraryPicture:
        seen.pictures[event->path] = event->picture;
        seen.pngs[event->path] = event->picture.png_path;
        break;
    case GeoLibraryFailed:
        seen.failures.push_back(event->path);
        break;
    case GeoLibraryProgress:
        break;
    case GeoLibraryDetail:
        seen.details[event->path] = event->picture;
        break;
    case GeoLibraryTurnFrame:
        CHECK(event->total == 4);
        seen.turns.push_back({event->done, event->picture});
        seen.turnPngs.push_back(event->picture.png_path);
        break;
    }
}

struct Entries {
    std::vector<std::string> paths;
    std::vector<bool> folders;
};

bool collect(void* context, const GeoScanEntry* entries, uint32_t count) {
    Entries& out = *static_cast<Entries*>(context);
    for (uint32_t i = 0; i < count; ++i) {
        out.paths.push_back(entries[i].path);
        out.folders.push_back(entries[i].folder);
    }
    return true;
}

std::string triangleStl(double size) {
    return std::format("solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex {} 0 0\n"
                       "vertex 0 {} {}\nendloop\nendfacet\nendsolid t\n",
                       size, size, size);
}

} // namespace

TEST_CASE("a folder scanned, wanted and drawn through the library's C interface") {
    char pattern[] = "/tmp/geolibraryXXXXXX";
    REQUIRE(mkdtemp(pattern) != nullptr);
    const fs::path root = pattern;
    fs::create_directories(root / "parts" / "small");
    fs::create_directories(root / "cache");
    for (int i = 0; i < 3; ++i) {
        std::ofstream(root / "parts" / (i == 2 ? "small/c.stl" : std::format("p{}.stl", i)))
            << triangleStl(10.0 + i);
    }

    Seen seen;
    GeoLibraryDescriptor descriptor{};
    descriptor.shader_library_path = GEO_TEST_SHADER_LIBRARY;
    descriptor.import_helper_path = GEO_TEST_HELPER_PATH;
    const std::string cache = (root / "cache").string();
    descriptor.cache_directory = cache.c_str();
    descriptor.callback = receive;
    descriptor.context = &seen;
    GeoLibrary* library = geo_library_create(&descriptor);
    REQUIRE(library != nullptr);

    Entries entries;
    GeoScanSummary summary{};
    char error[256] = {};
    const std::string folder = (root / "parts").string();
    REQUIRE(geo_library_scan(library, folder.c_str(), collect, &entries, &summary, error,
                             sizeof(error)));
    CHECK(summary.files == 3);
    CHECK(summary.folders == 1);

    GeoPictureSpec spec{GeoStyleIllustration, GeoColorParts, 128, 2.0f, 0.5f, 1};
    geo_library_set_picture(library, &spec);
    std::vector<std::string> paths;
    std::vector<GeoLibraryWant> wants;
    for (size_t i = 0; i < entries.paths.size(); ++i) {
        if (!entries.folders[i]) {
            paths.push_back((root / "parts" / entries.paths[i]).string());
        }
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        wants.push_back({paths[i].c_str(), GeoBandVisible, double(i), 0, 0.0, 2});
    }
    geo_library_want(library, wants.data(), uint32_t(wants.size()));
    geo_library_wait_idle(library);

    CHECK(seen.failures.empty());
    for (const std::string& path : paths) {
        CAPTURE(path);
        REQUIRE(seen.facts.contains(path));
        CHECK_FALSE(seen.facts[path].estimated);
        CHECK(seen.facts[path].parts == 1);
        REQUIRE(seen.pictures.contains(path));
        const GeoPicture& picture = seen.pictures[path];
        CHECK(picture.width == 128);
        CHECK(picture.part_rect[2] > 0);
        CHECK(picture.first_color == 2); // one part: its folder's colour
        CHECK(fs::file_size(seen.pngs[path]) > 100);
    }
    const GeoLibraryStats stats = geo_library_stats(library);
    CHECK(stats.imports == 3);
    CHECK(stats.pictures == 3);

    // The listing is kept for next time.
    Entries kept;
    REQUIRE(geo_library_kept_listing(library, folder.c_str(), collect, &kept));
    CHECK(kept.paths == entries.paths);
    geo_library_destroy(library);
    fs::remove_all(root);
}

TEST_CASE("a folder listed first through the C interface; a failure is said, and never kept") {
    char pattern[] = "/tmp/geolibraryXXXXXX";
    REQUIRE(mkdtemp(pattern) != nullptr);
    const fs::path root = pattern;
    fs::create_directories(root / "cache");
    fs::create_directories(root / "lib" / "bearings" / "ball");
    fs::create_directories(root / "lib" / "anchors");
    fs::create_directories(root / "lib" / "shut");
    std::ofstream(root / "lib" / "bearings" / "ball" / "b.stl") << triangleStl(10.0);
    std::ofstream(root / "lib" / "anchors" / "a.stl") << triangleStl(10.0);
    std::ofstream(root / "lib" / "shut" / "s.stl") << triangleStl(10.0);
    fs::permissions(root / "lib" / "shut", fs::perms::none);

    GeoLibraryDescriptor descriptor{};
    descriptor.shader_library_path = GEO_TEST_SHADER_LIBRARY;
    descriptor.import_helper_path = GEO_TEST_HELPER_PATH;
    const std::string cache = (root / "cache").string();
    descriptor.cache_directory = cache.c_str();
    descriptor.callback = [](void*, const GeoLibraryEvent*) {};
    GeoLibrary* library = geo_library_create(&descriptor);
    REQUIRE(library != nullptr);

    struct Run {
        Entries entries;
        std::vector<bool> pending;
        std::vector<std::pair<std::string, size_t>> listed;
    } run;
    const GeoScanCallback collectRun = [](void* context, const GeoScanEntry* entries,
                                          uint32_t count) {
        Run& r = *static_cast<Run*>(context);
        for (uint32_t i = 0; i < count; ++i) {
            r.entries.paths.push_back(entries[i].path);
            r.entries.folders.push_back(entries[i].folder);
            r.pending.push_back(entries[i].pending);
        }
        return true;
    };
    const GeoScanListedCallback told = [](void* context, const char* folder) {
        Run& r = *static_cast<Run*>(context);
        r.listed.emplace_back(folder, r.entries.paths.size());
    };
    GeoScanSummary summary{};
    char error[256] = {};
    const std::string folder = (root / "lib").string();
    REQUIRE(geo_library_scan_from(library, folder.c_str(), "bearings/ball", collectRun, told, &run,
                                  &summary, error, sizeof(error)));
    CHECK(summary.files == 2);
    CHECK(summary.unreadable == 1);
    CHECK(std::string(error) == "shut: Permission denied");
    REQUIRE(run.listed.size() == 3);
    CHECK(run.listed[0].first == "bearings/ball");
    CHECK(run.listed[2].first == "");
    // By name first: the root's folders and the bearings' one.
    const size_t named = size_t(std::count(run.pending.begin(), run.pending.end(), true));
    CHECK(named == 4);
    for (size_t i = 0; i < named; ++i) {
        CHECK(run.pending[i]);
    }
    CHECK(run.entries.paths[named] == "bearings/ball/b.stl");
    // What is kept is the listing alone, without the names given first.
    Entries kept;
    REQUIRE(geo_library_kept_listing(library, folder.c_str(), collect, &kept));
    CHECK(kept.paths.size() == run.entries.paths.size() - named);
    fs::permissions(root / "lib" / "shut", fs::perms::owner_all);

    // A root that cannot be read: said, and nothing kept, so it is never shown as empty.
    const fs::path locked = root / "locked";
    fs::create_directories(locked / "inner");
    std::ofstream(locked / "inner" / "x.stl") << triangleStl(10.0);
    fs::permissions(locked, fs::perms::owner_write | fs::perms::owner_exec);
    Entries none;
    CHECK_FALSE(
        geo_library_scan(library, locked.c_str(), collect, &none, &summary, error, sizeof(error)));
    CHECK(std::string(error) == "This folder could not be read: Permission denied.");
    CHECK_FALSE(geo_library_kept_listing(library, locked.c_str(), collect, &none));
    fs::permissions(locked, fs::perms::owner_all);

    geo_library_destroy(library);
    fs::remove_all(root);
}

TEST_CASE("after a reset, files wanted again are told again from the caches, not imported") {
    char pattern[] = "/tmp/geolibraryXXXXXX";
    REQUIRE(mkdtemp(pattern) != nullptr);
    const fs::path root = pattern;
    fs::create_directories(root / "cache");
    std::vector<std::string> paths;
    for (int i = 0; i < 2; ++i) {
        paths.push_back((root / std::format("p{}.stl", i)).string());
        std::ofstream(paths.back()) << triangleStl(10.0 + i);
    }
    Seen seen;
    GeoLibraryDescriptor descriptor{};
    descriptor.shader_library_path = GEO_TEST_SHADER_LIBRARY;
    descriptor.import_helper_path = GEO_TEST_HELPER_PATH;
    const std::string cache = (root / "cache").string();
    descriptor.cache_directory = cache.c_str();
    descriptor.callback = receive;
    descriptor.context = &seen;
    GeoLibrary* library = geo_library_create(&descriptor);
    REQUIRE(library != nullptr);
    GeoPictureSpec spec{GeoStyleIllustration, GeoColorParts, 128, 2.0f, 0.5f, 1};
    geo_library_set_picture(library, &spec);
    std::vector<GeoLibraryWant> wants;
    for (const std::string& path : paths) {
        wants.push_back({path.c_str(), GeoBandVisible, 0.0, 0, 0.0, -1});
    }
    geo_library_want(library, wants.data(), uint32_t(wants.size()));
    geo_library_wait_idle(library);
    REQUIRE(seen.pictures.size() == 2);
    const GeoLibraryStats before = geo_library_stats(library);

    // Wanted again, as is: nothing is told, it has been.
    seen.facts.clear();
    seen.pictures.clear();
    geo_library_want(library, nullptr, 0);
    geo_library_want(library, wants.data(), uint32_t(wants.size()));
    geo_library_wait_idle(library);
    CHECK(seen.pictures.empty());

    // After a reset, as when the gallery shows another folder and comes back: told again.
    geo_library_reset(library);
    geo_library_want(library, wants.data(), uint32_t(wants.size()));
    geo_library_wait_idle(library);
    for (const std::string& path : paths) {
        CAPTURE(path);
        CHECK(seen.facts.contains(path));
        CHECK(seen.pictures.contains(path));
    }
    const GeoLibraryStats after = geo_library_stats(library);
    CHECK(after.imports == before.imports);   // from the caches
    CHECK(after.pictures == before.pictures); // nothing drawn again
    geo_library_destroy(library);
    fs::remove_all(root);
}

TEST_CASE("a part drawn large gets a detail picture, twice the pixels, kept and read back") {
    char pattern[] = "/tmp/geolibraryXXXXXX";
    REQUIRE(mkdtemp(pattern) != nullptr);
    const fs::path root = pattern;
    fs::create_directories(root / "cache");
    const std::string path = (root / "wedge.stl").string();
    std::ofstream(path) << triangleStl(20.0);
    Seen seen;
    GeoLibraryDescriptor descriptor{};
    descriptor.shader_library_path = GEO_TEST_SHADER_LIBRARY;
    descriptor.import_helper_path = GEO_TEST_HELPER_PATH;
    const std::string cache = (root / "cache").string();
    descriptor.cache_directory = cache.c_str();
    descriptor.callback = receive;
    descriptor.context = &seen;
    GeoLibrary* library = geo_library_create(&descriptor);
    REQUIRE(library != nullptr);
    // Supersampled, as the gallery draws them.
    GeoPictureSpec spec{GeoStyleIllustration, GeoColorParts, 128, 2.0f, 0.5f, 2};
    geo_library_set_picture(library, &spec);
    const GeoLibraryWant want{path.c_str(), GeoBandVisible, 0.0, 0, 0.0, -1};
    geo_library_want(library, &want, 1);
    geo_library_wait_idle(library);
    REQUIRE(seen.pictures.contains(path));
    CHECK(seen.pictures[path].width == 128);
    const GeoPicture& picture = seen.pictures[path];

    const char* paths[] = {path.c_str()};
    geo_library_detail(library, paths, 1);
    geo_library_wait_idle(library);
    REQUIRE(seen.details.contains(path));
    const GeoPicture& detail = seen.details[path];
    CHECK(detail.width == 256);
    // The same picture at twice the pixels: its part where the picture's is, twice as far in.
    CHECK(std::abs(double(detail.part_rect[0]) - 2.0 * picture.part_rect[0]) <= 3.0);
    CHECK(std::abs(double(detail.part_rect[2]) - 2.0 * picture.part_rect[2]) <= 3.0);
    CHECK(std::abs(detail.world_per_pixel * 2.0 - picture.world_per_pixel) <
          picture.world_per_pixel * 0.02);
    CHECK(geo_library_stats(library).pictures == 2);

    // No longer drawn large, then again: read back, not drawn.
    seen.details.clear();
    geo_library_detail(library, nullptr, 0);
    geo_library_detail(library, paths, 1);
    geo_library_wait_idle(library);
    CHECK(seen.details.contains(path));
    CHECK(geo_library_stats(library).pictures == 2);
    geo_library_destroy(library);
    fs::remove_all(root);
}

TEST_CASE("Peek's turntable: a part turned at one scale, drawn once, then read back") {
    char pattern[] = "/tmp/geolibraryXXXXXX";
    REQUIRE(mkdtemp(pattern) != nullptr);
    const fs::path root = pattern;
    fs::create_directories(root / "cache");
    const std::string path = (root / "wedge.stl").string();
    std::ofstream(path) << triangleStl(20.0);

    Seen seen;
    GeoLibraryDescriptor descriptor{};
    descriptor.shader_library_path = GEO_TEST_SHADER_LIBRARY;
    descriptor.import_helper_path = GEO_TEST_HELPER_PATH;
    const std::string cache = (root / "cache").string();
    descriptor.cache_directory = cache.c_str();
    descriptor.callback = receive;
    descriptor.context = &seen;
    GeoLibrary* library = geo_library_create(&descriptor);
    REQUIRE(library != nullptr);
    GeoPictureSpec spec{GeoStyleIllustration, GeoColorParts, 128, 2.0f, 0.5f, 1};
    geo_library_set_picture(library, &spec);
    const GeoLibraryWant want{path.c_str(), GeoBandVisible, 0.0, 0, 0.0, -1};
    geo_library_want(library, &want, 1);
    geo_library_wait_idle(library);
    REQUIRE(seen.pictures.contains(path));

    geo_library_turn(library, path.c_str(), 4, 96);
    geo_library_wait_idle(library);
    REQUIRE(seen.turns.size() == 4);
    for (uint32_t i = 0; i < 4; ++i) {
        CAPTURE(i);
        CHECK(seen.turns[i].first == i); // in order
        CHECK(seen.turns[i].second.width == 96);
        // One scale for every turn, so the part does not grow and shrink as it turns.
        CHECK(seen.turns[i].second.world_per_pixel == seen.turns[0].second.world_per_pixel);
        CHECK(fs::file_size(seen.turnPngs[i]) > 100);
    }
    // Each frame its own picture, the triangle seen from another side.
    CHECK(seen.turnPngs[0] != seen.turnPngs[1]);
    CHECK(seen.turns[0].second.ink_rect[2] != seen.turns[1].second.ink_rect[2]);
    CHECK(geo_library_stats(library).pictures == 1 + 4);

    // Asked again: read back, nothing drawn.
    geo_library_turn(library, nullptr, 0, 0);
    seen.turns.clear();
    seen.turnPngs.clear();
    geo_library_turn(library, path.c_str(), 4, 96);
    geo_library_wait_idle(library);
    CHECK(seen.turns.size() == 4);
    CHECK(geo_library_stats(library).pictures == 1 + 4);
    geo_library_destroy(library);
    fs::remove_all(root);
}

#endif
