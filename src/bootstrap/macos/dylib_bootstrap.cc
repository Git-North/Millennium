#include <dlfcn.h>
#include <libgen.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <os/log.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <string>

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

// Whether a ':'-separated library list already has this exact path.
static bool has_entry(const std::string& inserts, const std::string& path)
{
    for (size_t start = 0; start <= inserts.size();) {
        size_t end = inserts.find(':', start);
        if (end == std::string::npos) end = inserts.size();
        if (inserts.compare(start, end - start, path) == 0) return true;
        start = end + 1;
    }
    return false;
}

// Whether dyld has this file loaded. Paths are compared after realpath, since
// dyld may report an image under a different spelling than the variable used.
static bool is_loaded_image(const std::string& path)
{
    char wanted[PATH_MAX], image[PATH_MAX];
    if (!realpath(path.c_str(), wanted)) return false;
    for (uint32_t index = 0, count = _dyld_image_count(); index < count; ++index) {
        const char* name = _dyld_get_image_name(index);
        if (name && realpath(name, image) && strcmp(image, wanted) == 0) return true;
    }
    return false;
}

// Returns, ':'-separated, the libraries dyld inserted into steam_osx at launch
// that `inserts` does not list. They are read from the environment the kernel
// recorded for the process (KERN_PROCARGS2) and kept only if they are loaded.
// Some tools insert themselves into Steam and then unset DYLD_INSERT_LIBRARIES,
// adding their entry back only to children whose environment has none. Once the
// child hook is in the variable they back off, so without this the respawned
// CEF browser would come up without them.
static std::string launch_inserts_left_out(const std::string& inserts)
{
    std::string missing;
    int mib[3] = { CTL_KERN, KERN_PROCARGS2, getpid() };
    size_t size = 0;
    if (sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size <= sizeof(int)) return missing;
    std::string args(size, '\0');
    if (sysctl(mib, 3, args.data(), &size, nullptr, 0) != 0 || size <= sizeof(int)) return missing;

    // Layout: argc, the executable path, NUL padding, argv, then envp.
    int argc = 0;
    memcpy(&argc, args.data(), sizeof(argc));
    const char* cursor = args.data() + sizeof(int);
    const char* const end = args.data() + size;
    cursor += strnlen(cursor, end - cursor);
    while (cursor < end && *cursor == '\0') ++cursor;
    for (int index = 0; index < argc && cursor < end; ++index) cursor += strnlen(cursor, end - cursor) + 1;

    static const char key[] = "DYLD_INSERT_LIBRARIES=";
    for (; cursor < end; cursor += strnlen(cursor, end - cursor) + 1) {
        const size_t length = strnlen(cursor, end - cursor);
        if (length < sizeof(key) - 1 || strncmp(cursor, key, sizeof(key) - 1) != 0) continue;
        const std::string value(cursor + sizeof(key) - 1, cursor + length);
        for (size_t start = 0; start <= value.size();) {
            size_t stop = value.find(':', start);
            if (stop == std::string::npos) stop = value.size();
            const std::string path = value.substr(start, stop - start);
            if (!path.empty() && !has_entry(inserts, path) && !has_entry(missing, path) && is_loaded_image(path)) {
                missing += missing.empty() ? path : ":" + path;
                os_log(g_log, "passing %{public}s, inserted at launch, on to the CEF helpers", path.c_str());
            }
            start = stop + 1;
        }
        break;
    }
    return missing;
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
    // Libraries inserted at launch that have since left the variable are handed
    // to the child hook in a variable of their own. The hook relaunches only the
    // Steam Helper processes with them inserted; every other child, such as an
    // arm64e app that dyld would kill over a library without that slice, never
    // sees them. Loading them with dlopen in the helper instead would come too
    // late for libraries that interpose, since dyld applies interposing at launch.
    if (const std::string left_out = launch_inserts_left_out(inserts); !left_out.empty()) {
        setenv("MILLENNIUM_LAUNCH_INSERTS", left_out.c_str(), 1);
    } else {
        unsetenv("MILLENNIUM_LAUNCH_INSERTS");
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

    relaunch_cef_browser();
}

__attribute__((destructor)) static void bootstrap_cleanup()
{
    if (!g_millennium_handle) return;
    if (auto stop = (millennium_entry_t)dlsym(g_millennium_handle, "StopMillennium")) stop();
    dlclose(g_millennium_handle);
    g_millennium_handle = nullptr;
}
