#include "library/scan.h"

#include "base/time.h"

#define XXH_INLINE_ALL
#include "base/xxhash.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <memory>
#include <optional>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace geo::library {
namespace {

bool endsWithNoCase(std::string_view name, std::string_view suffix) {
    if (name.size() < suffix.size()) {
        return false;
    }
    const std::string_view tail = name.substr(name.size() - suffix.size());
    for (usize i = 0; i < suffix.size(); ++i) {
        char c = tail[i];
        if (c >= 'A' && c <= 'Z') {
            c = char(c - 'A' + 'a');
        }
        if (c != suffix[i]) {
            return false;
        }
    }
    return true;
}

double secondsOf(const struct timespec& time) {
    return double(time.tv_sec) + double(time.tv_nsec) * 1e-9;
}

} // namespace

bool isModelFile(std::string_view name) {
    return endsWithNoCase(name, ".step") || endsWithNoCase(name, ".stp") ||
           endsWithNoCase(name, ".stl");
}

namespace {

std::string joined(std::string_view folder, std::string_view name) {
    return folder.empty() ? std::string(name) : std::format("{}/{}", folder, name);
}

std::string_view parentOf(std::string_view path) {
    const usize slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string_view() : path.substr(0, slash);
}

u32 depthOf(std::string_view path) {
    return path.empty() ? 0 : u32(std::count(path.begin(), path.end(), '/')) + 1;
}

// What a folder holds, read in bulk: each entry's name, kind, size and time come many at once, in
// one call, rather than a call for each file (on a network volume, one request to the server
// rather than one for each file).
class FolderReader {
public:
    enum class Kind : u8 { Folder, File, Other };
    struct Item {
        std::string_view name; // valid until the next call
        Kind kind = Kind::Other;
        u64 bytes = 0;
        double modified = 0.0;
        int error = 0; // the entry's own attributes could not be read
    };

    /// Takes the folder's descriptor, opened with O_DIRECTORY, and closes it.
    explicit FolderReader(int fd) : fd_(fd), buffer_(std::make_unique<char[]>(kBuffer)) {}
    FolderReader(FolderReader&& other) noexcept
        : fd_(std::exchange(other.fd_, -1)), buffer_(std::move(other.buffer_)), at_(other.at_),
          left_(other.left_), error_(other.error_) {}
    FolderReader& operator=(FolderReader&&) = delete;
    ~FolderReader() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }

    int fd() const { return fd_; }
    /// Why the folder could not be read through, once next() returned false; 0 at its end.
    int error() const { return error_; }

    /// The next entry, or false at the end or on an error.
    bool next(Item& item) {
        if (left_ == 0 && !fill()) {
            return false;
        }
        --left_;
        const char* entry = at_;
        u32 length = 0;
        std::memcpy(&length, entry, sizeof length);
        at_ += length;
        const char* field = entry + sizeof length;
        attribute_set_t returned{};
        std::memcpy(&returned, field, sizeof returned);
        field += sizeof returned;
        item = {};
        if ((returned.commonattr & ATTR_CMN_ERROR) != 0) {
            u32 error = 0;
            std::memcpy(&error, field, sizeof error);
            item.error = int(error);
            field += sizeof error;
        }
        if ((returned.commonattr & ATTR_CMN_NAME) != 0) {
            attrreference_t name{};
            std::memcpy(&name, field, sizeof name);
            item.name = std::string_view(field + name.attr_dataoffset,
                                         name.attr_length > 0 ? name.attr_length - 1 : 0);
            field += sizeof name;
        }
        if ((returned.commonattr & ATTR_CMN_OBJTYPE) != 0) {
            fsobj_type_t type = 0;
            std::memcpy(&type, field, sizeof type);
            item.kind = type == VDIR ? Kind::Folder : type == VREG ? Kind::File : Kind::Other;
            field += sizeof type;
        }
        if ((returned.commonattr & ATTR_CMN_MODTIME) != 0) {
            struct timespec time{};
            std::memcpy(&time, field, sizeof time);
            item.modified = secondsOf(time);
            field += sizeof time;
        }
        if ((returned.fileattr & ATTR_FILE_DATALENGTH) != 0) {
            off_t bytes = 0;
            std::memcpy(&bytes, field, sizeof bytes);
            item.bytes = u64(bytes);
        }
        return true;
    }

private:
    static constexpr usize kBuffer = 32 * 1024;

    bool fill() {
        if (fd_ < 0 || error_ != 0) {
            return false;
        }
        attrlist want{};
        want.bitmapcount = ATTR_BIT_MAP_COUNT;
        want.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_ERROR | ATTR_CMN_NAME |
                          ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME;
        want.fileattr = ATTR_FILE_DATALENGTH;
        int count = 0;
        do {
            count = getattrlistbulk(fd_, &want, buffer_.get(), kBuffer, 0);
        } while (count < 0 && errno == EINTR);
        if (count <= 0) {
            error_ = count < 0 ? errno : 0;
            return false;
        }
        at_ = buffer_.get();
        left_ = u32(count);
        return true;
    }

