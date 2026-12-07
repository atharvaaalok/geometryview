// Runs the import helper and manages the cache.
#pragma once

#include "base/types.h"
#include "scene/segment.h"

#include <array>
#include <memory>
#include <span>
#include <string>

namespace geo::ipc {

class HelperProcess;

/// Where imports run and are kept, and how patiently.
struct ImportPaths {
    /// The importer: a path, or `xpc:<service>/<name>` for the Mac app's helper service
    /// (ipc/helper_process.h).
    std::string helper;
    std::string cacheDirectory;
    /// How long the helper of a file on a network volume may go without a word before it is
    /// stopped: one reading a volume that stopped answering could wait forever. A local file's
    /// helper has no limit.
    double helperSilenceSeconds = 600.0;
    /// The waits before each new try of an import that failed for a moment, as one reading a
    /// network volume can. Only one that showed nothing yet is tried again.
    std::array<double, 2> retrySeconds = {2.0, 10.0};
    /// A file on a network volume up to this size is copied beside the cache, in one sequential
    /// read, before the helper reads it: mapped where it is, every page would be a request that can
    /// stall, and one that fails ends the helper. A larger one is read where it is.
    u64 networkCopyBytes = u64(1) << 30;
};

struct ImportOutcome {
    bool ok = false;
    bool fromCache = false;
    /// It failed for a moment, as reading a network volume can, and may work later: not to be
    /// remembered as a file that can't be imported.
    bool transient = false;
    std::string blobPath;
    std::string message;
};

/// The file importers of `blobPath` lock, so that two processes sharing a cache don't make it
/// twice. It is in the cache, beside the file it guards: a lock on the source itself may not work
/// on a network volume.
std::string lockPathFor(const std::string& blobPath);

/// Receives results as they become available, on the importing thread.
class ImportListener {
public:
    virtual ~ImportListener() = default;
    virtual void segmentReady(std::shared_ptr<scene::Segment> segment) = 0;
    virtual void progress(u32 done, u32 total) = 0;
    virtual void warning(const std::string& text) = 0;
};

/// Returns the cache file for a source, or nothing if the source cannot be examined. The name is
/// derived from the path, identity, size and modification time, so an edited file gets a new entry,
/// and from the format version, so an old cache is never misread; an STL file's also from the
/// mesh import's revision, so it is made again when meshes are imported differently. On a network
/// volume the identity is the volume's source rather than the file's device and inode numbers,
/// which change each time the volume is mounted.
std::string cachePathFor(const std::string& sourcePath, const ImportPaths& paths,
                         std::string& error);

/// Allows an import in progress to be abandoned from another thread.
class ImportCancel {
public:
    ImportCancel();

    /// Stops the helper, if there is one.
    void cancel();
    void setHelper(std::shared_ptr<HelperProcess> helper);
    bool cancelled() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

/// How an import runs, beyond what it reads.
struct ImportOptions {
    /// OCCT workers at most; zero uses one per performance core.
    u32 workers = 0;
};

/// Imports `sourcePath`, or reads it from the cache. Either way the listener receives the same
/// segments, so a hit and a miss share one path. Blocks, so it runs off the engine thread.
///
/// The helper writes to a temporary file, which is renamed only after it succeeds. Reading the
/// final name therefore never sees a partial file, and mappings of the temporary one stay valid.
ImportOutcome importFile(const std::string& sourcePath, const ImportPaths& paths,
                         ImportListener& listener, ImportCancel* cancel = nullptr,
                         const ImportOptions& options = {});

/// Packs an annotation layer's meshes, the bytes of a mesh request (format/mesh_request.h), as the
/// helper imports a file, or reads them from the cache: a cache file of their own, named by the
/// request's hash, so the same meshes shown again are not packed again.
ImportOutcome packMeshes(std::span<const u8> request, const ImportPaths& paths,
                         ImportListener& listener, ImportCancel* cancel = nullptr);

/// Whether `importFile` would find `sourcePath` in the cache, without reading it.
bool isCached(const std::string& sourcePath, const ImportPaths& paths);

/// Reads only a STEP file's structure: the listener receives its model, with each body's box
/// estimated, and no geometry. Nothing is cached; the result is a moment's look, for a gallery to
/// lay the file out while it waits its turn to import. Fails for a file that only a whole read can
/// open, and for a mesh, which has no structure to read apart from its geometry.
ImportOutcome readStructure(const std::string& sourcePath, const ImportPaths& paths,
                            ImportListener& listener, ImportCancel* cancel = nullptr);

/// Imports some definitions again at a finer level, as segments that replace their coarser
/// geometry. Each result is cached beside the file's own, and `importFile` brings it back.
ImportOutcome refineFile(const std::string& sourcePath, const ImportPaths& paths, u32 level,
                         std::span<const u32> definitions, ImportListener& listener,
                         ImportCancel* cancel = nullptr);

} // namespace geo::ipc
