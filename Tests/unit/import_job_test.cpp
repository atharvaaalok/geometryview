#include "ipc/import_job.h"

#include "drive_fixture.h"
#include "format/blob.h"

#define XXH_INLINE_ALL
#include "base/xxhash.h"
#include "scene/facts.h"

#include <cstdlib>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace geo;
using namespace geo::ipc;
namespace fs = std::filesystem;

namespace {

constexpr const char* kTriangle = "solid s\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\nendsolid s\n";

// Keeps what the import reported.
struct Collector final : ImportListener {
    std::vector<std::shared_ptr<scene::Segment>> segments;
    usize progressCalls = 0;

    void segmentReady(std::shared_ptr<scene::Segment> segment) override {
        segments.push_back(std::move(segment));
    }
    void progress(u32, u32) override { ++progressCalls; }
    void warning(const std::string&) override {}
};

ImportOutcome importFile(const std::string& source, const ImportPaths& paths) {
    Collector collector;
    return geo::ipc::importFile(source, paths, collector);
}

// A temporary directory holding a source file and a cache.
struct Workspace {
    fs::path root;
    ImportPaths paths;

    Workspace() {
        char pattern[] = "/tmp/geoimportXXXXXX";
        REQUIRE(mkdtemp(pattern) != nullptr);
        root = pattern;
        fs::create_directory(root / "cache");
        paths = {GEO_TEST_HELPER_PATH, (root / "cache").string()};
    }

    ~Workspace() { fs::remove_all(root); }

    std::string write(const char* name, const char* contents) const {
        const fs::path path = root / name;
        std::ofstream(path) << contents;
        return path.string();
    }

    usize cacheEntries() const {
        return usize(std::distance(fs::directory_iterator(root / "cache"), {}));
    }
};

} // namespace

TEST_CASE("importing through the helper produces a valid cache file") {
    Workspace workspace;
    const ImportOutcome outcome =
        importFile(workspace.write("part.stl", kTriangle), workspace.paths);
    REQUIRE_MESSAGE(outcome.ok, outcome.message);
    CHECK(fs::file_size(outcome.blobPath) > 0);
    CHECK(workspace.cacheEntries() == 1);
}

TEST_CASE("a miss and a hit deliver the same segments") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    Collector miss, hit;
    const ImportOutcome first = geo::ipc::importFile(source, workspace.paths, miss);
    const ImportOutcome second = geo::ipc::importFile(source, workspace.paths, hit);
    REQUIRE(first.ok);
    REQUIRE(second.ok);
    CHECK_FALSE(first.fromCache);
    CHECK(second.fromCache);
    REQUIRE(miss.segments.size() == 2);
    REQUIRE(hit.segments.size() == 2);
    for (usize i = 0; i < miss.segments.size(); ++i) {
        CHECK(miss.segments[i]->size() == hit.segments[i]->size());
    }
}

TEST_CASE("a damaged cache file is replaced") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    const ImportOutcome first = importFile(source, workspace.paths);
    REQUIRE(first.ok);
    {
        std::fstream file(first.blobPath, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(0);
        file << "broken";
    }
    const ImportOutcome second = importFile(source, workspace.paths);
    REQUIRE(second.ok);
    CHECK_FALSE(second.fromCache);
}

TEST_CASE("a second import of the same file reuses the cache") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    const ImportOutcome first = importFile(source, workspace.paths);
    REQUIRE(first.ok);
    struct stat written{};
    REQUIRE(stat(first.blobPath.c_str(), &written) == 0);
    const ImportOutcome second = importFile(source, workspace.paths);
    REQUIRE(second.ok);
    CHECK(second.fromCache);
    CHECK(second.blobPath == first.blobPath);
    // The same file, not rewritten; a hit only touches it, to record the use for eviction.
    struct stat reused{};
    REQUIRE(stat(second.blobPath.c_str(), &reused) == 0);
    CHECK(reused.st_ino == written.st_ino);
    CHECK(reused.st_size == written.st_size);
}

TEST_CASE("editing a file gives it a new cache entry") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    const ImportOutcome first = importFile(source, workspace.paths);
    workspace.write("part.stl", "solid s\nvertex 0 0 0\nvertex 2 0 0\nvertex 0 2 0\nendsolid s\n");
    const ImportOutcome second = importFile(source, workspace.paths);
    REQUIRE(second.ok);
    CHECK(second.blobPath != first.blobPath);
}

TEST_CASE("a bad file reports the helper's message and leaves no cache behind") {
    Workspace workspace;
    const ImportOutcome outcome =
        importFile(workspace.write("bad.stl", "not an stl"), workspace.paths);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.message == "This does not look like an STL file.");
    CHECK(workspace.cacheEntries() == 0);
}