    int fd_;
    std::unique_ptr<char[]> buffer_;
    const char* at_ = nullptr;
    u32 left_ = 0;
    int error_ = 0;
};

// One walk of a folder under the root and everything under it, but `skip`, which was listed
// before and holds `skipFiles`.
class Walk {
public:
    Walk(const std::string& root, const ScanLimits& limits, const ScanOptions& options,
         ScanResult& result, const std::function<bool(std::span<const ScanEntry>)>& batch)
        : root_(root), limits_(limits), options_(options), result_(result), batch_(batch) {}

    /// Lists `top` and returns the files under it, or nothing if the scan ended: stopped, at a
    /// limit, or the root unreadable.
    std::optional<u32> run(const std::string& top, const std::string& skip, u32 skipFiles) {
        struct Frame {
            std::string path;
            FolderReader reader;
            u32 files;
        };
        std::vector<Frame> stack;
        const int first = open(top);
        if (first < 0) {
            if (top.empty()) {
                return std::nullopt;
            }
            unreadableFolder(top); // still a folder, empty as far as can be told
            return 0;
        }
        stack.push_back({top, FolderReader(first), 0});
        FolderReader::Item item;
        while (!stack.empty()) {
            Frame& frame = stack.back();
            if (!frame.reader.next(item)) {
                if (frame.reader.error() != 0) {
                    note(frame.path, frame.reader.error());
                }
                // A folder after everything under it, so it knows its count; the root is none.
                const std::string path = std::move(frame.path);
                const u32 files = frame.files;
                stack.pop_back();
                if (!stack.empty()) {
                    stack.back().files += files;
                }
                if (!path.empty()) {
                    ScanEntry folder;
                    folder.path = path;
                    folder.folder = true;
                    folder.files = files;
                    pending_.push_back(std::move(folder));
                    ++result_.folders;
                }
                if (stack.empty()) {
                    return files;
                }
                if (!flush(false)) {
                    return std::nullopt;
                }
                continue;
            }
            if (item.name.empty() || item.name.starts_with('.')) {
                continue; // hidden
            }
            if (item.error != 0) {
                note(joined(frame.path, item.name), item.error);
                continue;
            }
            if (item.kind == FolderReader::Kind::Folder) {
                std::string path = joined(frame.path, item.name);
                if (path == skip) {
                    frame.files += skipFiles;
                    continue;
                }
                if (depthOf(path) >= limits_.maxDepth) {
                    result_.truncated = true;
                    continue;
                }
                const std::string name(item.name);
                wait();
                const int fd = openat(frame.reader.fd(), name.c_str(),
                                      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (fd < 0) {
                    note(path, errno);
                    unreadableFolder(std::move(path));
                    continue;
                }
                stack.push_back({std::move(path), FolderReader(fd), 0});
                continue;
            }
            if (item.kind != FolderReader::Kind::File || !isModelFile(item.name)) {
                continue; // links, devices and files of other kinds
            }
            if (result_.files == limits_.maxFiles) {
                result_.truncated = true;
                return std::nullopt;
            }
            ScanEntry file;
            file.path = joined(frame.path, item.name);
            file.bytes = item.bytes;
            file.modified = item.modified;
            pending_.push_back(std::move(file));
            ++result_.files;
            ++frame.files;
            if (!flush(false)) {
                return std::nullopt;
            }
        }
        return 0;
    }

    /// Hands over, in one batch, the folders in each of `folders` by name, as pending entries.
    /// Returns false if the scan was stopped.
    bool names(std::span<const std::string> folders) {
        for (const std::string& folder : folders) {
            const int fd = open(folder, /*quiet=*/true);
            if (fd < 0) {
                continue; // its own pass says why
            }
            FolderReader reader(fd);
            FolderReader::Item item;
            while (reader.next(item)) {
                if (item.kind != FolderReader::Kind::Folder || item.name.empty() ||
                    item.name.starts_with('.')) {
                    continue;
                }
                std::string path = joined(folder, item.name);
                if (depthOf(path) < limits_.maxDepth) {
                    ScanEntry known;
                    known.path = std::move(path);
                    known.folder = true;
                    known.pending = true;
                    pending_.push_back(std::move(known));
                }
            }
        }
        return flush(true);
    }

    /// Hands over what is pending: at once when forced, else when a batch is full or has waited.
    bool flush(bool force) {
        if (result_.stopped) {
            return false; // told to stop: nothing more is handed over
        }
        if (pending_.empty() || (!force && pending_.size() < limits_.batch &&
                                 nowSeconds() - flushed_ < limits_.batchSeconds)) {
            return true;
        }
        const bool more = batch_(pending_);
        pending_.clear();
        flushed_ = nowSeconds();
        if (!more) {
            result_.stopped = true;
        }
        return more;
    }

private:
    // A folder under the root, by its path relative to it, opened to be read; -1 if it cannot
    // be, said as the root's error or counted.
    int open(const std::string& path, bool quiet = false) {
        wait();
        const std::string full = path.empty() ? root_ : std::format("{}/{}", root_, path);
        // The root may be a link, as it was chosen; nothing under it is followed.
        const int fd = ::open(full.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0 && !quiet) {
            if (path.empty()) {
                result_.error =
                    std::format("This folder could not be read: {}.", std::strerror(errno));
            } else {
                note(path, errno);
            }
        }
        return fd;
    }

    // A folder that could not be opened: listed, with nothing in it, so the folders beside it
    // stand where they would.
    void unreadableFolder(std::string path) {
        ScanEntry folder;
        folder.path = std::move(path);
        folder.folder = true;
        pending_.push_back(std::move(folder));
        ++result_.folders;
    }

    void wait() const {
        if (options_.delaySeconds > 0.0) {
            std::this_thread::sleep_for(std::chrono::duration<double>(options_.delaySeconds));
        }
    }

    void note(const std::string& path, int error) {
        if (result_.unreadable++ == 0) {
            result_.problem = std::format("{}: {}", path, std::strerror(error));
        }
    }

    const std::string& root_;
    const ScanLimits& limits_;
    const ScanOptions& options_;
    ScanResult& result_;
    const std::function<bool(std::span<const ScanEntry>)>& batch_;
    std::vector<ScanEntry> pending_;
    double flushed_ = nowSeconds();
};

} // namespace

