// GeometryView's helper service (ADR 0023, X5): starts the processes that parse files, the
// importer and, through it, the OCCT workers, for the app. A process's children inherit its
// sandbox, and the app holds the network for WebKit (extensions, HTML panels); this service holds
// nothing, so they are offline (ADR 0020, decision 11's rule: the network lives only where model
// files are never parsed).
//
// It starts only the helpers in its own bundle, by name, with the descriptors the app passes, and
// nothing else of its own open. The app asks:
//   {op: "start", name, arguments: [string], descriptors: [{fd, number}]} -> {id} or {error}
//   {op: "signal", id, signal}
//   {op: "wait", id} -> {status}, as waitpid gives it, once the helper has ended
// A connection's helpers are killed when it goes, so they never outlive the app.

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xpc/xpc.h>

extern char** environ;

// The helpers it starts: the importer, and in test copies the network probe.
static const char* const kNames[] = {"geometryview-import", "geometryview-netprobe"};
enum { kFirstHighFd = 10, kMostDescriptors = 8, kMostArguments = 64 };

typedef struct Child {
    uint64_t id;
    pid_t pid;
    bool ended;
    int status;
    xpc_connection_t peer;
    xpc_object_t waiting; // replies to send when it ends
    struct Child* next;
} Child;

static dispatch_queue_t children_queue; // the list, and every change to a child
static Child* children;
static uint64_t next_id = 1;
static char folder[PATH_MAX];

static Child* find(xpc_connection_t peer, uint64_t id) {
    for (Child* child = children; child != NULL; child = child->next) {
        if (child->id == id && child->peer == peer) {
            return child;
        }
    }
    return NULL;
}

static void forget(Child* gone) {
    for (Child** link = &children; *link != NULL; link = &(*link)->next) {
        if (*link == gone) {
            *link = gone->next;
            xpc_release(gone->waiting);
            free(gone);
            return;
        }
    }
}

// Waits for a child on a thread of its own, then answers what waits for it.
static void watch(Child* child) {
    const pid_t pid = child->pid;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      int status = 0;
      while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
      }
      dispatch_async(children_queue, ^{
        child->ended = true;
        child->status = status;
        const bool waited = xpc_array_get_count(child->waiting) > 0;
        xpc_array_apply(child->waiting, ^bool(size_t index, xpc_object_t reply) {
          (void)index;
          xpc_dictionary_set_int64(reply, "status", status);
          xpc_connection_send_message(child->peer, reply);
          return true;
        });
        // Kept until its app asks for its end, or forgotten: told, or its app gone.
        if (waited || child->peer == NULL) {
            forget(child);
        }
      });
    });
}

static bool allowed(const char* name) {
    for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; ++i) {
        if (strcmp(name, kNames[i]) == 0) {
            return true;
        }
    }
    return false;
}

