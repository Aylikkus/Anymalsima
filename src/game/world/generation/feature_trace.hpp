#pragma once

#include <cstdint>
#include <span>

class World;

// Only the headless exporter records completed passes. Never inspect a row
// while another worker may still be writing it.
namespace feature_trace {
#ifdef ANYM_FEATURE_EXPORT
void capture(const World&, const char*, std::span<const uint16_t> lakes = {});
#else
inline void capture(const World&, const char*, std::span<const uint16_t> = {}) {
}
#endif
}  // namespace feature_trace
