/**
 * ==================================================
 *   _____ _ _ _             _
 *  |     |_| | |___ ___ ___|_|_ _ _____
 *  | | | | | | | -_|   |   | | | |     |
 *  |_|_|_|_|_|_|___|_|_|_|_|_|___|_|_|_|
 *
 * ==================================================
 *
 * Copyright (c) 2026 Project Millennium
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "millennium/plugin_deps.h"
#include "millennium/semver.h"
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using plugin_list = std::vector<std::pair<std::string, std::vector<std::string>>>;

static std::vector<std::string> ordered_names(const plugin_list& plugins, const std::vector<size_t>& order)
{
    std::vector<std::string> names;
    for (const auto index : order) {
        names.push_back(plugins[index].first);
    }
    return names;
}

TEST_CASE("plugin_deps: a list without dependencies keeps its original order", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "charlie", {} },
        { "alpha",   {} },
        { "bravo",   {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "charlie", "alpha", "bravo" });
    REQUIRE(cycle.empty());
}

TEST_CASE("plugin_deps: a chain is ordered dependency-first", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "c", { "b" } },
        { "b", { "a" } },
        { "a", {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "a", "b", "c" });
    REQUIRE(cycle.empty());
}

TEST_CASE("plugin_deps: a diamond keeps unrelated plugins in scan order", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "top",   { "left", "right" } },
        { "left",  { "base" } },
        { "right", { "base" } },
        { "base",  {} },
        { "other", {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "base", "left", "right", "top", "other" });
    REQUIRE(cycle.empty());
}

TEST_CASE("plugin_deps: version ranges in specs are ignored for ordering", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "dependent", { "dependency@>=1.2.0" } },
        { "dependency", {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "dependency", "dependent" });
    REQUIRE(cycle.empty());
}

TEST_CASE("plugin_deps: unknown dependency names do not affect the order", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "first",  { "not-installed" } },
        { "second", {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "first", "second" });
    REQUIRE(cycle.empty());
}

TEST_CASE("plugin_deps: cycle members are appended in scan order and reported", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "ouroboros", { "ouroboros" } },
        { "ping",      { "pong" } },
        { "pong",      { "ping" } },
        { "normal",    {} },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "normal", "ouroboros", "ping", "pong" });
    REQUIRE(cycle == std::vector<std::string>{ "ouroboros", "ping", "pong" });
}

TEST_CASE("plugin_deps: index_by_name keeps the first plugin of a duplicated name", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "alpha", {} },
        { "bravo", {} },
        { "alpha", {} },
    };

    const auto indices = plugin_deps::index_by_name(plugins);

    REQUIRE(indices.size() == 2);
    REQUIRE(indices.at("alpha") == 0);
    REQUIRE(indices.at("bravo") == 1);
}

TEST_CASE("plugin_deps: duplicate plugin names resolve to the first occurrence", "[plugin_deps]")
{
    const plugin_list plugins = {
        { "dependent", { "twin" } },
        { "twin",      {} },
        { "twin",      { "dependent" } },
    };

    std::vector<std::string> cycle;
    const auto order = plugin_deps::resolve_load_order(plugins, cycle);

    /** the edge points at the first "twin"; the second one orders independently */
    REQUIRE(ordered_names(plugins, order) == std::vector<std::string>{ "twin", "dependent", "twin" });
    REQUIRE(cycle.empty());
}

TEST_CASE("semver: satisfies handles every supported operator", "[plugin_deps]")
{
    CHECK(semver::satisfies("1.2.3", ">=1.2.0"));
    CHECK_FALSE(semver::satisfies("1.1.0", ">=1.2.0"));
    CHECK(semver::satisfies("1.2.0", "<=1.2.0"));
    CHECK_FALSE(semver::satisfies("1.2.1", "<=1.2.0"));
    CHECK(semver::satisfies("2.0.0", ">1.9.9"));
    CHECK_FALSE(semver::satisfies("1.9.9", ">1.9.9"));
    CHECK(semver::satisfies("0.9.0", "<1.0.0"));
    CHECK_FALSE(semver::satisfies("1.0.0", "<1.0.0"));
    CHECK(semver::satisfies("1.2.3", "=1.2.3"));
    CHECK_FALSE(semver::satisfies("1.2.4", "=1.2.3"));
}

