#include <catch2/catch_test_macros.hpp>

#include "head/entry_point.h"
#include "head/webkit.h"
#include "mep/crash_event_bus.h"
#include "millennium/environment.h"
#include "millennium/http_hooks.h"
#include "millennium/millennium_updater.h"
#include "millennium/plugin_loader.h"
#include "millennium/plugin_manager.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

#ifdef __APPLE__ // the hook list holds std::regex, which can't be freed here on Linux: Millennium has its own C++ runtime there
// Plugins call add_browser_css/js, each on its own IPC thread. Without a lock the registry
// loses hooks or corrupts its memory.
TEST_CASE("browser hooks added by several plugins at once are all registered", "[plugin_loading]")
{
    constexpr size_t plugin_count = 8, hooks_per_plugin = 500;
    auto plugins = std::make_shared<plugin_manager>();
    auto network = std::make_shared<network_hook_ctl>(plugins);
    head::theme_webkit_mgr hooks(plugins, network);

    std::vector<std::vector<unsigned long long>> ids(plugin_count);
    {
        std::vector<std::jthread> threads;
        for (auto& own_ids : ids) {
            threads.emplace_back([&]
            {
                for (size_t i = 0; i < hooks_per_plugin; ++i) {
                    own_ids.push_back(hooks.add_browser_hook("test.css", "a"));
                }
            });
        }
    }

    CHECK(network->get_hook_list().size() == plugin_count * hooks_per_plugin);
    size_t removed = 0;
    for (const auto& own_ids : ids) {
        for (const auto id : own_ids) {
            removed += hooks.remove_browser_hook(id);
        }
    }
    CHECK(removed == plugin_count * hooks_per_plugin);
    CHECK(network->get_hook_list().empty());
}
#endif

// Millennium's folders for the loader tests, made on first use and shared by them, as the config is read only once.
static const std::filesystem::path& test_home()
{
    static const auto home = []
    {
        auto path = std::filesystem::path(platform::environment::get("HOME")) / "loader-tests";
        std::filesystem::remove_all(path);
        for (const auto& [name, folder] : { std::pair{ "MILLENNIUM__CONFIG_PATH", "config" }, { "MILLENNIUM__PLUGINS_PATH", "plugins" }, { "MILLENNIUM__LOGS_PATH", "logs" } }) {
            std::filesystem::create_directories(path / folder);
            platform::environment::set(name, (path / folder).string());
        }
        // No update check, so the tests need no network.
        std::ofstream(path / "config" / "config.json") << R"({ "general": { "checkForPluginAndThemeUpdates": false } })";
        return path;
    }();
    return home;
}

static void write_plugin(const std::string& name)
{
    const auto folder = test_home() / "plugins" / name;
    std::filesystem::create_directories(folder / "backend");
    std::ofstream(folder / "plugin.json") << std::format(R"({{ "name": "{0}", "description": "", "common_name": "{0}", "backendType": "lua" }})", name);
    std::ofstream(folder / "backend" / "main.lua") << "return {}";
}

// A socket path holds about 100 characters, so the end of a long plugin name is cut off.
TEST_CASE("plugins with long, similar names both start", "[plugin_loading]")
{
    const std::string first = std::string(110, 'n') + "-1", second = std::string(110, 'n') + "-2";
    auto plugins = std::make_shared<plugin_manager>();
    for (const auto& name : { first, second }) {
        write_plugin(name);
        plugins->set_plugin_enabled(name, true);
    }

    auto loader = std::make_shared<plugin_loader>(plugins, std::make_shared<millennium_updater>());
    loader->start_plugin_backends();
    CHECK(loader->get_backend_manager()->is_any_backend_running(first));
    CHECK(loader->get_backend_manager()->is_any_backend_running(second));

    loader->shutdown();
    for (const auto& name : { first, second }) plugins->set_plugin_enabled(name, false);

    size_t left_behind = 0;
    for (const auto& file : std::filesystem::directory_iterator("/tmp")) {
        left_behind += file.path().filename().string().starts_with(std::format("millennium-plugin-{}-", getpid()));
    }
    CHECK(left_behind == 0);
}

// The crash dialog labels exit_code as a signal only if this flag reaches it, by whichever call it asks through.
TEST_CASE("the frontend is told whether a crash was a signal", "[plugin_loading]")
{
    write_plugin("killed");
    write_plugin("exited");
    auto& bus = mep::crash_event_bus::instance();
    bus.notify({ "killed", 9, "", {}, true });
    bus.notify({ "exited", 1, "" });

    auto loader = std::make_shared<plugin_loader>(std::make_shared<plugin_manager>(), std::make_shared<millennium_updater>());
    const auto backend = loader->get_millennium_backend();
    const auto check = [](const builtin_payload& crashes)
    {
        REQUIRE(crashes.size() == 2);
        for (const auto& crash : crashes) {
            const bool killed = crash.at("plugin") == "killed";
            CHECK(crash.at("signaled") == killed);
            CHECK(crash.at("exitCode") == (killed ? 9 : 1));
        }
    };
    check(backend->ipc_message_hdlr("Core_GetPendingCrashes", {}));
    check(backend->ipc_message_hdlr("Core_GetStartConfig", {}).at("pendingCrashes"));

    builtin_payload listed = builtin_payload::array();
    for (const auto& plugin : backend->ipc_message_hdlr("Core_FindAllPlugins", {})) {
        if (!plugin.at("crash").is_null()) listed.push_back(plugin.at("crash"));
    }
    check(listed);

    bus.acknowledge_crash("killed");
    bus.acknowledge_crash("exited");
    loader->shutdown();
}
