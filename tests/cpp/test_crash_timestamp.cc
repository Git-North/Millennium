#include "shared/crash_timestamp.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <string>
#include <thread>
#include <vector>

// The timestamp names the crash dump folder that Millennium and the plugin host both use. Plugins start in
// parallel, so several threads ask for it at once.
TEST_CASE("crash timestamps are well formed when several threads ask at once", "[crash_timestamp]")
{
    std::vector<std::vector<std::string>> results(8);
    {
        std::vector<std::jthread> threads;
        for (auto& own : results) {
            threads.emplace_back([&own]
            {
                for (int i = 0; i < 500; ++i) own.push_back(format_crash_timestamp());
            });
        }
    }

    size_t malformed = 0;
    for (const auto& own : results) {
        for (const auto& stamp : own) {
            const bool ok = stamp.size() == 15 && stamp[8] == '-' &&
                            std::count_if(stamp.begin(), stamp.end(), [](unsigned char c) { return std::isdigit(c) != 0; }) == 14;
            malformed += !ok;
        }
    }
    CHECK(malformed == 0);
}