TEST_CASE("semver: satisfies treats a bare version as exact", "[plugin_deps]")
{
    CHECK(semver::satisfies("1.2.3", "1.2.3"));
    CHECK_FALSE(semver::satisfies("1.2.4", "1.2.3"));
}

TEST_CASE("semver: satisfies tolerates a leading v on either side", "[plugin_deps]")
{
    CHECK(semver::satisfies("v1.2.3", ">=1.2.0"));
    CHECK(semver::satisfies("1.2.3", ">=v1.2.0"));
}

TEST_CASE("semver: satisfies never rejects unparseable input", "[plugin_deps]")
{
    CHECK(semver::satisfies("", ">=1.2.0"));
    CHECK(semver::satisfies("not-a-version", ">=1.2.0"));
    CHECK(semver::satisfies("1.2.3", "garbage"));
}

/* load_in_dependency_order: each case fails if the scheduler starts a plugin too early,
   loses parallelism between unrelated plugins, or loads something it should have skipped. */

#include <atomic>
#include <stdexcept>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <thread>

namespace
{
/** Records what the scheduler did; `rendezvous` lets loads prove they ran at the same time. */
struct load_log
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> events;  // "start:x" / "end:x"
    std::map<std::string, int> calls;
    std::map<std::string, std::string> skipped;
    std::map<std::string, int> arrived;

    void note(const std::string& event)
    {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(event);
        changed.notify_all();
    }

    /** Waits until `count` loads arrived at `name`; true if they all did within 2 s. */
    bool meet(const std::string& name, int count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        ++arrived[name];
        changed.notify_all();
        return changed.wait_for(lock, std::chrono::seconds(2), [&] { return arrived[name] >= count; });
    }

    size_t position(const std::string& event)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (size_t i = 0; i < events.size(); ++i) {
            if (events[i] == event) return i;
        }
        return SIZE_MAX;
    }
};

std::vector<plugin_deps::load_outcome> run(const std::vector<plugin_deps::load_entry>& plugins, load_log& log, const std::function<bool(const std::string&)>& body)
{
    return plugin_deps::load_in_dependency_order(
        plugins,
        [&](size_t i)
    {
        const auto& name = plugins[i].name;
        {
            std::lock_guard<std::mutex> lock(log.mutex);
            ++log.calls[name];
        }
        log.note("start:" + name);
        const bool ok = body(name);
        log.note("end:" + name);
        return ok;
    },
        [&](size_t i, const std::string& because_of)
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        log.skipped[plugins[i].name] = because_of;
    });
}

using plugin_deps::load_outcome;
} // namespace

TEST_CASE("load_in_dependency_order: plugins without dependencies all load at the same time", "[plugin_deps][parallel]")
{
    std::vector<plugin_deps::load_entry> plugins;
    for (const char* name : { "a", "b", "c", "d", "e" }) plugins.push_back({ name, {}, {} });
    load_log log;
    std::atomic<int> met{ 0 };
    const auto outcomes = run(plugins, log, [&](const std::string&) { return log.meet("all", 5) ? (++met, true) : false; });
    CHECK(met.load() == 5);
    for (const auto outcome : outcomes) CHECK(outcome == load_outcome::loaded);
}

TEST_CASE("load_in_dependency_order: a dependent starts only after its dependency finished", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "c", { "b" }, {} }, { "b", {}, { "a" } }, { "a", {}, {} } };
    load_log log;
    run(plugins, log, [](const std::string&) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); return true; });
    CHECK(log.position("end:a") < log.position("start:b"));
    CHECK(log.position("end:b") < log.position("start:c"));
}

TEST_CASE("load_in_dependency_order: two plugins needing the same dependency load at the same time", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "a", { "c" }, {} }, { "b", { "c" }, {} }, { "c", {}, {} } };
    load_log log;
    std::atomic<int> met{ 0 };
    run(plugins, log, [&](const std::string& name) { if (name != "c" && log.meet("fan", 2)) ++met; return true; });
    CHECK(met.load() == 2);
    CHECK(log.position("end:c") < log.position("start:a"));
    CHECK(log.position("end:c") < log.position("start:b"));
}

