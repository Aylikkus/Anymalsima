#pragma once

// Central profiling wrapper. Every Tracy API is confined to this header and
// is only compiled when the build defines TRACY_PROFILING. Game code uses the
// ANYM_PROFILE_* macros below, which become no-ops in an ordinary build.
#ifdef TRACY_PROFILING
#include <common/TracySystem.hpp>
#include <cstring>
#include <tracy/Tracy.hpp>

namespace anym::profiling {

inline void nameThread(const char* name) { tracy::SetThreadName(name); }

}  // namespace anym::profiling
#endif

#ifdef TRACY_PROFILING
#define ANYM_PROFILE_ZONE() ZoneScoped
#define ANYM_PROFILE_ZONE_NAMED(name) ZoneScopedN(name)
#define ANYM_PROFILE_ZONE_TEXT(text) ZoneText(text, std::strlen(text))
#define ANYM_PROFILE_ZONE_TEXT_FMT(fmt, ...) ZoneTextF(fmt, __VA_ARGS__)
#define ANYM_PROFILE_ZONE_VALUE(value) ZoneValue(value)

#define ANYM_PROFILE_FRAME() FrameMark
#define ANYM_PROFILE_FRAME_NAMED(name) FrameMarkNamed(name)

#define ANYM_PROFILE_PLOT(name, value) TracyPlot(name, value)
#define ANYM_PROFILE_MESSAGE(text) TracyMessage(text, std::strlen(text))
#define ANYM_PROFILE_MESSAGE_LITERAL(text) TracyMessageL(text)

#define ANYM_PROFILE_THREAD_NAME(name) ::anym::profiling::nameThread(name)
#else
#define ANYM_PROFILE_ZONE() ((void)0)
#define ANYM_PROFILE_ZONE_NAMED(name) ((void)0)
#define ANYM_PROFILE_ZONE_TEXT(text) ((void)0)
#define ANYM_PROFILE_ZONE_TEXT_FMT(fmt, ...) ((void)0)
#define ANYM_PROFILE_ZONE_VALUE(value) ((void)0)

#define ANYM_PROFILE_FRAME() ((void)0)
#define ANYM_PROFILE_FRAME_NAMED(name) ((void)0)

#define ANYM_PROFILE_PLOT(name, value) ((void)0)
#define ANYM_PROFILE_MESSAGE(text) ((void)0)
#define ANYM_PROFILE_MESSAGE_LITERAL(text) ((void)0)

#define ANYM_PROFILE_THREAD_NAME(name) ((void)0)
#endif
