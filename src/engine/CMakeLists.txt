add_library(engine
    core/log.cpp
    core/input_system.cpp
    core/settings.cpp
    render/item_icon.cpp
    render/model_cache.cpp
    render/model_import.cpp
    render/render_target.cpp
    serialization/file_io.cpp
    serialization/saveable.cpp
    serialization/binary_stream.cpp
    serialization/compression.cpp
    serialization/section_container.cpp
    animation/tween.cpp
    animation/animator.cpp
    animation/skeletal.cpp
    animation/locomotion.cpp
)

target_include_directories(engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(engine PRIVATE
    ${CMAKE_SOURCE_DIR}/external/ozz-animation-0.17.0/include)

target_link_libraries(engine PUBLIC anym_profile)
target_link_libraries(engine PRIVATE ozz_animation ozz_animation_offline)
target_link_libraries(engine PUBLIC bgfx bx bimg bimg_decode)
target_link_libraries(engine PUBLIC SDL3::SDL3)
target_link_libraries(engine PUBLIC BS_thread_pool)
target_link_libraries(engine PUBLIC i18n)
target_link_libraries(engine PUBLIC fmt)
target_link_libraries(engine PUBLIC nlohmann_json)
target_link_libraries(engine PUBLIC libzstd_static)
# glTF/OBJ import and discrete LOD generation stay implementation details of
# engine/render/model_import.cpp.
target_link_libraries(engine PRIVATE tinygltf tinyobjloader meshoptimizer)
