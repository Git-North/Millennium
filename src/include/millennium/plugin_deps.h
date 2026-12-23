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

#pragma once
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace plugin_deps
{

/**
 * @brief Map every plugin name in the list to its index, first occurrence winning.
 *
 * Callers use this to resolve dependency names without scanning the plugin list
 * for every dependency they look at.
 *
 * @param plugins The plugin names with their dependency specs.
 */
std::map<std::string, size_t> index_by_name(const std::vector<std::pair<std::string, std::vector<std::string>>>& plugins);

/**
 * @brief Compute a dependency-first load order for a list of plugins.
 *
 * Each input pair is a plugin name and its dependency specs as written in
 * plugin.json ("name" or "name@<range>"; anything after the first '@' is
 * ignored here). Edges are only created between names present in the input,
 * so unknown dependencies never affect the order.
 *
 * The sort is stable: plugins with no ordering constraint between them keep
 * their original relative order, and a list without any dependencies comes
 * back in its original order. If two plugins share a name, only the first
 * occurrence is considered a dependency target.
 *
 * Plugins that are part of a dependency cycle are appended at the end in
 * their original order, and their names are written to `out_cycle` so the
 * caller can warn about them.
 *
 * @param plugins The plugin names with their dependency specs.
 * @param out_cycle Receives the names of plugins involved in a cycle.
 * @return Indices into `plugins` in load order.
 */
std::vector<size_t> resolve_load_order(const std::vector<std::pair<std::string, std::vector<std::string>>>& plugins, std::vector<std::string>& out_cycle);

/** A plugin to load: its name, the specs it requires (hard) and the specs it only orders after (soft). */
struct load_entry
{
    std::string name;
    std::vector<std::string> requires_specs;
    std::vector<std::string> after_specs;
};

enum class load_outcome
{
    loaded,
    failed,
    /** Not attempted because something it requires failed or was skipped. */
    skipped,
};

/**
 * @brief Load every plugin as early as its dependencies allow, in parallel where they don't depend on each other.
 *
 * Plugins without dependencies in the list start at once, each on its own thread. When a plugin
 * settles, the thread that settled the last dependency of a waiting plugin goes on to load it,
 * starting new threads only for any further plugins that became ready at the same time. So each
 * plugin is started exactly once, by a single parent, and the threads form a tree.
 *
 * A plugin whose required plugin fails or is skipped is skipped too, and so is everything that
 * requires it; `on_skipped` is called once for each, with the name of the dependency that caused
 * it. A failed "after" (soft) dependency only stops being waited for. Dependencies on names not in
 * the list are ignored. Dependencies between plugins of the same cycle are ignored, since they
 * have no valid order: the cycle's members start together once their other dependencies settle.
 *
 * `load` runs once per plugin, on any thread, and returns whether the plugin loaded. Both
 * callbacks may run concurrently. The call returns when every plugin has settled.
 *
 * @return The outcome of each plugin, by index.
 */
std::vector<load_outcome> load_in_dependency_order(const std::vector<load_entry>& plugins, const std::function<bool(size_t)>& load,
                                                   const std::function<void(size_t, const std::string& because_of)>& on_skipped);

} // namespace plugin_deps
