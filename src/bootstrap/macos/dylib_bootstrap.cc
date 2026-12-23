#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <libgen.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <os/log.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

typedef int (*millennium_entry_t)(void);

static void* g_millennium_handle = nullptr;
static os_log_t g_log;

static bool is_steam_main_process()
{
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0) return false;
    const char* name = strrchr(path, '/');
    name = name ? name + 1 : path;
    return strcmp(name, "steam_osx") == 0;
}

// Steam's chromehtml.dylib destroys its CSharedMemStream at exit by locking a
// cross-process semaphore with no timeout. When the Steam Helper left it held,
// steam_osx waits forever after "Shutdown" and swallows SIGTERM. Once exit()
// starts, give it this long and then end the process. The main thread's
// thread_local destructors run before any atexit handler or static destructor,
// so the timer starts before chromehtml's and also bounds StopMillennium. It
// needs no cancelling: this image is never unloaded, and a normal exit ends the
// process, timer thread included.
#ifndef MILLENNIUM_EXIT_DEADLINE_SECONDS
#define MILLENNIUM_EXIT_DEADLINE_SECONDS 15  // the exit test builds its own copy with a shorter one
#endif
static constexpr auto exit_deadline = std::chrono::seconds(MILLENNIUM_EXIT_DEADLINE_SECONDS);

// This release's directory, with a trailing slash. A plain array, because the
// watchdog reads it after exit() may have run static destructors.
static char g_release_dir[PATH_MAX];

// Plugin hosts run from this release's directory. macOS has no parent-death
// signal, and a host stuck in a plugin call does not see its socket close, so
// one the runtime had not stopped yet would outlive steam_osx.
static void kill_plugin_hosts()
{
    if (!g_release_dir[0]) return;
    pid_t children[256];
    const int count = proc_listchildpids(getpid(), children, sizeof(children));  // a pid count, not bytes
    char path[PROC_PIDPATHINFO_MAXSIZE];
    for (int index = 0; index < count; ++index) {
        if (proc_pidpath(children[index], path, sizeof(path)) <= 0) continue;
        if (strncmp(path, g_release_dir, strlen(g_release_dir)) == 0) kill(children[index], SIGKILL);
    }
}

struct exit_watchdog
{
    ~exit_watchdog()
    {
        try {
            std::thread([] {
                std::this_thread::sleep_for(exit_deadline);
                os_log_error(g_log, "Steam did not finish exiting in %lld s; ending it",
                             static_cast<long long>(exit_deadline.count()));
                kill_plugin_hosts();
                _exit(0);
            }).detach();
        } catch (...) {
            // Without a thread the exit is unbounded, as before.
        }
    }
};

static void arm_exit_watchdog(void*)
{
    static thread_local exit_watchdog watchdog;
    (void)&watchdog;
}

// A browser that started before the bootstrap needs a restart to pick up the hook.
// Only the browser Helper is a direct child of steam_osx.
static void relaunch_cef_browser()
{
    pid_t children[256];
    const int count = proc_listchildpids(getpid(), children, sizeof(children));
    char path[PROC_PIDPATHINFO_MAXSIZE];
    for (int index = 0; index < count; ++index) {
        if (proc_pidpath(children[index], path, sizeof(path)) <= 0) continue;
        if (strstr(path, "Steam Helper.app/Contents/MacOS/Steam Helper")) {
            os_log(g_log, "restarting the CEF browser (pid %d) so it loads the child hook", children[index]);
            kill(children[index], SIGKILL);
            return;
        }
    }
}

// Runs StopMillennium once, from whichever exit path gets here first.
static void stop_runtime()
{
    static std::atomic<bool> stopped{ false };
    if (!g_millennium_handle || stopped.exchange(true)) return;
    if (auto stop = (millennium_entry_t)dlsym(g_millennium_handle, "StopMillennium")) stop();
}

