#include "ipc/helper_process.h"

#include "base/types.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <mutex>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <xpc/xpc.h>
#endif

extern char** environ;

namespace geo::ipc {
namespace {

constexpr int kFirstHighFd = 10; // above every number a helper's descriptors take

// A child of this process.
class ChildProcess final : public HelperProcess {
public:
    explicit ChildProcess(pid_t pid) : pid_(pid) {}

    void signal(int number) override {
        std::lock_guard lock(mutex_);
        if (!ended_) {
            kill(pid_, number);
        }
    }

    int wait() override {
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
        std::lock_guard lock(mutex_);
        ended_ = true;
        return status;
    }

private:
    pid_t pid_;
    std::mutex mutex_;
    bool ended_ = false;
};

std::shared_ptr<HelperProcess> startChild(const std::string& helper,
                                          const std::vector<std::string>& arguments,
                                          std::span<const std::pair<int, int>> descriptors,
                                          std::string& error) {
    // Each is moved above the numbers they become first: were one already 3, an earlier dup2
    // would overwrite it before it was moved.
    std::vector<int> high;
    const auto closeHigh = [&high] {
        for (const int fd : high) {
            close(fd);
        }
    };
    for (const auto& [fd, number] : descriptors) {
        high.push_back(fcntl(fd, F_DUPFD_CLOEXEC, kFirstHighFd));
        if (high.back() < 0) {
            high.pop_back();
            error = std::format("The import helper could not start: {}.", std::strerror(errno));
            closeHigh();
            return nullptr;
        }
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    for (usize i = 0; i < descriptors.size(); ++i) {
        posix_spawn_file_actions_adddup2(&actions, high[i], descriptors[i].second);
    }
    posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
    // POSIX_SPAWN_CLOEXEC_DEFAULT closes everything else, so it cannot reach any other file this
    // process has open.
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    std::vector<char*> argv = {const_cast<char*>(helper.c_str())};
    for (const std::string& argument : arguments) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int status =
        posix_spawn(&pid, helper.c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    closeHigh();
    if (status != 0) {
        error = std::format("The import helper could not start: {}.", std::strerror(status));
        return nullptr;
    }
    return std::make_shared<ChildProcess>(pid);
}

#if defined(__APPLE__)

// One connection to each helper service, shared: a connection may be used from any thread.
xpc_connection_t serviceConnection(const std::string& service) {
    static std::mutex mutex;
    static std::vector<std::pair<std::string, xpc_connection_t>> connections;
    std::lock_guard lock(mutex);
    for (const auto& [name, connection] : connections) {
        if (name == service) {
            return connection;
        }
    }
    xpc_connection_t connection = xpc_connection_create(service.c_str(), nullptr);
    // What it sends unasked is only errors, which each request's reply carries too.
    xpc_connection_set_event_handler(connection, ^(xpc_object_t){
                                     });
    xpc_connection_resume(connection);
    connections.emplace_back(service, connection);
    return connection;
}

// A helper the service started, which it knows by `id`.
class ServiceProcess final : public HelperProcess {
public:
    ServiceProcess(xpc_connection_t connection, u64 id) : connection_(connection), id_(id) {}

    void signal(int number) override {
        xpc_object_t message = xpc_dictionary_create(nullptr, nullptr, 0);
        xpc_dictionary_set_string(message, "op", "signal");
        xpc_dictionary_set_uint64(message, "id", id_);
        xpc_dictionary_set_int64(message, "signal", number);
        xpc_connection_send_message(connection_, message);
        xpc_release(message);
    }

    int wait() override {
        xpc_object_t message = xpc_dictionary_create(nullptr, nullptr, 0);
        xpc_dictionary_set_string(message, "op", "wait");
        xpc_dictionary_set_uint64(message, "id", id_);
        xpc_object_t reply = xpc_connection_send_message_with_reply_sync(connection_, message);
        xpc_release(message);
        // The service gone, its helpers went with it: as if killed.
        int status = SIGKILL;
        if (xpc_get_type(reply) == XPC_TYPE_DICTIONARY) {
            status = int(xpc_dictionary_get_int64(reply, "status"));
        }
        xpc_release(reply);
        return status;
    }

private:
    xpc_connection_t connection_;
    u64 id_;
};

std::shared_ptr<HelperProcess> startInService(const std::string& helper,
                                              const std::vector<std::string>& arguments,
                                              std::span<const std::pair<int, int>> descriptors,
                                              std::string& error) {
    const std::string named = helper.substr(kHelperService.size());
    const usize slash = named.rfind('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 == named.size()) {
        error = "The import helper could not start: its service is not named.";
        return nullptr;
    }
    xpc_connection_t connection = serviceConnection(named.substr(0, slash));
    xpc_object_t message = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_string(message, "op", "start");
    xpc_dictionary_set_string(message, "name", named.substr(slash + 1).c_str());
    xpc_object_t list = xpc_array_create(nullptr, 0);
    for (const std::string& argument : arguments) {
        xpc_array_set_string(list, XPC_ARRAY_APPEND, argument.c_str());
    }
    xpc_dictionary_set_value(message, "arguments", list);
    xpc_release(list);
    xpc_object_t given = xpc_array_create(nullptr, 0);
    const auto give = [given](int fd, int number) {
        xpc_object_t entry = xpc_dictionary_create(nullptr, nullptr, 0);
        xpc_dictionary_set_fd(entry, "fd", fd);
        xpc_dictionary_set_int64(entry, "number", number);
        xpc_array_append_value(given, entry);
        xpc_release(entry);
    };
    for (const auto& [fd, number] : descriptors) {
        give(fd, number);
    }
    give(STDERR_FILENO, STDERR_FILENO); // what it says goes where this process's does
    xpc_dictionary_set_value(message, "descriptors", given);
    xpc_release(given);
    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(connection, message);
    xpc_release(message);
    std::shared_ptr<HelperProcess> process;
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY) {
        error = "The import helper could not start: its service did not answer.";
    } else if (const char* failed = xpc_dictionary_get_string(reply, "error")) {
        error = std::format("The import helper could not start: {}", failed);
    } else {
        process =
            std::make_shared<ServiceProcess>(connection, xpc_dictionary_get_uint64(reply, "id"));
    }
    xpc_release(reply);
    return process;
}

#endif

} // namespace

std::shared_ptr<HelperProcess> startHelper(const std::string& helper,
                                           const std::vector<std::string>& arguments,
                                           std::span<const std::pair<int, int>> descriptors,
                                           std::string& error) {
#if defined(__APPLE__)
    if (helper.starts_with(kHelperService)) {
        return startInService(helper, arguments, descriptors, error);
    }
#endif
    return startChild(helper, arguments, descriptors, error);
}

} // namespace geo::ipc
