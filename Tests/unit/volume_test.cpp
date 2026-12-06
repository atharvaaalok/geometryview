// Which volume a file is on: local or network, found in the mount table without asking a server.
#include "ipc/volume.h"

#include <cerrno>
#include <cstdlib>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace geo;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path root;
    Folder() {
        char pattern[] = "/tmp/geovolumeXXXXXX";
        REQUIRE(mkdtemp(pattern) != nullptr);
        root = fs::canonical(pattern);
        std::ofstream(root / "part.stl") << "solid\nendsolid\n";
    }
    ~Folder() { fs::remove_all(root); }
};

} // namespace

TEST_CASE("a file on this Mac's disk is on a local volume, as statfs says") {
    unsetenv("GEOMETRYVIEW_NETWORK_PATHS");
    const Folder folder;
    const std::string file = (folder.root / "part.stl").string();
    const std::optional<ipc::Volume> volume = ipc::volumeOf(file);
    REQUIRE(volume);
    struct statfs info{};
    REQUIRE(statfs(file.c_str(), &info) == 0);
    CHECK(volume->network == ((info.f_flags & MNT_LOCAL) == 0));
    CHECK_FALSE(volume->network);
    CHECK(volume->source.empty());
    // A device's own file system is local too, and found by its device number.
    const std::optional<ipc::Volume> devices = ipc::volumeOf("/dev/null");
    REQUIRE(devices);
    CHECK_FALSE(devices->network);
    CHECK_FALSE(ipc::volumeOf((folder.root / "missing.stl").string()));
}

TEST_CASE("folders named for tests are on a network volume, and only what is inside them") {
    const Folder folder;
    fs::create_directories(folder.root / "net" / "deep");
    fs::create_directories(folder.root / "network");
    std::ofstream(folder.root / "net" / "deep" / "a.step") << "x";
    std::ofstream(folder.root / "network" / "b.step") << "x";
    const std::string other = "/nowhere/else";
    setenv("GEOMETRYVIEW_NETWORK_PATHS",
           (other + ":" + (folder.root / "net").string() + "/").c_str(), 1);
    const std::optional<ipc::Volume> inside =
        ipc::volumeOf((folder.root / "net" / "deep" / "a.step").string());
    const std::optional<ipc::Volume> beside =
        ipc::volumeOf((folder.root / "network" / "b.step").string());
    const std::optional<ipc::Volume> itself = ipc::volumeOf((folder.root / "net").string());
    unsetenv("GEOMETRYVIEW_NETWORK_PATHS");
    REQUIRE(inside);
    CHECK(inside->network);
    CHECK(inside->source == "test");
    REQUIRE(itself);
    CHECK(itself->network);
    REQUIRE(beside);
    CHECK_FALSE(beside->network); // a name that starts the same is not inside
}

TEST_CASE("a read that may work later is told from one that won't") {
    for (const int error : {EIO, ETIMEDOUT, ESTALE, EAGAIN, ENETDOWN, ECONNRESET, EHOSTDOWN}) {
        CHECK(ipc::isTransient(error));
    }
    for (const int error : {0, ENOENT, EACCES, EISDIR, EINVAL, ENOMEM}) {
        CHECK_FALSE(ipc::isTransient(error));
    }
}
