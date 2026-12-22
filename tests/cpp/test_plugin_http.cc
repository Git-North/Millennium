// Requests a plugin makes through its Lua API, against a server that never answers. They run in Millennium, which
// joins their threads when Steam quits. Uses the real loader and plugin host. Each case needs its own process.
#include <catch2/catch_test_macros.hpp>

#include "millennium/environment.h"
#include "millennium/millennium_lifecycle.h"
#include "millennium/millennium_updater.h"
#include "millennium/plugin_loader.h"
#include "silent_server.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace fs = std::filesystem;

// Starts a plugin whose on_load runs `call`, then lets Steam quit while the server holds the request.
static void check_request_ends(const std::string& name, const std::function<std::string(const std::string& url, const std::string& folder)>& call)
{
    silent_server server;
    const fs::path home = fs::path(platform::environment::get("HOME")) / name;
    fs::remove_all(home);
    for (const auto& [variable, folder] : { std::pair{ "MILLENNIUM__CONFIG_PATH", "config" }, { "MILLENNIUM__PLUGINS_PATH", "plugins" }, { "MILLENNIUM__LOGS_PATH", "logs" } }) {
        fs::create_directories(home / folder);
        platform::environment::set(variable, (home / folder).string());
    }

    const fs::path plugin = home / "plugins" / "waiting", result = home / "result";
    fs::create_directories(plugin / "backend");
    std::ofstream(plugin / "plugin.json") << R"({ "name": "waiting", "description": "", "common_name": "waiting", "backendType": "lua" })";
    std::ofstream(plugin / "backend" / "main.lua") << std::format(R"(
local millennium = require("millennium")
local http = require("http")
return {{
    on_load = function()
        local response = {}
        local file = assert(io.open("{}", "w"))
        file:write(response and "answered" or "ended")
        file:close()
        millennium.ready()
    end,
}}
)", call(server.url(), home.string()), result.string());
    // No update check, so the test needs no network.
    std::ofstream(home / "config" / "config.json") << R"({ "general": { "checkForPluginAndThemeUpdates": false }, "plugins": { "enabledPlugins": ["waiting"] } })";

    auto loader = std::make_shared<plugin_loader>(std::make_shared<plugin_manager>(), std::make_shared<millennium_updater>());
    // Not std::async: on Linux the test and Millennium each contain a C++ runtime, and using futures here makes
    // Millennium's own ones call into this copy and crash.
    std::jthread start([&] { loader->start_plugin_backends(); });
    REQUIRE(server.accept_client() != 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK_FALSE(fs::exists(result));

    // Set first on every quit on Windows; the terminate flag is checked in the same place.
    millennium_lifecycle::get().disconnect_frontend.store(true);
    std::string outcome;
    for (int i = 0; i < 50 && outcome.empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::getline(std::ifstream(result) >> std::ws, outcome);
    }
    CHECK(outcome == "ended");
    server.hang_up(); // so that a failure doesn't wait out the request's own timeout
    start.join();
    loader->shutdown();
}

TEST_CASE("a plugin's http.get ends when Steam quits", "[http][shutdown]")
{
    check_request_ends("plugin-http-get", [](const std::string& url, const std::string&) { return std::format(R"(http.get("{}", {{ timeout = 60 }}))", url); });
}

TEST_CASE("a plugin's http.download ends when Steam quits", "[http][shutdown]")
{
    check_request_ends("plugin-http-download", [](const std::string& url, const std::string& folder)
    {
        return std::format(R"(http.download("{}", "{}/file", {{ timeout = 60 }}))", url, folder);
    });
}
