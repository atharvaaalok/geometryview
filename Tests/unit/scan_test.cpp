// The gallery's scan: every STEP and STL file under a folder, in batches, bounded.
#include "base/time.h"
#include "library/scan.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace geo;
using library::ScanEntry;
namespace fs = std::filesystem;

namespace {

struct Tree {
    fs::path root;
    Tree() {
        char pattern[] = "/tmp/geoscanXXXXXX";
        REQUIRE(mkdtemp(pattern) != nullptr);
        root = pattern;
    }
    ~Tree() { fs::remove_all(root); }
    void file(const std::string& path, usize bytes = 10) const {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path) << std::string(bytes, 'x');
    }
    void folder(const std::string& path) const { fs::create_directories(root / path); }
};

std::vector<ScanEntry> scanAll(const Tree& tree, library::ScanResult& result,
                               const library::ScanLimits& limits = {}) {
    std::vector<ScanEntry> entries;
    result = library::scan(
        tree.root.string(),
        [&](std::span<const ScanEntry> batch) {
            entries.insert(entries.end(), batch.begin(), batch.end());
            return true;
        },
        limits);
    return entries;
}

std::map<std::string, ScanEntry> byPath(const std::vector<ScanEntry>& entries) {
    std::map<std::string, ScanEntry> map;
    for (const ScanEntry& entry : entries) {
        map[entry.path] = entry;
    }
    return map;
}

} // namespace

TEST_CASE("a scan lists model files and folders, each folder after what is under it") {
    Tree tree;
    tree.file("gear.STEP", 123);
    tree.file("notes.txt");
    tree.file("motors/nema17.stp");
    tree.file("motors/small/n8.stl");
    tree.file("motors/readme.md");
    tree.file(".hidden.step");
    tree.file(".git/objects/x.step");
    tree.folder("empty");
    fs::create_symlink(tree.root / "gear.STEP", tree.root / "link.step");

    library::ScanResult result;
    const std::vector<ScanEntry> entries = scanAll(tree, result);
    CHECK(result.error.empty());
    CHECK(result.files == 3);
    CHECK(result.folders == 3);
    CHECK_FALSE(result.truncated);
    const auto map = byPath(entries);
    REQUIRE(map.size() == 6);
    CHECK(map.at("gear.STEP").bytes == 123);
    CHECK(map.at("gear.STEP").modified > 1.7e9);
    CHECK(map.at("motors").folder);
    CHECK(map.at("motors").files == 2);
    CHECK(map.at("motors/small").files == 1);
    CHECK(map.at("empty").files == 0);
    CHECK(map.contains("motors/small/n8.stl"));
    // A folder after its contents.
    const auto at = [&](const std::string& path) {
        return std::find_if(entries.begin(), entries.end(),
                            [&](const ScanEntry& e) { return e.path == path; }) -
               entries.begin();
    };
    CHECK(at("motors/small/n8.stl") < at("motors/small"));
    CHECK(at("motors/small") < at("motors"));
}

TEST_CASE("a scan stops at its limits, and says so") {
    Tree tree;
    for (int i = 0; i < 30; ++i) {
        tree.file("parts/p" + std::to_string(i) + ".stl");
    }
    tree.file("a/b/c/d/deep.step");

    library::ScanResult result;
    library::ScanLimits limits;
    limits.maxFiles = 10;
    std::vector<ScanEntry> entries = scanAll(tree, result, limits);
    CHECK(result.files == 10);
    CHECK(result.truncated);

    limits = {};
    limits.maxDepth = 3;
    entries = scanAll(tree, result, limits);
    CHECK(result.files == 30);
    CHECK(result.truncated);
    CHECK_FALSE(byPath(entries).contains("a/b/c/d/deep.step"));
}

TEST_CASE("a scan hands over batches, and stops when asked") {
    Tree tree;
    for (int i = 0; i < 100; ++i) {
        tree.file("p" + std::to_string(i) + ".step");
    }
    library::ScanLimits limits;
    limits.batch = 16;
    std::vector<usize> sizes;
    library::ScanResult result = library::scan(
        tree.root.string(),
        [&](std::span<const ScanEntry> batch) {
            sizes.push_back(batch.size());
            return sizes.size() < 3;
        },
        limits);
    CHECK(result.stopped);
    REQUIRE(sizes.size() == 3);
    CHECK(sizes[0] == 16);
}

