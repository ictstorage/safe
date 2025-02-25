#ifndef STRING_UTIL_HH
#define STRING_UTIL_HH

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace common {
    inline uint64_t parse_size(const std::string &input) {
        size_t idx = 0;
        // Skip leading whitespaces.
        while (idx < input.size() && std::isspace(input[idx])) {
            idx++;
        }
        // Find the numeric part.
        size_t num_end = idx;
        while (num_end < input.size() && (std::isdigit(input[num_end]) || input[num_end] == '.')) {
            num_end++;
        }
        if (num_end == idx) {
            throw std::invalid_argument("Invalid size format: no numeric part found.");
        }
        uint64_t value = std::stoull(input.substr(idx, num_end - idx));

        // Skip spaces before unit.
        size_t unit_start = num_end;
        while (unit_start < input.size() && std::isspace(input[unit_start])) {
            unit_start++;
        }
        std::string unit;
        if (unit_start < input.size()) {
            unit = input.substr(unit_start);
            // Convert unit to uppercase.
            for (auto &ch : unit) {
                ch = std::toupper(ch);
            }
        } else {
            // No unit found; assume the value is in bytes.
            return value;
        }

        uint64_t multiplier = 1;
        // If the unit is KB, MB, GB, TB, etc., tell the user to use KiB, MiB, GiB, TiB, etc.
        if (unit == "KB" || unit == "MB" || unit == "GB" || unit == "TB") {
            throw std::invalid_argument("Invalid unit in size string, use KiB, MiB, GiB, TiB, etc.");
        }
        // Determine multiplier based on unit.
        if (unit == "B")
            multiplier = 1;
        else if (unit == "KIB")
            multiplier = 1024ULL;
        else if (unit == "MIB")
            multiplier = 1024ULL * 1024;
        else if (unit == "GIB")
            multiplier = 1024ULL * 1024 * 1024;
        else if (unit == "TIB")
            multiplier = 1024ULL * 1024 * 1024 * 1024;
        else
            throw std::invalid_argument("Invalid unit in size string: " + unit);

        double result = value * multiplier;
        if (result > static_cast<double>(UINT64_MAX))
            throw std::overflow_error("Size value overflow");

        return value * multiplier;
    }

} // namespace common

#endif // STRING_UTIL_HH