ScanResult scan(const std::string& root,
                const std::function<bool(std::span<const ScanEntry>)>& batch,
                const ScanLimits& limits, const ScanOptions& options) {
    ScanResult result;
    struct stat rootInfo{};
    if (stat(root.c_str(), &rootInfo) != 0) {
        result.error = errno == ENOENT ? "This folder could not be found."
                                       : std::format("This folder could not be read: {}.",
                                                     std::strerror(errno));
        return result;
    }
    if (!S_ISDIR(rootInfo.st_mode)) {
        result.error = "This is not a folder.";
        return result;
    }
    // The folders to list in turn: `first`, then each around it out to the root.
    std::vector<std::string> passes;
    std::string_view first = options.first;
    while (!first.empty() && first.back() == '/') {
        first.remove_suffix(1);
    }
    struct stat firstInfo{};
    if (!first.empty() && !first.starts_with('/') && first.find("..") == std::string_view::npos &&
        stat(std::format("{}/{}", root, first).c_str(), &firstInfo) == 0 &&
        S_ISDIR(firstInfo.st_mode)) {
        for (std::string_view folder = first; !folder.empty(); folder = parentOf(folder)) {
            passes.emplace_back(folder);
        }
    }
    passes.emplace_back();

    Walk walk(root, limits, options, result, batch);
    // The folders in each folder around the first, by name, so where each stands among its
    // neighbours is known before any is read.
    if (options.named && !walk.names(passes)) {
        return result;
    }
    u32 listed = 0;
    for (usize p = 0; p < passes.size(); ++p) {
        const std::optional<u32> files =
            walk.run(passes[p], p > 0 ? passes[p - 1] : std::string(), listed);
        if (!files || !walk.flush(true)) {
            walk.flush(true); // what was found before a limit still counts
            return result;
        }
        listed = *files;
        if (options.listed) {
            options.listed(passes[p]);
        }
    }
    return result;
}

json::Value Listing::toJson() const {
    json::Value value = json::Value::object();
    value.set("root", root);
    value.set("scanned", scanned);
    value.set("truncated", truncated);
    // Each entry as [path, bytes, modified] for a file and [path, files] for a folder: a listing
    // can hold twenty thousand.
    json::Value list = json::Value::array();
    for (const ScanEntry& entry : entries) {
        json::Value row = json::Value::array();
        row.push(entry.path);
        if (entry.folder) {
            row.push(entry.files);
        } else {
            row.push(entry.bytes);
            row.push(entry.modified);
        }
        list.push(std::move(row));
    }
    value.set("entries", std::move(list));
    return value;
}

bool Listing::fromJson(const json::Value& value, Listing& listing) {
    if (!value["root"].isString() || !value["entries"].isArray()) {
        return false;
    }
    Listing read;
    read.root = value["root"].asString();
    read.scanned = value["scanned"].asNumber();
    read.truncated = value["truncated"].asBool();
    for (const json::Value& row : value["entries"].items()) {
        ScanEntry entry;
        entry.path = row[0].asString();
        if (entry.path.empty()) {
            return false;
        }
        if (row.size() == 2) {
            entry.folder = true;
            entry.files = u32(row[1].asNumber());
        } else {
            entry.bytes = u64(row[1].asNumber());
            entry.modified = row[2].asNumber();
        }
        read.entries.push_back(std::move(entry));
    }
    listing = std::move(read);
    return true;
}

std::string listingPath(const std::string& directory, const std::string& root) {
    return std::format("{}/{:016x}.json", directory, XXH3_64bits(root.data(), root.size()));
}

} // namespace geo::library
