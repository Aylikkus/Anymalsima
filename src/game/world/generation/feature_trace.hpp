#pragma once

class World;

// Climate tests replay regional rules before hydrology reclassifies land.
namespace feature_trace {
#ifdef ANYM_CLIMATE_TEST
void capture(const World&, const char*);
#else
inline void capture(const World&, const char*) {}
#endif
}  // namespace feature_trace
