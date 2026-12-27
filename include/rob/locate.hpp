#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

namespace rob {

// The stock locate from a command line argument: the whole text as a number from 0 to
// 65535. Cutting a larger number to 16 bits would name another stock.
inline std::optional<std::uint16_t> parse_locate(std::string_view text) {
    std::uint16_t locate = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), locate);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return locate;
}

}  // namespace rob
