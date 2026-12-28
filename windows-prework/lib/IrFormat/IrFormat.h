#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Text format of the captured IR frames.
namespace irfmt {

// Keeps letters, digits, '_' and '-', up to 32 characters.
// Returns "unlabeled" if nothing is left.
std::string sanitizeLabel(const std::string& raw);

// uint16_t rawData[3] = {a, b, c};
std::string formatRawData(const uint16_t* data, size_t length);

// [label #counter] protocol=NAME[ OVERFLOW]
// uint16_t rawData[3] = {a, b, c};
std::string formatFrame(const std::string& label, unsigned counter,
                        const std::string& protocol, const uint16_t* data,
                        size_t length, bool overflow);

}  // namespace irfmt
