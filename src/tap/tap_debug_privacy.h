#pragma once

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace roundly::tap {

// TAPDUMP must not print XAML Name or AutomationId values: third-party taskbar
// widgets can place document names, account names, or paths in either field.
// A stable fingerprint preserves correlation between dumps without copying
// the original identifier text into logs.
inline std::string debug_identifier(std::wstring_view value) {
    if (value.empty()) return "<empty>";
    uint64_t hash = 1469598103934665603ull;
    for (wchar_t ch : value) {
        hash ^= static_cast<uint16_t>(ch);
        hash *= 1099511628211ull;
    }
    std::ostringstream out;
    out << "id=" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return out.str();
}

} // namespace roundly::tap