// exit() runs the main thread's thread_local destructors before any atexit
// handler or static destructor. bootstrap_cleanup alone is too late: this image
// is dlopen'd into a running steam_osx, so every handler registered after the
// load runs first, including OpenSSL's cleanup and the function-local statics
// the runtime creates while running. The runtime's threads still use those, and
// its teardown frees and logs through them. An exit() interposer would not help
// either, since dyld does not rebind images that were bound before this one.
struct exit_guard
{
    ~exit_guard() { stop_runtime(); }
};

static void arm_exit_guard(void*)
{
    static thread_local exit_guard guard;
    (void)&guard;
}

__attribute__((constructor)) static void bootstrap_init()
{
    if (!is_steam_main_process()) return;
    g_log = os_log_create("app.steambrew.millennium", "bootstrap");

    // Resolve "current" once. An update can switch it while Steam starts.
    Dl_info info;
    char self[PATH_MAX];
    if (!dladdr((void*)bootstrap_init, &info) || !realpath(info.dli_fname, self)) {
        os_log_error(g_log, "could not locate the bootstrap library");
        return;
    }
    const std::string release = std::string(dirname(self)) + '/';
    const auto sibling = [&release](const char* name) -> std::string
    {
        char path[PATH_MAX];
        return realpath((release + name).c_str(), path) ? path : "";
    };
    const std::string runtime = sibling(__MILLENNIUM_OUTPUT_NAME__);
    // The exit watchdog matches plugin hosts against the runtime's directory.
    if (const auto slash = runtime.rfind('/'); slash != std::string::npos) {
        snprintf(g_release_dir, sizeof(g_release_dir), "%s", runtime.substr(0, slash + 1).c_str());
    }
    std::string inserts = sibling(__MILLENNIUM_CHILD_HOOK_OUTPUT_NAME__);
    const std::string helper_hook = sibling(__MILLENNIUM_HOOK_HELPER_OUTPUT_NAME__);
    if (runtime.empty() || inserts.empty() || helper_hook.empty()) {
        os_log_error(g_log, "the staged runtime is incomplete; run `millennium setup`");
        return;
    }

    // Load our hook first so it can remove itself before other libraries copy the list.
    if (const char* existing = getenv("DYLD_INSERT_LIBRARIES"); existing && *existing) {
        inserts += ':';
        inserts += existing;
    }
    setenv("DYLD_INSERT_LIBRARIES", inserts.c_str(), 1);
    setenv("MILLENNIUM_RUNTIME_PATH", runtime.c_str(), 1);
    setenv("MILLENNIUM_HOOK_HELPER_PATH", helper_hook.c_str(), 1);

    // CDP and loopback run over unix sockets the runtime listens on and hhx64 connects to.
    if (const char* home = getenv("HOME"); home && home[0]) {
        const std::string dir = std::string(home) + "/Library/Application Support/Millennium/";
        setenv("MILLENNIUM_CDP_SOCKET", (dir + "cdp.sock").c_str(), 1);
        setenv("MILLENNIUM_LOOPBACK_SOCKET", (dir + "loopback.sock").c_str(), 1);
    }

    g_millennium_handle = dlopen(runtime.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!g_millennium_handle) {
        os_log_error(g_log, "could not load the runtime: %{public}s", dlerror());
        return;
    }

    auto start = (millennium_entry_t)dlsym(g_millennium_handle, "StartMillennium");
    if (!start || start() < 0) {
        os_log_error(g_log, "the runtime failed to start");
        dlclose(g_millennium_handle);
        g_millennium_handle = nullptr;
        return;
    }

    // The guard must belong to the main thread, which is the one that calls exit().
    dispatch_async_f(dispatch_get_main_queue(), nullptr, arm_exit_guard);

    relaunch_cef_browser();

    // The watchdog must belong to the main thread, which is the one that calls exit().
    dispatch_async_f(dispatch_get_main_queue(), nullptr, arm_exit_watchdog);
}

__attribute__((destructor)) static void bootstrap_cleanup()
{
    if (!g_millennium_handle) return;
    // Already done by the exit guard when the main thread called exit().
    stop_runtime();
    dlclose(g_millennium_handle);
    g_millennium_handle = nullptr;
}
