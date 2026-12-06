#include "gallery/tree.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>

namespace geo::gallery {

double File::size() const {
    if (!facts || !facts->hasBox) {
        return 0.0;
    }
    return std::max({facts->size[0], facts->size[1], facts->size[2]});
}

std::optional<std::array<double, 2>> File::drawnSize() const {
    if (picture && picture->mmPerPixel > 0.0 && picture->part[2] > 0.0f) {
        return std::array<double, 2>{picture->part[2] * picture->mmPerPixel,
                                     picture->part[3] * picture->mmPerPixel};
    }
    if (facts && facts->hasBox) {
        return projectedBox(facts->size);
    }
    return std::nullopt;
}

std::array<double, 2> projectedBox(const std::array<double, 3>& size) {
    const double a = 35.0 * std::numbers::pi / 180.0, e = 30.0 * std::numbers::pi / 180.0;
    const double w = std::cos(a) * size[0] + std::sin(a) * size[1];
    const double h =
        std::sin(e) * (std::sin(a) * size[0] + std::cos(a) * size[1]) + std::cos(e) * size[2];
    return {w, h};
}

u32 Tree::addFolder(std::string_view path) {
    if (const auto it = folderIndex_.find(std::string(path)); it != folderIndex_.end()) {
        return it->second;
    }
    const usize slash = path.rfind('/');
    const u32 parent =
        path.empty() ? kNone
                     : addFolder(slash == std::string_view::npos ? "" : path.substr(0, slash));
    Folder folder;
    folder.path = std::string(path);
    folder.name = std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
    folder.parent = parent;
    folders_.push_back(std::move(folder));
    const u32 index = u32(folders_.size() - 1);
    folderIndex_.emplace(folders_[index].path, index);
    if (parent != kNone) {
        folders_[parent].folders.push_back(index);
    }
    return index;
}

void Tree::build(std::string_view title, std::span<const Entry> entries) {
    title_ = std::string(title);
    folders_.clear();
    files_.clear();
    folderIndex_.clear();
    fileIndex_.clear();
    addFolder("");
    append(entries);
    setListing(false);
}

void Tree::setListing(bool listing) {
    for (Folder& folder : folders_) {
        folder.known = !listing;
    }
    measure();
}

std::vector<u32> Tree::append(std::span<const Entry> entries, bool* learnedOut) {
    // Folders that gained something, to sort again, and for the caller.
    std::vector<u32> grown;
    bool learned = false; // a folder came to know its folders
    const auto know = [&](u32 folder) {
        if (!folders_[folder].known) {
            folders_[folder].known = true;
            learned = true;
        }
    };
    std::vector<bool> marked(folders_.size(), false);
    const auto mark = [&](u32 folder) {
        if (folder >= marked.size()) {
            marked.resize(folders_.size(), false);
        }
        if (!marked[folder]) {
            marked[folder] = true;
            grown.push_back(folder);
        }
    };
    const auto folderOf = [&](std::string_view path) -> u32 {
        const u32 before = u32(folders_.size());
        const u32 index = addFolder(path);
        for (u32 added = before; added < folders_.size(); ++added) {
            folders_[added].known = false;
            mark(folders_[added].parent);
        }
        return index;
    };
    for (const Entry& entry : entries) {
        if (entry.folder) {
            const u32 folder = folderOf(entry.path);
            if (!entry.pending) {
                know(folder); // after everything under it
            } else if (folder != 0) {
                know(folders_[folder].parent); // its neighbours are named with it
            }
            continue;
        }
        if (fileIndex_.contains(entry.path)) {
            continue;
        }
        const usize slash = entry.path.rfind('/');
        File file;
        file.path = entry.path;
        file.name = slash == std::string::npos ? entry.path : entry.path.substr(slash + 1);
        file.folder =
            folderOf(slash == std::string::npos ? std::string_view()
                                                : std::string_view(entry.path).substr(0, slash));
        file.bytes = entry.bytes;
        file.modified = entry.modified;
        file.names = fileNames(file.name);
        files_.push_back(std::move(file));
        const u32 index = u32(files_.size() - 1);
        fileIndex_.emplace(files_[index].path, index);
        folders_[files_[index].folder].files.push_back(index);
        mark(files_[index].folder);
    }
    for (const u32 index : grown) {
        Folder& folder = folders_[index];
        std::sort(folder.folders.begin(), folder.folders.end(), [&](u32 a, u32 b) {
            return compareNatural(folders_[a].name, folders_[b].name) < 0;
        });
        std::sort(folder.files.begin(), folder.files.end(), [&](u32 a, u32 b) {
            return compareNatural(stemOf(files_[a].name), stemOf(files_[b].name)) < 0;
        });
    }
    if (!grown.empty() || learned) {
        measure();
    }
    if (learnedOut != nullptr) {
        *learnedOut = learned;
    }
    return grown;
}

void Tree::measure() {
    // Counts, and colours. A folder's turn is its parent's moved on by one, and by where it stands
    // among its parent's folders: neighbours differ, and so does a folder's first from it. Nothing
    // but the folders around a folder decides its turn, so a scan that names them first gives a
    // folder listed first its colour for good, before the rest of the tree is read.
    const std::function<void(u32, u32, bool)> walk = [&](u32 index, u32 turn, bool settled) {
        Folder& folder = folders_[index];
        folder.turn = turn;
        folder.colour = turn;
        folder.settled = settled;
        folder.count = u32(folder.files.size());
        const bool known = folder.known;
        const usize children = folder.folders.size();
        for (usize i = 0; i < children; ++i) {
            const u32 child = folders_[index].folders[i];
            walk(child, u32((turn + 1 + i) % 4), settled && known);
            folders_[index].count += folders_[child].count;
        }
        // One without files of its own shows its first folder's.
        Folder& again = folders_[index];
        if (again.files.empty() && !again.folders.empty()) {
            again.colour = folders_[again.folders.front()].colour;
        }
    };
    walk(0, 0, true);
}

u32 Tree::folderAt(std::string_view path) const {
    const auto it = folderIndex_.find(std::string(path));
    return it == folderIndex_.end() ? kNone : it->second;
}

u32 Tree::fileAt(std::string_view path) const {
    const auto it = fileIndex_.find(std::string(path));
    return it == fileIndex_.end() ? kNone : it->second;
}

std::vector<u32> Tree::filesUnder(u32 folder) const {
    std::vector<u32> out(folders_[folder].files);
    for (const u32 child : folders_[folder].folders) {
        const std::vector<u32> inner = filesUnder(child);
        out.insert(out.end(), inner.begin(), inner.end());
    }
    return out;
}

std::vector<u32> Tree::familiesUnder(u32 folder) const {
    std::vector<u32> out;
    if (!folders_[folder].files.empty()) {
        out.push_back(folder);
    }
    for (const u32 child : folders_[folder].folders) {
        const std::vector<u32> inner = familiesUnder(child);
        out.insert(out.end(), inner.begin(), inner.end());
    }
    return out;
}

std::string Tree::titleOf(u32 folder) const {
    return folder == 0 ? title_ : folderTitle(folders_[folder].name);
}

void Tree::setFacts(u32 file, Facts facts) {
    File& f = files_[file];
    f.names = fileNames(f.name, facts.product);
    f.facts = std::move(facts);
}

void Tree::setPicture(u32 file, Picture picture) {
    files_[file].picture = picture;
}

void Tree::setFailure(u32 file, std::string message) {
    files_[file].failure = std::move(message);
}

} // namespace geo::gallery
