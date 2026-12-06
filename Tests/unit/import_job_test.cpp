#include "ipc/import_job.h"

#include "drive_fixture.h"
#include "format/blob.h"

#define XXH_INLINE_ALL
#include "base/xxhash.h"
#include "scene/facts.h"

#include <chrono>
#include <cstdlib>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <sys/stat.h>
#include <thread>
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

namespace {

// Puts the paths under `folder` on a network volume for as long as it lives.
struct NetworkFolder {
    explicit NetworkFolder(const fs::path& folder) {
        fs::create_directories(folder);
        setenv("GEOMETRYVIEW_NETWORK_PATHS", folder.c_str(), 1);
    }
    ~NetworkFolder() { unsetenv("GEOMETRYVIEW_NETWORK_PATHS"); }
};

// A helper that notes each run in `runs`, then does `then`.
std::string countingHelper(const Workspace& workspace, const char* then) {
    const fs::path script = workspace.root / "counting.sh";
    std::ofstream(script) << std::format("#!/bin/sh\necho run >> '{}'\n{}\n",
                                         (workspace.root / "runs").string(), then);
    fs::permissions(script, fs::perms::owner_all);
    return script.string();
}

usize runsOf(const Workspace& workspace) {
    std::ifstream runs(workspace.root / "runs");
    usize count = 0;
    for (std::string line; std::getline(runs, line);) {
        ++count;
    }
    return count;
}

// Gives a file a new inode, as mounting its volume again does, keeping its size and time.
void remount(const std::string& path) {
    struct stat info{};
    REQUIRE(stat(path.c_str(), &info) == 0);
    const std::string moved = path + ".moved";
    fs::copy_file(path, moved);
    fs::remove(path);
    fs::rename(moved, path);
    const timespec times[2] = {info.st_atimespec, info.st_mtimespec};
    REQUIRE(utimensat(AT_FDCWD, path.c_str(), times, 0) == 0);
    struct stat after{};
    REQUIRE(stat(path.c_str(), &after) == 0);
    REQUIRE(after.st_ino != info.st_ino);
}

} // namespace

TEST_CASE("a file on a network volume keeps its cache when the volume is mounted again") {
    Workspace workspace;
    const std::string local = workspace.write("local.stl", kTriangle);
    fs::create_directories(workspace.root / "net");
    const std::string shared = (workspace.root / "net" / "shared.stl").string();
    std::ofstream(shared) << kTriangle;
    std::string error;

    // A local file's key is as it always was, so it changes with the file's inode.
    const std::string localBefore = cachePathFor(local, workspace.paths, error);
    remount(local);
    CHECK(cachePathFor(local, workspace.paths, error) != localBefore);

    const NetworkFolder network(workspace.root / "net");
    struct stat info{};
    REQUIRE(stat(shared.c_str(), &info) == 0);
    const std::string identity = std::format(
        "{}|net|test|{}|{}.{}|{}|m{}", shared, i64(info.st_size), i64(info.st_mtimespec.tv_sec),
        i64(info.st_mtimespec.tv_nsec), format::kVersion, format::kMeshImportRevision);
    const std::string expected = std::format("{}/{:016x}.geoblob", workspace.paths.cacheDirectory,
                                             XXH3_64bits(identity.data(), identity.size()));
    CHECK(cachePathFor(shared, workspace.paths, error) == expected);
    remount(shared);
    CHECK(cachePathFor(shared, workspace.paths, error) == expected);
    // Edited, it is a new file.
    std::ofstream(shared, std::ios::app) << "\n";
    CHECK(cachePathFor(shared, workspace.paths, error) != expected);
}

