#pragma once

#include <string>

// Only reached with a stored proxy password, which the config stub never returns.
namespace Crypto
{
inline bool is_encrypted(const std::string&)
{
    return false;
}
inline std::string decrypt(const std::string& value)
{
    return value;
}
} // namespace Crypto