TEST_CASE("load_in_dependency_order: a plugin with two dependencies starts once, after both", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "d", { "a", "b" }, {} }, { "a", {}, {} }, { "b", {}, {} } };
    for (const char* slow : { "a", "b" }) {
        load_log log;
        run(plugins, log, [&](const std::string& name) {
            if (name == slow) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return true;
        });
        CHECK(log.calls["d"] == 1);
        CHECK(log.position("end:a") < log.position("start:d"));
        CHECK(log.position("end:b") < log.position("start:d"));
    }
}

TEST_CASE("load_in_dependency_order: a failed requirement skips everything below it", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = {
        { "a", {}, {} }, { "b", { "a" }, {} }, { "c", { "b" }, {} }, { "soft", {}, { "a" } }, { "free", {}, {} },
    };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string& name) { return name != "a"; });
    CHECK(outcomes[0] == load_outcome::failed);
    CHECK(outcomes[1] == load_outcome::skipped);
    CHECK(outcomes[2] == load_outcome::skipped);
    CHECK(outcomes[3] == load_outcome::loaded);  // only ordered after a, so it still loads
    CHECK(outcomes[4] == load_outcome::loaded);
    CHECK(log.calls.count("b") == 0);
    CHECK(log.calls.count("c") == 0);
    CHECK(log.skipped["b"] == "a");
    CHECK(log.skipped["c"] == "b");
}

TEST_CASE("load_in_dependency_order: if either of two requirements fails, the dependent is skipped once", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "d", { "a", "b" }, {} }, { "a", {}, {} }, { "b", {}, {} } };
    for (const std::string failing : { "a", "b", "ab" }) {
        load_log log;
        const auto outcomes = run(plugins, log, [&](const std::string& name) { return failing.find(name) == std::string::npos; });
        CHECK(outcomes[0] == load_outcome::skipped);
        CHECK(log.calls.count("d") == 0);
        CHECK(log.skipped.size() == 1);
    }
}

TEST_CASE("load_in_dependency_order: plugins in a cycle load without waiting for unrelated plugins", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = {
        { "x", { "y" }, {} }, { "y", { "x", "base" }, {} }, { "z", { "x" }, {} }, { "base", {}, {} }, { "stuck", {}, {} },
    };
    load_log log;
    std::atomic<bool> cycle_done_while_stuck{ false };
    const auto outcomes = run(plugins, log, [&](const std::string& name) {
        if (name == "stuck") {
            std::unique_lock<std::mutex> lock(log.mutex);
            cycle_done_while_stuck = log.changed.wait_for(lock, std::chrono::seconds(2), [&] {
                return std::find(log.events.begin(), log.events.end(), "end:z") != log.events.end();
            });
        }
        return true;
    });
    for (const auto outcome : outcomes) CHECK(outcome == load_outcome::loaded);
    CHECK(cycle_done_while_stuck.load());
    CHECK(log.position("end:base") < log.position("start:x"));  // dependencies outside the cycle still count
    CHECK(log.position("end:base") < log.position("start:y"));
    CHECK(log.position("end:x") < log.position("start:z"));
}

TEST_CASE("load_in_dependency_order: a stuck plugin only holds up what depends on it", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "stuck", {}, {} }, { "after", { "stuck" }, {} }, { "free", {}, {} } };
    load_log log;
    std::atomic<bool> free_done_while_stuck{ false };
    run(plugins, log, [&](const std::string& name) {
        if (name == "stuck") {
            std::unique_lock<std::mutex> lock(log.mutex);
            free_done_while_stuck = log.changed.wait_for(lock, std::chrono::seconds(2), [&] {
                return std::find(log.events.begin(), log.events.end(), "end:free") != log.events.end();
            });
        }
        return true;
    });
    CHECK(free_done_while_stuck.load());
    CHECK(log.position("end:stuck") < log.position("start:after"));
}

