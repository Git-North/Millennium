#include <catch2/catch_test_macros.hpp>

#include "head/webkit.h"
#include "millennium/http_hooks.h"
#include "millennium/life_cycle.h"
#include "millennium/plugin_manager.h"

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

// Plugins call add_browser_css/js from on_load, each on its own IPC thread. Without a lock the
// registry loses hooks or corrupts its memory.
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

// A plugin started again (after a crash, say) must be waited for, not judged by its previous report.
TEST_CASE("a forgotten plugin report is waited for again", "[plugin_loading]")
{
    using dispatcher_t = backend_event_dispatcher;
    dispatcher_t dispatcher(std::make_shared<plugin_manager>());
    const auto now = [] { return std::chrono::steady_clock::now(); };

    dispatcher.backend_loaded_event_hdlr({ "again", dispatcher_t::backend_ready_event::BACKEND_LOAD_FAILED });
    dispatcher.backend_loaded_event_hdlr({ "other", dispatcher_t::backend_ready_event::BACKEND_LOAD_SUCCESS });
    REQUIRE(dispatcher.wait_for_report("again", now()) == dispatcher_t::backend_ready_event::BACKEND_LOAD_FAILED);

    dispatcher.forget_report("again");
    CHECK_FALSE(dispatcher.wait_for_report("again", now()).has_value());
    CHECK(dispatcher.wait_for_report("other", now()).has_value());

    dispatcher.backend_loaded_event_hdlr({ "again", dispatcher_t::backend_ready_event::BACKEND_LOAD_SUCCESS });
    CHECK(dispatcher.wait_for_report("again", now()) == dispatcher_t::backend_ready_event::BACKEND_LOAD_SUCCESS);
}
