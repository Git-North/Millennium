#include "mep/crash_event_bus.h"
#include "millennium/child_process.h"
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <spawn.h>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;
using namespace std::chrono_literals;

static void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

static pid_t wait_child(pid_t pid, int* status, int options)
{
    pid_t result;
    do {
        result = waitpid(pid, status, options);
    } while (result < 0 && errno == EINTR);
    return result;
}

// This guard can signal only an unreaped child created by this test.
struct child_guard
{
    pid_t pid{-1};
    int fd{-1};
    ~child_guard()
    {
        if (fd >= 0) close(fd);
        int status;
        if (pid > 0 && wait_child(pid, &status, WNOHANG) == 0) {
            kill(pid, SIGKILL);
            wait_child(pid, &status, 0);
        }
    }
};

static int run_child(const std::string& mode)
{
    // Bound fixture lifetime even if a timed-out test parent cannot run its guard.
    signal(SIGALRM, SIG_DFL);
    alarm(10);
    if (mode == "stubborn") signal(SIGTERM, SIG_IGN);
    else signal(SIGTERM, SIG_DFL);

    nlohmann::json request;
    if (!plugin_ipc::read_msg(3, request) || request.value("method", "") != plugin_ipc::parent_method::SHUTDOWN) return 2;
    const nlohmann::json response = {
        {"type", plugin_ipc::TYPE_RESPONSE}, {"id", request.at("id")}, {"result", {{"ok", true}}}
    };
    if (!plugin_ipc::write_msg(3, response)) return 3;
    close(3);
    if (mode == "zombie" || mode == "reaped") return 0;
    // Remain alive after the RPC reply to exercise the parent's termination policy.
    for (;;) pause();
}

static void run_parent(const std::string& executable, const std::string& mode)
{
    int sockets[2];
    require(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0, "socketpair failed");
    child_guard child;
    child.fd = sockets[0];
    posix_spawn_file_actions_t actions;
    require(posix_spawn_file_actions_init(&actions) == 0, "spawn actions failed");
    require(posix_spawn_file_actions_addclose(&actions, sockets[0]) == 0, "spawn close action failed");
    require(posix_spawn_file_actions_adddup2(&actions, sockets[1], 3) == 0, "spawn dup action failed");
    if (sockets[1] != 3) require(posix_spawn_file_actions_addclose(&actions, sockets[1]) == 0, "spawn close action failed");
    char* args[] = {const_cast<char*>(executable.c_str()), const_cast<char*>("--child"), const_cast<char*>(mode.c_str()), nullptr};
    const int spawned = posix_spawn(&child.pid, executable.c_str(), &actions, nullptr, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(sockets[1]);
    require(spawned == 0, "posix_spawn failed");

    auto process = std::make_unique<PluginProcess>("shutdown-test", "", child.fd, child.pid);
    child.fd = -1; // PluginProcess owns this endpoint now.
    process->shutdown();

    if (mode == "zombie") {
        siginfo_t info{};
        int result;
        do {
            result = waitid(P_PID, child.pid, &info, WEXITED | WNOWAIT);
        } while (result < 0 && errno == EINTR);
        require(result == 0 && info.si_code == CLD_EXITED && info.si_status == 0, "Could not leave child as a zombie");
    } else if (mode == "reaped") {
        int status;
        require(wait_child(child.pid, &status, 0) == child.pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "Could not reap fixture child");
    }

    const auto start = std::chrono::steady_clock::now();
    process.reset();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::cout << mode << " destruction: " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms\n";

    int status;
    require(wait_child(child.pid, &status, WNOHANG) == -1 && errno == ECHILD, "Destructor did not reap child");
    if (mode == "stubborn") {
        require(elapsed >= 2800ms && elapsed < 5s, "Termination grace period changed");
    } else {
        require(elapsed < 1s, "Destructor waited for an already terminated child");
    }
}

// Stands in for the plugin host when spawn_plugin_process() starts this executable with a socket path.
static int run_host(const std::string& socket_path)
{
    alarm(10);
    signal(SIGUSR2, [](int) { _exit(1); });

    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    socket_path.copy(address.sun_path, sizeof(address.sun_path) - 1);
    if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return 2;

    for (;;) {
        nlohmann::json request;
        if (!plugin_ipc::read_msg(fd, request)) return 0;
        plugin_ipc::write_msg(fd, {{"type", plugin_ipc::TYPE_RESPONSE}, {"id", request.at("id")}, {"result", {{"ok", true}}}});
    }
}

// The crash dialog reads exit_code as a signal only when signaled is set, so both must match how the host ended.
static void run_crash_status(const std::string& executable)
{
    std::mutex mutex;
    std::vector<mep::crash_event> crashes;
    const int listener = mep::crash_event_bus::instance().add_listener([&](const mep::crash_event& event)
    {
        std::lock_guard<std::mutex> lock(mutex);
        crashes.push_back(event);
    });
    const auto crash_after = [&](const std::string& name, const std::function<void(pid_t)>& end) -> mep::crash_event
    {
        const auto process = spawn_plugin_process(name, executable, "/tmp/millennium-child-test-" + std::to_string(getpid()) + ".sock", nlohmann::json::object());
        require(process != nullptr, "Host did not start");
        end(process->pid());
        for (int i = 0; i < 100; ++i) {
            std::this_thread::sleep_for(50ms);
            std::lock_guard<std::mutex> lock(mutex);
            if (!crashes.empty() && crashes.back().plugin_name == name) return crashes.back();
        }
        throw std::runtime_error("A crash was not reported");
    };

    const auto killed = crash_after("killed", [](pid_t pid) { kill(pid, SIGKILL); });
    require(killed.signaled && killed.exit_code == SIGKILL, "A killed host was not reported with its signal");

    // SIGUSR2 makes the host exit with status 1, the same number as SIGHUP.
    const auto exited = crash_after("exited", [](pid_t pid) { kill(pid, SIGUSR2); });
    require(!exited.signaled && exited.exit_code == 1, "An exit status was reported as a signal");

    mep::crash_event_bus::instance().remove_listener(listener);
    require(crashes.size() == 2, "A crash was reported more than once");
}

int main(int argc, char** argv)
{
    const rlimit no_core{0, 0};
    setrlimit(RLIMIT_CORE, &no_core);
    if (argc == 3 && std::string(argv[1]) == "--child") return run_child(argv[2]);
    if (argc == 2 && std::string(argv[1]).ends_with(".sock")) return run_host(argv[1]);
    try {
        require(argc == 2, "Expected a test mode");
        const std::string mode(argv[1]);
        require(mode == "zombie" || mode == "reaped" || mode == "sigterm" || mode == "stubborn" || mode == "crash-status", "Unknown mode");
        const std::string executable = std::filesystem::absolute(argv[0]).string();
        if (mode == "crash-status") run_crash_status(executable);
        else run_parent(executable, mode);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
