// Inserted with DYLD_INSERT_LIBRARIES into the processes steam_osx spawns. In the
// CEF browser it loads hhx64 and hands it cef_browser_host_create_browser, which
// Steam Helper resolves through dlsym; elsewhere it only forwards dlsym. Every
// process drops it from the variable, so it never reaches a second generation.
// It also relaunches Steam Helper processes with the libraries the bootstrap
// lists in MILLENNIUM_LAUNCH_INSERTS; no other process loads them.
#include <crt_externs.h>
#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/utils.h>
#include <os/log.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DYLD_INTERPOSE(replacement, replacee)                                                                                                                                      \
    __attribute__((used)) static struct                                                                                                                                            \
    {                                                                                                                                                                              \
        const void* replacement;                                                                                                                                                   \
        const void* replacee;                                                                                                                                                      \
    } interpose_##replacee __attribute__((section("__DATA,__interpose"))) = { (const void*)&replacement, (const void*)&replacee }

static const char kCreateBrowser[] = "cef_browser_host_create_browser";

// hhx64's millennium_hook_cef_export: takes the real export, returns its replacement.
static void* (*g_hook_export)(void* real);

// dyld does not interpose this image's own calls, so `dlsym` here is the real one.
// Every other lookup is a tail call, which keeps the caller's return address and
// with it RTLD_NEXT / RTLD_SELF semantics.
static void* millennium_dlsym(void* handle, const char* symbol)
{
    if (g_hook_export && symbol && strcmp(symbol, kCreateBrowser) == 0) {
        void* real = dlsym(handle, symbol);
        return real ? g_hook_export(real) : NULL;
    }
    __attribute__((musttail)) return dlsym(handle, symbol);
}
DYLD_INTERPOSE(millennium_dlsym, dlsym);

// Remove this library from DYLD_INSERT_LIBRARIES, keeping any other entries.
static void drop_self_from_inserts(void)
{
    const char* inserts = getenv("DYLD_INSERT_LIBRARIES");
    Dl_info info;
    char self[PATH_MAX];
    if (!inserts || !dladdr((void*)drop_self_from_inserts, &info) || !realpath(info.dli_fname, self)) return;

    char* list = strdup(inserts);
    if (!list) return;
    char* next = list;
    char* out = list;
    char* entry;
    while ((entry = strsep(&next, ":"))) {
        char resolved[PATH_MAX];
        if (realpath(entry, resolved) && strcmp(resolved, self) == 0) continue;

        size_t length = strlen(entry);
        memmove(out, entry, length);
        out += length;
        *out++ = ':';
    }
    if (out != list) {
        out[-1] = '\0';
        setenv("DYLD_INSERT_LIBRARIES", list, 1);
    } else {
        unsetenv("DYLD_INSERT_LIBRARIES");
    }
    free(list);
}

static const char kLaunchInserts[] = "MILLENNIUM_LAUNCH_INSERTS";

// Steam's CEF processes run from "Steam Helper.app" or one of its variants such
// as "Steam Helper (Renderer).app". Matched by bundle path, so no list of
// libraries or tools is needed.
static int is_steam_helper(const char* path)
{
    const char* name = strrchr(path, '/');
    if (!name || strncmp(name + 1, "Steam Helper", 12) != 0) return 0;
    const char* bundle = strstr(path, "/Steam Helper");
    return bundle && strstr(bundle, ".app/Contents/MacOS/") != NULL;
}

// Whether dyld already has this resolved path loaded.
static int is_loaded(const char* resolved)
{
    char image[PATH_MAX];
    for (uint32_t index = 0, count = _dyld_image_count(); index < count; ++index) {
        const char* name = _dyld_get_image_name(index);
        if (name && realpath(name, image) && strcmp(image, resolved) == 0) return 1;
    }
    return 0;
}

// Whether dyld would find a slice of this library for this process. Without
// one dyld kills the relaunched helper, and Steam would respawn it into the
// same fate.
static int has_loadable_slice(const char* path)
{
    if (__builtin_available(macOS 13.0, *)) return macho_best_slice(path, NULL) == 0;
    return 1;
}

// Takes MILLENNIUM_LAUNCH_INSERTS out of the environment, so no process passes
// it on. In a Steam Helper, re-executes the same binary with those libraries
// appended to DYLD_INSERT_LIBRARIES, after this hook, when dyld did not load
// them. The variable is gone by then, so this happens at most once.
static void relaunch_with_launch_inserts(void)
{
    const char* pending = getenv(kLaunchInserts);
    if (!pending) return;
    char* list = strdup(pending);
    unsetenv(kLaunchInserts);
    char exe[PATH_MAX];
    uint32_t size = sizeof(exe);
    if (!list || _NSGetExecutablePath(exe, &size) != 0 || !is_steam_helper(exe)) {
        free(list);
        return;
    }

    const char* current = getenv("DYLD_INSERT_LIBRARIES");
    char* saved = current ? strdup(current) : NULL;
    const size_t capacity = (saved ? strlen(saved) : 0) + strlen(list) + 2;
    char* inserts = malloc(capacity);
    if ((current && !saved) || !inserts) {
        free(saved);
        free(inserts);
        free(list);
        return;
    }
    snprintf(inserts, capacity, "%s", saved ? saved : "");

    int added = 0;
    char* next = list;
    char* entry;
    while ((entry = strsep(&next, ":"))) {
        char resolved[PATH_MAX];
        if (!*entry || !realpath(entry, resolved) || is_loaded(resolved) || !has_loadable_slice(resolved)) continue;
        if (*inserts) strlcat(inserts, ":", capacity);
        strlcat(inserts, entry, capacity);
        added = 1;
    }

    if (added) {
        os_log_t log = os_log_create("app.steambrew.millennium", "child-hook");
        os_log(log, "relaunching %{public}s with the libraries Steam was launched with", exe);
        setenv("DYLD_INSERT_LIBRARIES", inserts, 1);
        execv(exe, *_NSGetArgv());
        os_log_error(log, "could not relaunch %{public}s; going on without them", exe);
        if (saved) {
            setenv("DYLD_INSERT_LIBRARIES", saved, 1);
        } else {
            unsetenv("DYLD_INSERT_LIBRARIES");
        }
    }
    free(saved);
    free(inserts);
    free(list);
}

// The CEF browser is the "Steam Helper" with no --type= switch.
static int is_cef_browser(void)
{
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0) return 0;
    const char* name = strrchr(path, '/');
    if (!name || strcmp(name + 1, "Steam Helper") != 0) return 0;

    char** argv = *_NSGetArgv();
    for (int index = 1; argv[index]; ++index) {
        if (strncmp(argv[index], "--type=", 7) == 0) return 0;
    }
    return 1;
}

__attribute__((constructor)) static void child_hook_init(void)
{
    // Before dropping this hook from the variable, so a relaunch loads it again.
    relaunch_with_launch_inserts();
    drop_self_from_inserts();
    if (!is_cef_browser()) return;

    os_log_t log = os_log_create("app.steambrew.millennium", "child-hook");
    const char* path = getenv("MILLENNIUM_HOOK_HELPER_PATH");
    void* hhx64 = path ? dlopen(path, RTLD_NOW | RTLD_GLOBAL) : NULL;
    if (!hhx64) {
        os_log_error(log, "could not load hhx64 from %{public}s: %{public}s", path ? path : "(unset)", path ? dlerror() : "");
        return;
    }
    g_hook_export = dlsym(hhx64, "millennium_hook_cef_export");
    if (!g_hook_export) os_log_error(log, "hhx64 has no millennium_hook_cef_export");
}