// Starts a helper: its id, or an error in `reply`.
static void start(xpc_connection_t peer, xpc_object_t message, xpc_object_t reply) {
    const char* name = xpc_dictionary_get_string(message, "name");
    xpc_object_t arguments = xpc_dictionary_get_value(message, "arguments");
    xpc_object_t descriptors = xpc_dictionary_get_value(message, "descriptors");
    if (name == NULL || !allowed(name) || arguments == NULL ||
        xpc_get_type(arguments) != XPC_TYPE_ARRAY ||
        xpc_array_get_count(arguments) > kMostArguments || descriptors == NULL ||
        xpc_get_type(descriptors) != XPC_TYPE_ARRAY ||
        xpc_array_get_count(descriptors) > kMostDescriptors) {
        xpc_dictionary_set_string(reply, "error", "This helper is not one the service starts.");
        return;
    }
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    const size_t count = xpc_array_get_count(arguments);
    char* argv[kMostArguments + 2] = {path};
    for (size_t i = 0; i < count; ++i) {
        const char* argument = xpc_array_get_string(arguments, i);
        argv[i + 1] = (char*)(argument != NULL ? argument : "");
    }
    argv[count + 1] = NULL;

    // Each is moved above the numbers they become first, so no dup2 overwrites another's.
    int high[kMostDescriptors];
    int numbers[kMostDescriptors];
    size_t given = 0;
    bool fine = true;
    for (size_t i = 0; fine && i < xpc_array_get_count(descriptors); ++i) {
        xpc_object_t entry = xpc_array_get_value(descriptors, i);
        const int fd =
            xpc_get_type(entry) == XPC_TYPE_DICTIONARY ? xpc_dictionary_dup_fd(entry, "fd") : -1;
        const int64_t number = fd >= 0 ? xpc_dictionary_get_int64(entry, "number") : -1;
        if (fd < 0 || number < 0 || number >= kFirstHighFd) {
            fine = false;
        } else {
            high[given] = fcntl(fd, F_DUPFD_CLOEXEC, kFirstHighFd);
            numbers[given] = (int)number;
            fine = high[given] >= 0;
            given += fine ? 1 : 0;
        }
        if (fd >= 0) {
            close(fd);
        }
    }
    if (!fine) {
        for (size_t i = 0; i < given; ++i) {
            close(high[i]);
        }
        xpc_dictionary_set_string(reply, "error", "Its descriptors could not be passed.");
        return;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    for (size_t i = 0; i < given; ++i) {
        posix_spawn_file_actions_adddup2(&actions, high[i], numbers[i]);
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    pid_t pid = 0;
    const int status = posix_spawn(&pid, path, &actions, &attributes, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    for (size_t i = 0; i < given; ++i) {
        close(high[i]);
    }
    if (status != 0) {
        xpc_dictionary_set_string(reply, "error", strerror(status));
        return;
    }
    Child* child = calloc(1, sizeof *child);
    child->pid = pid;
    child->peer = peer;
    child->waiting = xpc_array_create(NULL, 0);
    dispatch_sync(children_queue, ^{
      child->id = next_id++;
      child->next = children;
      children = child;
    });
    xpc_dictionary_set_uint64(reply, "id", child->id);
    watch(child);
}

static void received(xpc_connection_t peer, xpc_object_t message) {
    const char* op = xpc_dictionary_get_string(message, "op");
    if (op == NULL) {
        return;
    }
    if (strcmp(op, "start") == 0) {
        xpc_object_t reply = xpc_dictionary_create_reply(message);
        if (reply != NULL) {
            start(peer, message, reply);
            xpc_connection_send_message(peer, reply);
            xpc_release(reply);
        }
        return;
    }
    const uint64_t id = xpc_dictionary_get_uint64(message, "id");
    if (strcmp(op, "signal") == 0) {
        const int number = (int)xpc_dictionary_get_int64(message, "signal");
        dispatch_async(children_queue, ^{
          Child* child = find(peer, id);
          if (child != NULL && !child->ended && (number == SIGTERM || number == SIGKILL)) {
              kill(child->pid, number);
          }
        });
    } else if (strcmp(op, "wait") == 0) {
        xpc_object_t reply = xpc_dictionary_create_reply(message);
        if (reply == NULL) {
            return;
        }
        dispatch_async(children_queue, ^{
          Child* child = find(peer, id);
          if (child == NULL || child->ended) {
              xpc_dictionary_set_int64(reply, "status", child != NULL ? child->status : SIGKILL);
              xpc_connection_send_message(peer, reply);
              if (child != NULL) {
                  forget(child);
              }
          } else {
              xpc_array_append_value(child->waiting, reply);
          }
          xpc_release(reply);
        });
    }
}

// The app went: its helpers go too, and what it left is forgotten.
static void left(xpc_connection_t peer) {
    dispatch_async(children_queue, ^{
      Child* child = children;
      while (child != NULL) {
          Child* next = child->next;
          if (child->peer == peer) {
              if (child->ended) {
                  forget(child);
              } else {
                  kill(child->pid, SIGKILL);
                  child->peer = NULL; // forgotten once it has ended, with no one to tell
                  xpc_release(child->waiting);
                  child->waiting = xpc_array_create(NULL, 0);
              }
          }
          child = next;
      }
      xpc_release(peer);
    });
}

static void connected(xpc_connection_t peer) {
    xpc_retain(peer); // its children hold it, until it goes
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
      if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) {
          received(peer, event);
      } else if (event == XPC_ERROR_CONNECTION_INVALID) {
          left(peer);
      }
    });
    xpc_connection_resume(peer);
}

int main(void) {
    char executable[PATH_MAX];
    uint32_t size = sizeof executable;
    char resolved[PATH_MAX];
    if (_NSGetExecutablePath(executable, &size) != 0 || realpath(executable, resolved) == NULL) {
        return 1;
    }
    strlcpy(folder, dirname(resolved), sizeof folder);
    children_queue = dispatch_queue_create("geo.helpers", DISPATCH_QUEUE_SERIAL);
    xpc_main(connected);
}