TEST_CASE("a file on a network volume imports from a copy that is gone afterwards") {
    Workspace workspace;
    const NetworkFolder network(workspace.root / "net");
    const std::string shared = (workspace.root / "net" / "shared.stl").string();
    std::ofstream(shared) << kTriangle;
    const ImportOutcome outcome = importFile(shared, workspace.paths);
    REQUIRE_MESSAGE(outcome.ok, outcome.message);
    CHECK(workspace.cacheEntries() == 1); // the cache file alone
    Collector again;
    CHECK(geo::ipc::importFile(shared, workspace.paths, again).fromCache);
}

TEST_CASE("a network file's helper that says nothing for too long is stopped and tried again") {
    Workspace workspace;
    workspace.paths.helperSilenceSeconds = 1.0; // long enough for the shell to note its run
    workspace.paths.retrySeconds = {0.01, 0.01};
    // A local file's helper has no limit: one silent for longer still ends on its own.
    workspace.paths.helper = countingHelper(workspace, "sleep 2; kill -SEGV $$");
    const std::string local = workspace.write("local.stl", kTriangle);
    ImportOutcome outcome = importFile(local, workspace.paths);
    CHECK_FALSE(outcome.transient);
    CHECK(outcome.message == "The import helper stopped unexpectedly. This file may be damaged.");
    CHECK(runsOf(workspace) == 1);

    workspace.paths.helper = countingHelper(workspace, "exec sleep 30");
    const NetworkFolder network(workspace.root / "net");
    const std::string shared = (workspace.root / "net" / "shared.stl").string();
    std::ofstream(shared) << kTriangle;
    outcome = importFile(shared, workspace.paths);
    CHECK(outcome.message.starts_with("The import helper said nothing for"));
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.transient);
    CHECK(runsOf(workspace) == 1 + 3);
    CHECK(workspace.cacheEntries() == 0);
}

TEST_CASE("a network file whose pages could not be read is tried again; a local one is damaged") {
    Workspace workspace;
    workspace.paths.helper = countingHelper(workspace, "kill -BUS $$");
    workspace.paths.retrySeconds = {0.01, 0.01};
    workspace.paths.networkCopyBytes = 0; // read where it is, as a file past the limit is
    const std::string local = workspace.write("local.stl", kTriangle);
    ImportOutcome outcome = importFile(local, workspace.paths);
    CHECK_FALSE(outcome.transient);
    CHECK(outcome.message == "The import helper stopped unexpectedly. This file may be damaged.");
    CHECK(runsOf(workspace) == 1);

    const NetworkFolder network(workspace.root / "net");
    const std::string shared = (workspace.root / "net" / "shared.stl").string();
    std::ofstream(shared) << kTriangle;
    outcome = importFile(shared, workspace.paths);
    CHECK(outcome.transient);
    CHECK(outcome.message == "This file could not be read from its network volume.");
    CHECK(runsOf(workspace) == 1 + 3);
}

TEST_CASE("cancelling while an import waits to be tried again ends it at once") {
    Workspace workspace;
    workspace.paths.helper = countingHelper(workspace, "exec sleep 30");
    workspace.paths.helperSilenceSeconds = 1.5;
    workspace.paths.retrySeconds = {30.0, 30.0};
    const NetworkFolder network(workspace.root / "net");
    const std::string shared = (workspace.root / "net" / "shared.stl").string();
    std::ofstream(shared) << kTriangle;
    ImportCancel cancel;
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(3000)); // in the first wait
        cancel.cancel();
    });
    Collector collector;
    const auto started = std::chrono::steady_clock::now();
    const ImportOutcome outcome = geo::ipc::importFile(shared, workspace.paths, collector, &cancel);
    canceller.join();
    CHECK(outcome.message == "The import was cancelled.");
    CHECK_FALSE(outcome.transient);
    // Well before the 30 s wait was over, and never run again. (A machine busy enough can stop
    // the helper before its shell notes the run, so this is at most one.)
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
    CHECK(runsOf(workspace) <= 1);
}

TEST_CASE("a cache file's lock is beside it, and goes with its entry") {
    CHECK(lockPathFor("/c/0123.geoblob") == "/c/0123.geoblob.lock");
}
