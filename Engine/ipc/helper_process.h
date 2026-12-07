// The processes an import runs, which parse what is imported: children of this process, or, in the
// Mac app, the helper service's.
#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace geo::ipc {

/// A helper process started for an import.
class HelperProcess {
public:
    virtual ~HelperProcess() = default;
    /// Sends it a signal, unless it has ended.
    virtual void signal(int number) = 0;
    /// Waits for it to end: its status, as waitpid gives it.
    virtual int wait() = 0;
};

/// How a helper is named: a path, run as this process's child; or, in the Mac app,
/// `xpc:<service>/<name>`, run by that XPC service from its own bundle. The app holds the network
/// for WebKit (ADR 0023, X5), and a child inherits its parent's sandbox: the service has none, so
/// the processes that parse files are offline (ADR 0020, decision 11).
inline constexpr std::string_view kHelperService = "xpc:";

/// Starts `helper` with `arguments` after its name and exactly the descriptors `descriptors` gives,
/// each `{its descriptor here, the number it has there}`, besides standard error. Nothing else of
/// this process's is open in it.
std::shared_ptr<HelperProcess> startHelper(const std::string& helper,
                                           const std::vector<std::string>& arguments,
                                           std::span<const std::pair<int, int>> descriptors,
                                           std::string& error);

} // namespace geo::ipc