TEST_CASE("a missing file reports that it could not be found") {
    Workspace workspace;
    const ImportOutcome outcome =
        importFile((workspace.root / "nope.stl").string(), workspace.paths);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.message == "This file could not be found.");
}

TEST_CASE("a crashing helper is reported and leaves no cache behind") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    const fs::path crasher = workspace.root / "crash.sh";
    std::ofstream(crasher) << "#!/bin/sh\nkill -SEGV $$\n";
    fs::permissions(crasher, fs::perms::owner_all);
    workspace.paths.helper = crasher.string();

    const ImportOutcome outcome = importFile(source, workspace.paths);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.message == "The import helper stopped unexpectedly. This file may be damaged.");
    CHECK(workspace.cacheEntries() == 0);
}

TEST_CASE("a helper that cannot start is reported") {
    Workspace workspace;
    const std::string source = workspace.write("part.stl", kTriangle);
    workspace.paths.helper = (workspace.root / "missing-helper").string();
    const ImportOutcome outcome = importFile(source, workspace.paths);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.message.starts_with("The import helper could not start"));
    CHECK(workspace.cacheEntries() == 0);
}

TEST_CASE("a structure pass reads a STEP file's model alone, and caches nothing") {
    Workspace workspace;
    const std::string source = workspace.write("drive.step", test::driveStep().c_str());
    CHECK_FALSE(isCached(source, workspace.paths));
    Collector collector;
    const ImportOutcome outcome = readStructure(source, workspace.paths, collector);
    REQUIRE_MESSAGE(outcome.ok, outcome.message);
    CHECK(outcome.blobPath.empty());
    CHECK(workspace.cacheEntries() == 0);
    // The model, with nothing to draw yet.
    const scene::Facts facts = scene::measure(collector.segments);
    CHECK(facts.estimated);
    CHECK(facts.bodies == 6);
    CHECK(facts.name == "drive");
    for (const auto& segment : collector.segments) {
        CHECK(segment->view().definitions.empty());
    }
    CHECK_FALSE(isCached(source, workspace.paths));
}

TEST_CASE("a structure pass refuses a mesh, which has none apart from its geometry") {
    Workspace workspace;
    Collector collector;
    const ImportOutcome outcome =
        readStructure(workspace.write("part.stl", kTriangle), workspace.paths, collector);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.message.starts_with("A mesh has no structure"));
    CHECK(workspace.cacheEntries() == 0);
}

#ifdef GEO_TEST_WORKER_PATH
TEST_CASE("an import can be held to fewer OCCT workers") {
    Workspace workspace;
    const std::string source = workspace.write("drive.step", test::driveStep().c_str());
    Collector collector;
    ImportOptions options;
    options.workers = 1;
    const ImportOutcome outcome =
        geo::ipc::importFile(source, workspace.paths, collector, nullptr, options);
    REQUIRE_MESSAGE(outcome.ok, outcome.message);
    CHECK(isCached(source, workspace.paths));
    CHECK_FALSE(scene::measure(collector.segments).estimated);
}
#endif

// A new mesh revision imports every STL file again, and no STEP file: their keys are as before.
TEST_CASE("an STL file's cache key carries the mesh import's revision; a STEP file's does not") {
    Workspace workspace;
    const auto expected = [&](const std::string& path, bool mesh) {
        struct stat info{};
        REQUIRE(stat(path.c_str(), &info) == 0);
        std::string identity = std::format(
            "{}|{}|{}|{}|{}.{}|{}", path, u64(info.st_dev), u64(info.st_ino), i64(info.st_size),
            i64(info.st_mtimespec.tv_sec), i64(info.st_mtimespec.tv_nsec), format::kVersion);
        if (mesh) {
            identity += std::format("|m{}", format::kMeshImportRevision);
        }
        return std::format("{}/{:016x}.geoblob", workspace.paths.cacheDirectory,
                           XXH3_64bits(identity.data(), identity.size()));
    };
    std::string error;
    const std::string step = workspace.write("gear.step", "ISO-10303-21;");
    CHECK(cachePathFor(step, workspace.paths, error) == expected(step, false));
    for (const char* name : {"tri.stl", "TRI.STL"}) {
        const std::string stl = workspace.write(name, kTriangle);
        CHECK(cachePathFor(stl, workspace.paths, error) == expected(stl, true));
        CHECK(cachePathFor(stl, workspace.paths, error) != expected(stl, false));
    }
}
