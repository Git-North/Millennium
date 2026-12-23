#include <catch2/catch_test_macros.hpp>

#include "head/entry_point.h"
#include "head/plugin_mgr.h"
#include "head/webkit.h"
#include "mep/crash_event_bus.h"
#include "millennium/environment.h"
#include "millennium/http_hooks.h"
#include "millennium/life_cycle.h"
#include "millennium/millennium_updater.h"
#include "millennium/plugin_loader.h"
#include "millennium/plugin_manager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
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

static void write_plugin(const std::string& name, const std::string& main_lua, const std::string& folder_name = "", const std::string& version = "")
{
    const auto folder = test_home() / "plugins" / (folder_name.empty() ? name : folder_name);
    std::filesystem::create_directories(folder / "backend");
    std::ofstream(folder / "plugin.json") << std::format(R"({{ "name": "{0}", "description": "", "common_name": "{0}", "backendType": "lua"{1} }})", name,
                                                        version.empty() ? "" : std::format(R"(, "version": "{}")", version));
    std::ofstream(folder / "backend" / "main.lua") << main_lua;
}

// The smallest .star file Millennium reads: a header, one table entry and the metadata.
static void write_star_plugin(const std::string& file_name, const std::string& name, const std::string& version)
{
    const auto metadata = nlohmann::json::to_msgpack({ { "id", name }, { "name", name }, { "version", version }, { "sourceCommit", version } });
    std::vector<uint8_t> file(12 + 256);
    const std::string magic = "STAR";
    std::copy(magic.begin(), magic.end(), file.begin());
    file[4] = 2; // format version
    file[6] = 1; // number of sections
    file[12] = 1; // the section's kind: metadata
    file[12 + 8] = static_cast<uint8_t>(file.size() & 0xff); // where it starts
    file[12 + 9] = static_cast<uint8_t>(file.size() >> 8);
    REQUIRE(metadata.size() < 256);
    file[12 + 16] = static_cast<uint8_t>(metadata.size());
    file.insert(file.end(), metadata.begin(), metadata.end());
    std::ofstream(test_home() / "plugins" / file_name, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
}

// Adds `name` to a file when it starts.
static std::string plugin_that_reports_its_start(const std::filesystem::path& starts, const std::string& name)
{
    return std::format(R"(
local millennium = require("millennium")
return {{
    on_load = function()
        local file = assert(io.open("{}", "a"))
        file:write("{}\n")
        file:close()
        millennium.ready()
    end,
}}
)", starts.string(), name);
}

static std::vector<std::string> started_plugins(const std::filesystem::path& starts)
{
    std::vector<std::string> names;
    std::ifstream file(starts);
    for (std::string line; std::getline(file, line);) names.push_back(line);
    return names;
}

// Which copy runs must not depend on the order in which the file system lists the folders.
TEST_CASE("of a plugin installed twice, the newest copy is used", "[plugin_loading]")
{
    struct copy
    {
        std::string folder, version;
    };
    const auto used_folder = [](const copy& first, const copy& second)
    {
        for (const auto& [folder, version] : { first, second }) write_plugin("copied", "return {}", folder, version);
        std::vector<std::string> folders;
        for (const auto& plugin : plugin_manager().get_all_plugins()) {
            if (plugin.plugin_name == "copied") folders.push_back(plugin.plugin_base_dir.filename().string());
        }
        for (const auto& folder : { first.folder, second.folder }) std::filesystem::remove_all(test_home() / "plugins" / folder);
        REQUIRE(folders.size() == 1);
        return folders.front();
    };

    // The higher version wins. As text, "1.9.0" would come after "1.10.0".
    CHECK(used_folder({ "copied-a", "1.9.0" }, { "copied-b", "1.10.0" }) == "copied-b");
    CHECK(used_folder({ "copied-a", "1.10.0" }, { "copied-b", "1.9.0" }) == "copied-a");
    CHECK(used_folder({ "copied-a", "v1.0.0" }, { "copied-b", "1.0.1" }) == "copied-b");
    CHECK(used_folder({ "copied-a", "1.0.0" }, { "copied-b", "V1.0.1" }) == "copied-b");
    // A version that can't be read loses to one that can.
    CHECK(used_folder({ "copied-a", "" }, { "copied-b", "0.1.0" }) == "copied-b");
    CHECK(used_folder({ "copied-a", "0.1.0" }, { "copied-b", "latest" }) == "copied-a");
    // Otherwise the folder name that sorts first, which is the original's next to a "copied (1)" or "copied-backup".
    CHECK(used_folder({ "copied-backup", "1.0.0" }, { "copied", "1.0.0" }) == "copied");
    CHECK(used_folder({ "copied", "" }, { "copied (1)", "" }) == "copied");
}

// An update that was cut short leaves its download in the plugins folder. It is newer than the installed copy.
TEST_CASE("the leftover download of an update is not used as a plugin", "[plugin_loading]")
{
    const std::string leftover = "__tmp_0b7e.star", leftover_folder = "__tmp_1c8f";
    write_star_plugin("updated.star", "updated", "1.0.0");
    write_star_plugin(leftover, "updated", "2.0.0");
    write_plugin("updated", "return {}", leftover_folder, "3.0.0");

    std::vector<std::string> files;
    for (const auto& plugin : plugin_manager().get_all_plugins()) {
        if (plugin.plugin_name == "updated") files.push_back(plugin.plugin_base_dir.filename().string());
    }
    for (const auto& name : { std::string("updated.star"), leftover, leftover_folder }) std::filesystem::remove_all(test_home() / "plugins" / name);
    CHECK(files == std::vector<std::string>{ "updated.star" });
}

// Updating the ignored copy could make it the newest one, so that a different copy runs after an update.
TEST_CASE("updates are only looked up for the copy of a plugin that is used", "[plugin_loading]")
{
    for (const auto& [folder, version] : { std::pair{ "offered-old", "1.0.0" }, { "offered-new", "2.0.0" } }) {
        write_plugin("offered", "return {}", folder, version);
        std::ofstream(test_home() / "plugins" / folder / "metadata.json") << std::format(R"({{ "id": "{0}", "commit": "{0}" }})", version);
    }
    write_star_plugin("offered-star-old.star", "offered-star", "1.0.0");
    write_star_plugin("offered-star-new.star", "offered-star", "2.0.0");

    head::plugin_installer installer({}, std::make_shared<plugin_manager>(), nullptr);
    const auto folders = installer.get_updater_request_body(), stars = installer.get_star_updater_request_body();
    for (const auto* name : { "offered-old", "offered-new", "offered-star-old.star", "offered-star-new.star" }) std::filesystem::remove_all(test_home() / "plugins" / name);

    CHECK(folders == nlohmann::json::array({ { { "id", "2.0.0" }, { "commit", "2.0.0" }, { "name", "offered-new" } } }));
    CHECK(stars == nlohmann::json::array({ { { "id", "offered-star" }, { "commit", "2.0.0" }, { "name", "offered-star-new" } } }));
}

// An old copy of a plugin next to the new one. Counting both means waiting forever for a
// second report, so that no plugin's frontend is loaded.
TEST_CASE("a plugin installed twice starts once and doesn't hold up the frontend", "[plugin_loading]")
{
    const auto starts = test_home() / "twin-starts";
    write_plugin("twin", plugin_that_reports_its_start(starts, "old"), "twin-a", "1.0.0");
    write_plugin("twin", plugin_that_reports_its_start(starts, "new"), "twin-b", "2.0.0");
    auto plugins = std::make_shared<plugin_manager>();
    plugins->set_plugin_enabled("twin", true);

    auto loader = std::make_shared<plugin_loader>(plugins, std::make_shared<millennium_updater>());
    std::atomic<int> ready_calls = 0;
    loader->get_backend_event_dispatcher()->on_all_backends_ready([&ready_calls] { ++ready_calls; });
    REQUIRE(ready_calls == 0);

    loader->start_plugin_backends();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ready_calls == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(ready_calls == 1);
    CHECK(loader->get_backend_manager()->is_any_backend_running("twin"));
    CHECK(started_plugins(starts) == std::vector<std::string>{ "new" });

    loader->shutdown();
    plugins->set_plugin_enabled("twin", false);
}

// A socket path holds about 100 characters, so the end of a long plugin name is cut off.
TEST_CASE("plugins with long, similar names both start", "[plugin_loading]")
{
    const std::string first = std::string(110, 'n') + "-1", second = std::string(110, 'n') + "-2";
    auto plugins = std::make_shared<plugin_manager>();
    for (const auto& name : { first, second }) {
        write_plugin(name, "return {}");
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
    write_plugin("killed", "return {}");
    write_plugin("exited", "return {}");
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
