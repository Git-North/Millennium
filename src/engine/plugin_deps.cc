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
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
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

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <thread>

std::map<std::string, size_t> plugin_deps::index_by_name(const std::vector<std::pair<std::string, std::vector<std::string>>>& plugins)
{
    /** First occurrence wins when two plugins share a name. */
    std::map<std::string, size_t> indices;
    for (size_t i = 0; i < plugins.size(); ++i) {
        indices.try_emplace(plugins[i].first, i);
    }
    return indices;
}

std::vector<size_t> plugin_deps::resolve_load_order(const std::vector<std::pair<std::string, std::vector<std::string>>>& plugins, std::vector<std::string>& out_cycle)
{
    const size_t count = plugins.size();
    const auto indices = index_by_name(plugins);

    /** Edge dep -> dependent; only between plugins present in the list. */
    std::vector<std::set<size_t>> dependents(count);
    std::vector<size_t> in_degree(count, 0);

    for (size_t i = 0; i < count; ++i) {
        for (const auto& spec : plugins[i].second) {
            const auto name = spec.substr(0, spec.find('@'));

            const auto it = indices.find(name);
            if (it == indices.end()) {
                continue;
            }

            if (dependents[it->second].insert(i).second) {
                in_degree[i]++;
            }
        }
    }

    /** Stable Kahn: always take the lowest original index that is ready, so
     *  plugins without ordering constraints keep their scan order. */
    std::set<size_t> ready;
    for (size_t i = 0; i < count; ++i) {
        if (in_degree[i] == 0) {
            ready.insert(i);
        }
    }

    std::vector<size_t> order;
    order.reserve(count);

    while (!ready.empty()) {
        const size_t current = *ready.begin();
        ready.erase(ready.begin());
        order.push_back(current);

        for (const size_t dependent : dependents[current]) {
            if (--in_degree[dependent] == 0) {
                ready.insert(dependent);
            }
        }
    }

    /** Whatever is left sits in a cycle; append it in the original order. */
    for (size_t i = 0; i < count; ++i) {
        if (in_degree[i] > 0) {
            order.push_back(i);
            out_cycle.push_back(plugins[i].first);
        }
    }

    return order;
}

namespace
{
using plugin_deps::load_outcome;

/** Component index of every plugin (Tarjan); plugins in the same dependency cycle share one. */
std::vector<size_t> strongly_connected_components(const std::vector<std::map<size_t, bool>>& dependencies)
{
    const size_t count = dependencies.size();
    constexpr size_t unvisited = SIZE_MAX;
    std::vector<size_t> index(count, unvisited), low(count, 0), component(count, unvisited);
    std::vector<bool> on_stack(count, false);
    std::vector<size_t> stack;
    size_t next_index = 0, next_component = 0;

    const std::function<void(size_t)> visit = [&](size_t v)
    {
        index[v] = low[v] = next_index++;
        stack.push_back(v);
        on_stack[v] = true;
        for (const auto& [w, hard] : dependencies[v]) {
            if (index[w] == unvisited) {
                visit(w);
                low[v] = std::min(low[v], low[w]);
            } else if (on_stack[w]) {
                low[v] = std::min(low[v], index[w]);
            }
        }
        if (low[v] == index[v]) {
            size_t w;
            do {
                w = stack.back();
                stack.pop_back();
                on_stack[w] = false;
                component[w] = next_component;
            } while (w != v);
            ++next_component;
        }
    };
    for (size_t v = 0; v < count; ++v) {
        if (index[v] == unvisited) visit(v);
    }
    return component;
}

/** Shared state of one load_in_dependency_order call. */
class load_tree
{
  public:
    load_tree(const std::vector<plugin_deps::load_entry>& plugins, const std::function<bool(size_t)>& load,
              const std::function<void(size_t, const std::string&)>& on_skipped)
        : m_plugins(plugins), m_load(load), m_on_skipped(on_skipped), m_dependents(plugins.size()),
          m_pending(new std::atomic<size_t>[plugins.size()]), m_state(new std::atomic<int>[plugins.size()]), m_outcome(plugins.size(), load_outcome::failed)
    {
        std::map<std::string, size_t> indices;
        for (size_t i = 0; i < plugins.size(); ++i) {
            indices.try_emplace(plugins[i].name, i);
        }

        /** dependency index -> whether it is required, per plugin; a name listed twice counts once, required winning. */
        std::vector<std::map<size_t, bool>> declared(plugins.size());
        for (size_t i = 0; i < plugins.size(); ++i) {
            auto& dependencies = declared[i];
            const auto add = [&](const std::vector<std::string>& specs, bool hard)
            {
                for (const auto& spec : specs) {
                    const auto it = indices.find(spec.substr(0, spec.find('@')));
                    if (it == indices.end()) continue;
                    auto [entry, inserted] = dependencies.try_emplace(it->second, hard);
                    if (!inserted && hard) entry->second = true;
                }
            };
            add(plugins[i].requires_specs, true);
            add(plugins[i].after_specs, false);
        }

        /** Plugins in a dependency cycle have no valid order among themselves, so a cycle loads as
         *  one unit: the edges inside it are dropped, and each member waits for every dependency
         *  outside the cycle that any member declares. Only the member that declared a requirement
         *  is skipped when it fails. */
        const auto component = strongly_connected_components(declared);
        std::map<size_t, std::vector<size_t>> members;
        for (size_t i = 0; i < plugins.size(); ++i) {
            members[component[i]].push_back(i);
        }

        std::vector<std::map<size_t, bool>> effective(plugins.size());
        for (size_t i = 0; i < plugins.size(); ++i) {
            for (const auto& [dependency, hard] : declared[i]) {
                if (component[dependency] == component[i]) continue;
                for (const size_t member : members[component[i]]) {
                    const bool member_requires = hard && member == i;
                    auto [entry, inserted] = effective[member].try_emplace(dependency, member_requires);
                    if (!inserted && member_requires) entry->second = true;
                }
            }
        }

        for (size_t i = 0; i < plugins.size(); ++i) {
            for (const auto& [dependency, hard] : effective[i]) {
                m_dependents[dependency].emplace_back(i, hard);
            }
            m_pending[i].store(effective[i].size());
            m_state[i].store(waiting);
        }
    }