TEST_CASE("a scan of what is not a folder says why") {
    Tree tree;
    tree.file("gear.step");
    library::ScanResult result =
        library::scan((tree.root / "missing").string(), [](auto) { return true; });
    CHECK(result.error == "This folder could not be found.");
    result = library::scan((tree.root / "gear.step").string(), [](auto) { return true; });
    CHECK(result.error == "This is not a folder.");
}

// A folder opened deep in a large tree on a slow disk shows before the rest has been read: it is
// listed first and whole, then each folder around it, each told when done.
TEST_CASE("a scan lists a folder first, then each around it, telling as each is done") {
    Tree tree;
    tree.file("anchors/a1.step");
    tree.file("bearings/ball/b1.step");
    tree.file("bearings/ball/b2.stl");
    tree.file("bearings/roller/r1.step");
    tree.file("bearings/catalog.stp");
    tree.file("bolts/m6/m6x20.step");
    tree.file("top.step");
    tree.folder("bearings/empty");

    library::ScanResult plainResult;
    const auto plain = byPath(scanAll(tree, plainResult));

    std::vector<ScanEntry> entries;
    std::vector<std::pair<std::string, usize>> listed; // each folder told, and entries by then
    library::ScanOptions options;
    options.first = "bearings/ball";
    options.named = true;
    usize batches = 0;
    options.listed = [&](std::string_view folder) {
        listed.emplace_back(std::string(folder), entries.size());
    };
    const library::ScanResult result = library::scan(
        tree.root.string(),
        [&](std::span<const ScanEntry> batch) {
            // The folders around it by name come first, in one batch, and only then.
            const bool named = std::all_of(batch.begin(), batch.end(),
                                           [](const ScanEntry& e) { return e.pending; });
            CHECK(named == (batches++ == 0));
            entries.insert(entries.end(), batch.begin(), batch.end());
            return true;
        },
        {}, options);
    CHECK(result.error.empty());
    CHECK(result.files == plainResult.files);
    CHECK(result.folders == plainResult.folders);
    // By name: every folder in the folders listed in turn, and nothing more.
    std::set<std::string> named;
    for (const ScanEntry& entry : entries) {
        if (entry.pending) {
            CHECK(entry.folder);
            named.insert(entry.path);
        }
    }
    CHECK(named == std::set<std::string>{"anchors", "bearings", "bolts", "bearings/ball",
                                         "bearings/empty", "bearings/roller"});
    std::erase_if(entries, [](const ScanEntry& e) { return e.pending; });
    for (auto& [folder, at] : listed) {
        at -= named.size();
    }
    // The same entries, each once, with the same counts.
    CHECK(byPath(entries) == plain);
    CHECK(entries.size() == plain.size());
    // The folder first: everything under it before anything else.
    REQUIRE(listed.size() == 3);
    CHECK(listed[0].first == "bearings/ball");
    CHECK(listed[1].first == "bearings");
    CHECK(listed[2].first == "");
    const usize firstDone = listed[0].second;
    CHECK(firstDone == 3); // its two files and itself
    for (usize i = 0; i < firstDone; ++i) {
        CHECK(entries[i].path.starts_with("bearings/ball"));
    }
    // Then the rest of the folder around it, then the root's.
    for (usize i = firstDone; i < listed[1].second; ++i) {
        CHECK(entries[i].path.starts_with("bearings"));
        CHECK_FALSE(entries[i].path.starts_with("bearings/ball"));
    }
    CHECK(listed[2].second == entries.size());

    // Not a folder of the root: the root in one go.
    for (const char* elsewhere : {"missing", "top.step", "../x", "/tmp"}) {
        CAPTURE(elsewhere);
        listed.clear();
        entries.clear();
        options.first = elsewhere;
        options.named = false;
        library::scan(
            tree.root.string(),
            [&](std::span<const ScanEntry> batch) {
                entries.insert(entries.end(), batch.begin(), batch.end());
                return true;
            },
            {}, options);
        REQUIRE(listed.size() == 1);
        CHECK(listed[0].first == "");
        CHECK(byPath(entries) == plain);
    }
}