TEST_CASE("load_in_dependency_order: dependencies outside the list are ignored", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "a", { "missing@>=1.0" }, { "also-missing" } } };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string&) { return true; });
    CHECK(outcomes[0] == load_outcome::loaded);
}

TEST_CASE("load_in_dependency_order: an empty list loads nothing and returns", "[plugin_deps][parallel]")
{
    load_log log;
    CHECK(run({}, log, [](const std::string&) { return true; }).empty());
    CHECK(log.calls.empty());
}

TEST_CASE("load_in_dependency_order: a plugin that requires itself still loads, once", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "self", { "self" }, { "self" } }, { "next", { "self" }, {} } };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string&) { return true; });
    CHECK(outcomes[0] == load_outcome::loaded);
    CHECK(outcomes[1] == load_outcome::loaded);
    CHECK(log.calls["self"] == 1);
    CHECK(log.position("end:self") < log.position("start:next"));
}

TEST_CASE("load_in_dependency_order: a load that throws counts as failed and skips its dependents", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "throws", {}, {} }, { "needs", { "throws" }, {} }, { "after", {}, { "throws" } } };
    std::vector<std::string> loaded;
    std::mutex mutex;
    const auto outcomes = plugin_deps::load_in_dependency_order(
        plugins,
        [&](size_t i) -> bool
    {
        if (plugins[i].name == "throws") throw std::runtime_error("boom");
        std::lock_guard<std::mutex> lock(mutex);
        loaded.push_back(plugins[i].name);
        return true;
    },
        [](size_t, const std::string&) {});
    CHECK(outcomes[0] == load_outcome::failed);
    CHECK(outcomes[1] == load_outcome::skipped);
    CHECK(outcomes[2] == load_outcome::loaded);
    CHECK(loaded == std::vector<std::string>{ "after" });
}

TEST_CASE("load_in_dependency_order: a plugin listed twice is loaded for each entry", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "dup", {}, {} }, { "dup", {}, {} }, { "user", { "dup" }, {} } };
    std::atomic<int> dup_loads{ 0 };
    const auto outcomes = plugin_deps::load_in_dependency_order(
        plugins, [&](size_t i) { if (plugins[i].name == "dup") ++dup_loads; return true; }, [](size_t, const std::string&) {});
    CHECK(dup_loads.load() == 2);
    for (const auto outcome : outcomes) CHECK(outcome == load_outcome::loaded);
}

TEST_CASE("load_in_dependency_order: a failed requirement of one cycle member skips only that member and what requires it", "[plugin_deps][parallel]")
{
    /* x and y require each other, but only y requires base; needs-x and needs-y sit below the cycle */
    const std::vector<plugin_deps::load_entry> plugins = {
        { "x", { "y" }, {} }, { "y", { "x", "base" }, {} }, { "base", {}, {} }, { "needs-x", { "x" }, {} }, { "needs-y", { "y" }, {} },
    };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string& name) { return name != "base"; });
    CHECK(outcomes[0] == load_outcome::loaded);
    CHECK(outcomes[1] == load_outcome::skipped);
    CHECK(outcomes[2] == load_outcome::failed);
    CHECK(outcomes[3] == load_outcome::loaded);
    CHECK(outcomes[4] == load_outcome::skipped);
    CHECK(log.skipped == std::map<std::string, std::string>{ { "y", "base" }, { "needs-y", "y" } });
    CHECK(log.position("end:base") < log.position("start:x"));
}

TEST_CASE("load_in_dependency_order: a cycle that depends on another cycle loads after it", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = {
        { "c", { "d" }, {} }, { "d", { "c" }, { "a" } }, { "a", { "b" }, {} }, { "b", {}, { "a" } },
    };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string&) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); return true; });
    for (const auto outcome : outcomes) CHECK(outcome == load_outcome::loaded);
    for (const char* name : { "a", "b", "c", "d" }) CHECK(log.calls[name] == 1);
    CHECK(log.position("end:a") < log.position("start:c"));
    CHECK(log.position("end:a") < log.position("start:d"));
}

