#include "ipc/volume.h"

#include "base/types.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <sys/mount.h>
#include <sys/stat.h>
#include <vector>

namespace geo::ipc {

namespace {

// Whether `path` is `folder` or inside it.
bool inside(std::string_view path, std::string_view folder) {
    while (folder.size() > 1 && folder.ends_with('/')) {
        folder.remove_suffix(1);
    }
    return !folder.empty() && path.starts_with(folder) &&
           (path.size() == folder.size() || path[folder.size()] == '/' || folder == "/");
}

// Kinds of file system that reach somewhere else, though some say they are local: FUSE's.
bool remoteKind(std::string_view kind) {
    return kind.starts_with("macfuse") || kind.starts_with("osxfuse") || kind.starts_with("fuse") ||
           kind == "nfs" || kind == "smbfs" || kind == "afpfs" || kind == "webdav" ||
           kind == "cifs" || kind == "ftp";
}

Volume volumeFrom(const struct statfs& info) {
    Volume volume;
    volume.network = (info.f_flags & MNT_LOCAL) == 0 || remoteKind(info.f_fstypename);
    if (volume.network) {
        volume.source = info.f_mntfromname;
    }
    return volume;
}

// The mount table, read without waiting on any server, and kept for a moment: a gallery looks
// up thousands of files in a row.
struct MountTable {
    std::mutex mutex;
    std::vector<struct statfs> mounts;
    std::chrono::steady_clock::time_point read{};
};

std::optional<Volume> mountOf(u64 device) {
    static MountTable table;
    constexpr auto kFresh = std::chrono::seconds(2);
    std::lock_guard lock(table.mutex);
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto now = std::chrono::steady_clock::now();
        if (attempt == 1 || now - table.read > kFresh) {
            // Read again when stale, or when the device is not in it: mounted since.
            const int count = getfsstat(nullptr, 0, MNT_NOWAIT);
            table.mounts.assign(usize(std::max(count, 0) + 8), {});
            const int read = getfsstat(
                table.mounts.data(), int(table.mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
            table.mounts.resize(usize(std::max(read, 0)));
            table.read = now;
        }
        for (const struct statfs& mount : table.mounts) {
            if (u64(u32(mount.f_fsid.val[0])) == u64(u32(device))) {
                return volumeFrom(mount);
            }
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<Volume> volumeOf(const std::string& path) {
    struct stat info{};
    if (stat(path.c_str(), &info) != 0) {
        return std::nullopt;
    }
    return volumeOf(path, u64(u32(info.st_dev)));
}

std::optional<Volume> volumeOf(const std::string& path, u64 device) {
    if (const char* test = std::getenv("GEOMETRYVIEW_NETWORK_PATHS")) {
        std::string_view folders(test);
        while (!folders.empty()) {
            const usize colon = folders.find(':');
            if (inside(path, folders.substr(0, colon))) {
                return Volume{true, "test"};
            }
            folders =
                colon == std::string_view::npos ? std::string_view{} : folders.substr(colon + 1);
        }
    }
    if (std::optional<Volume> volume = mountOf(device)) {
        return volume;
    }
    struct statfs info{};
    if (statfs(path.c_str(), &info) != 0) {
        return std::nullopt;
    }
    return volumeFrom(info);
}

bool isTransient(int error) {
    switch (error) {
    case EIO:
    case ETIMEDOUT:
    case ESTALE:
    case EAGAIN:
    case EINTR:
    case ENETDOWN:
    case ENETUNREACH:
    case ENETRESET:
    case ECONNABORTED:
    case ECONNRESET:
    case ECONNREFUSED:
    case EHOSTDOWN:
    case EHOSTUNREACH:
    case ENOTCONN:
        return true;
    default:
        return false;
    }
}

} // namespace geo::ipc