// Before, a folder that could not be read was left out without a word, and a root that could not
// be listed, as a network volume the app may not read, came back as an empty folder: "0 files".
TEST_CASE("a scan counts what it cannot read, and a root it cannot read is an error") {
    if (geteuid() == 0) {
        return; // permissions bind no one here
    }
    Tree tree;
    tree.file("open/a.step");
    tree.file("shut/b.step");
    tree.file("shut/deeper/c.step");
    fs::permissions(tree.root / "shut", fs::perms::none);
    library::ScanResult result;
    auto entries = byPath(scanAll(tree, result));
    fs::permissions(tree.root / "shut", fs::perms::owner_all);
    CHECK(result.error.empty());
    CHECK(result.files == 1);
    CHECK(entries.contains("open/a.step"));
    CHECK(result.unreadable == 1);
    CHECK(result.problem == "shut: Permission denied");

    fs::permissions(tree.root, fs::perms::owner_write | fs::perms::owner_exec);
    result = library::scan(tree.root.string(), [](auto) { return true; });
    fs::permissions(tree.root, fs::perms::owner_all);
    CHECK(result.error == "This folder could not be read: Permission denied.");
    CHECK(result.files == 0);
}

TEST_CASE("a scan follows a link it is given as its root, and no link under it") {
    Tree tree;
    tree.file("real/a.step");
    tree.file("real/b.stl");
    const fs::path link = tree.root / "linked";
    fs::create_directory_symlink(tree.root / "real", link);
    library::ScanResult result;
    const std::vector<ScanEntry> entries = [&] {
        std::vector<ScanEntry> out;
        result = library::scan(link.string(), [&](std::span<const ScanEntry> batch) {
            out.insert(out.end(), batch.begin(), batch.end());
            return true;
        });
        return out;
    }();
    CHECK(result.files == 2);
    CHECK(byPath(entries).contains("a.step"));
    // From the top, the link is not followed: its files once, under the real folder.
    const auto all = byPath(scanAll(tree, result));
    CHECK(result.files == 2);
    CHECK_FALSE(all.contains("linked/a.step"));
}

// On a disk that takes a while per folder, the folder opened is whole long before the rest.
TEST_CASE("a folder listed first is whole before a slow disk has been read through") {
    Tree tree;
    for (int f = 0; f < 24; ++f) {
        tree.file(std::format("family{:02}/part.step", f));
    }
    tree.file("family17/deep/one/two/part.step");
    library::ScanOptions options;
    options.first = "family17/deep/one";
    options.delaySeconds = 0.01;
    const double start = nowSeconds();
    double firstDone = 0.0;
    options.listed = [&](std::string_view folder) {
        if (folder == "family17/deep/one") {
            firstDone = nowSeconds() - start;
        }
    };
    const library::ScanResult result =
        library::scan(tree.root.string(), [](auto) { return true; }, {}, options);
    const double whole = nowSeconds() - start;
    CHECK(result.files == 25);
    CAPTURE(firstDone);
    CAPTURE(whole);
    CHECK(firstDone > 0.0);
    CHECK(firstDone < whole / 5.0); // two folders read of 29
}

TEST_CASE("a listing reads back what it writes") {
    library::Listing listing;
    listing.root = "/Users/someone/Parts";
    listing.scanned = 1.8e9 + 0.25;
    listing.truncated = true;
    listing.entries = {{"motors/n17.step", 1234, 1.7e9 + 0.5, false, 0},
                       {"motors", 0, 0.0, true, 1}};
    json::Value value;
    std::string error;
    REQUIRE(json::parse(listing.toJson().write(), value, error));
    library::Listing back;
    REQUIRE(library::Listing::fromJson(value, back));
    CHECK(back.root == listing.root);
    CHECK(back.truncated);
    CHECK(back.scanned == listing.scanned);
    CHECK(back.entries == listing.entries);
    CHECK(library::listingPath("/c", "/a") != library::listingPath("/c", "/b"));
    CHECK(library::listingPath("/c", "/a").ends_with(".json"));
}
