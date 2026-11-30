# Headless physics face. Jolt stays private to this target; the rest of the
# game uses only the game-owned positions, poses, shapes and contacts in
# physics.hpp.
add_library(physics STATIC
    physics.cpp
)

target_include_directories(physics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_SOURCE_DIR}/src/engine
)
target_link_libraries(physics PRIVATE Jolt anym_profile)