    std::vector<load_outcome> run()
    {
        for (size_t i = 0; i < m_plugins.size(); ++i) {
            if (m_pending[i].load() == 0 && claim(i)) start(i);
        }
        wait_until_idle();
        return m_outcome;
    }

  private:
    enum state : int
    {
        waiting,
        started,
        settled,
    };

    bool claim(size_t i)
    {
        int expected = waiting;
        return m_state[i].compare_exchange_strong(expected, started);
    }

    /** Loads `first`, then keeps going on this thread with one plugin it made ready; the others get threads of their own. */
    void run_chain(size_t first)
    {
        std::optional<size_t> current = first;
        while (current) {
            const size_t i = *current;
            bool loaded = false;
            try {
                loaded = m_load(i);
            } catch (...) {
                loaded = false;
            }

            std::vector<size_t> ready;
            settle(i, loaded ? load_outcome::loaded : load_outcome::failed, ready);

            current.reset();
            for (const size_t next : ready) {
                if (!current) {
                    current = next;
                } else {
                    start(next);
                }
            }
        }
    }

    /** Records the outcome of `i` and collects the dependents it made ready. */
    void settle(size_t i, load_outcome outcome, std::vector<size_t>& ready)
    {
        m_outcome[i] = outcome;
        m_state[i].store(settled);

        for (const auto& [dependent, hard] : m_dependents[i]) {
            /** Skip before counting down, so a dependent that just became ready is never started. */
            if (outcome != load_outcome::loaded && hard) {
                int expected = waiting;
                if (m_state[dependent].compare_exchange_strong(expected, started)) skip_claimed(dependent, i, ready);
            }
            if (m_pending[dependent].fetch_sub(1) == 1 && claim(dependent)) ready.push_back(dependent);
        }
    }

    void skip_claimed(size_t i, size_t because_of, std::vector<size_t>& ready)
    {
        try {
            m_on_skipped(i, m_plugins[because_of].name);
        } catch (...) {
            /* a failing report must not stop the plugins below this one from being settled */
        }
        settle(i, load_outcome::skipped, ready);
    }

    /** Runs a chain on a new thread, or on this one if no thread can be created. */
    void start(size_t i)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_running;
            try {
                m_threads.emplace_back([this, i]
                {
                    run_chain(i);
                    finish_thread();
                });
                return;
            } catch (const std::system_error&) {
                --m_running;
            }
        }
        run_chain(i);
    }

    void finish_thread()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (--m_running == 0) m_idle.notify_all();
    }

    void wait_until_idle()
    {
        std::vector<std::thread> threads;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_idle.wait(lock, [this] { return m_running == 0; });
            threads.swap(m_threads);
        }
        for (auto& thread : threads) {
            thread.join();
        }
    }

    const std::vector<plugin_deps::load_entry>& m_plugins;
    const std::function<bool(size_t)>& m_load;
    const std::function<void(size_t, const std::string&)>& m_on_skipped;

    /** dependency -> (dependent, whether the dependent requires it) */
    std::vector<std::vector<std::pair<size_t, bool>>> m_dependents;
    /** Dependencies of each plugin that have not settled yet. */
    std::unique_ptr<std::atomic<size_t>[]> m_pending;
    std::unique_ptr<std::atomic<int>[]> m_state;
    /** Written by the thread that settles the plugin, before m_state becomes `settled`. */
    std::vector<load_outcome> m_outcome;

    std::mutex m_mutex;
    std::condition_variable m_idle;
    size_t m_running = 0;
    std::vector<std::thread> m_threads;
};
} // namespace

std::vector<plugin_deps::load_outcome> plugin_deps::load_in_dependency_order(const std::vector<load_entry>& plugins, const std::function<bool(size_t)>& load,
                                                                           const std::function<void(size_t, const std::string& because_of)>& on_skipped)
{
    return load_tree(plugins, load, on_skipped).run();
}
