#pragma once

#include <initializer_list>
#include <nlohmann/json.hpp>
#include <string>

// No settings, so the tests never use a proxy.
struct http_test_config
{
    nlohmann::json get(std::initializer_list<std::string>, const nlohmann::json& fallback = {}) const
    {
        return fallback;
    }
};

inline const http_test_config CONFIG;
