// Where a file lives: on this Mac's own disks, or on a network volume (NFS, SMB, AFP, WebDAV, or a
// FUSE mount of somewhere else, as rclone makes of a bucket). A network volume's reads are slow,
// can fail for a moment and then work again, and number its files afresh each time it is mounted.
#pragma once

#include "base/types.h"

#include <optional>
#include <string>

namespace geo::ipc {

struct Volume {
    bool network = false;
    /// What a network volume is mounted from, as `mount` shows it ("server:/export"); empty for a
    /// local one.
    std::string source;
};

/// The volume `path` is on, or nothing if it can't be examined. It asks no server: the volume is
/// found by the file's device number in the mount table as the system keeps it, where `statfs`
/// would ask a network volume's server each time. For tests, GEOMETRYVIEW_NETWORK_PATHS, folders
/// separated by colons, puts the paths under them on a network volume mounted from "test".
std::optional<Volume> volumeOf(const std::string& path);

/// The same, for a file already examined: `device` is its `st_dev`.
std::optional<Volume> volumeOf(const std::string& path, u64 device);

/// Whether a read that failed with `error` may work if tried again later, as a network volume's
/// can: an I/O error, a timeout, a handle gone stale when the server came back, or the network.
bool isTransient(int error);

} // namespace geo::ipc