TEST_CASE("load_in_dependency_order: a dependency listed as required and as ordering-only counts as required", "[plugin_deps][parallel]")
{
    const std::vector<plugin_deps::load_entry> plugins = { { "user", { "base@>=1.0" }, { "base" } }, { "base", {}, {} } };
    load_log log;
    const auto outcomes = run(plugins, log, [](const std::string& name) { return name != "base"; });
    CHECK(outcomes[0] == load_outcome::skipped);
    CHECK(log.calls.count("user") == 0);
}

TEST_CASE("load_in_dependency_order: once loads start failing, as on a quit, nothing below them starts and the call returns", "[plugin_deps][parallel]")
{
    std::vector<plugin_deps::load_entry> plugins = { { "p0", {}, {} } };
    for (int i = 1; i < 40; ++i) plugins.push_back({ "p" + std::to_string(i), { "p" + std::to_string(i - 1) }, {} });
    load_log log;
    std::atomic<bool> quitting{ false };
    const auto outcomes = run(plugins, log, [&](const std::string& name) {
        if (name == "p5") quitting = true;
        return !quitting.load();
    });
    CHECK(log.calls.size() == 6);
    CHECK(outcomes[4] == load_outcome::loaded);
    CHECK(outcomes[5] == load_outcome::failed);
    for (size_t i = 6; i < outcomes.size(); ++i) CHECK(outcomes[i] == load_outcome::skipped);
    CHECK(log.skipped.size() == 34);
}

/* Random dependency graphs: whatever the shape, every plugin is decided once, never starts before what it
   depends on has finished, and is skipped exactly when one of its requirements did not load. */
TEST_CASE("load_in_dependency_order: random graphs keep every ordering and skip rule", "[plugin_deps][parallel]")
{
    for (unsigned seed = 1; seed <= 25; ++seed) {
        unsigned state = seed * 2654435761u;
        auto next = [&](unsigned bound) { state = state * 1664525u + 1013904223u; return (state >> 8) % bound; };

        const size_t count = 60 + next(60);
        std::vector<plugin_deps::load_entry> plugins(count);
        std::vector<bool> fails(count);
        for (size_t i = 0; i < count; ++i) {
            plugins[i].name = "p" + std::to_string(i);
            fails[i] = next(10) == 0;
            for (size_t j = 0; j < i; ++j) {
                const unsigned roll = next(100);
                if (roll < 3) plugins[i].requires_specs.push_back("p" + std::to_string(j));
                else if (roll < 6) plugins[i].after_specs.push_back("p" + std::to_string(j) + "@>=1.0.0");
            }
        }

        load_log log;
        const auto outcomes = run(plugins, log, [&](const std::string& name) {
            const size_t index = std::stoul(name.substr(1));
            if ((index * 7 + seed) % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
            return !fails[index];
        });
        const std::map<std::string, int> calls = log.calls;
        auto was_called = [&](const std::string& name) { return calls.count(name) != 0; };

        INFO("seed " << seed << ", " << count << " plugins");
        REQUIRE(outcomes.size() == count);
        for (size_t i = 0; i < count; ++i) {
            const auto& name = plugins[i].name;
            const bool called = was_called(name);
            if (called) CHECK(calls.at(name) == 1);
            CHECK(called == (outcomes[i] != load_outcome::skipped));
            if (called) CHECK(outcomes[i] == (fails[i] ? load_outcome::failed : load_outcome::loaded));

            bool requirement_missing = false;
            for (const auto& dep : plugins[i].requires_specs) {
                const size_t d = std::stoul(dep.substr(1));
                if (outcomes[d] != load_outcome::loaded) requirement_missing = true;
                else if (called) CHECK(log.position("end:" + dep) < log.position("start:" + name));
            }
            CHECK(requirement_missing == (outcomes[i] == load_outcome::skipped));

            for (const auto& spec : plugins[i].after_specs) {
                const std::string dep = spec.substr(0, spec.find('@'));
                if (called && was_called(dep)) CHECK(log.position("end:" + dep) < log.position("start:" + name));
            }
        }
    }
}
