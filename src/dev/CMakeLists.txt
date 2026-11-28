set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/external/imgui-1.93.1")
if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
    message(FATAL_ERROR
        "DEV_BUILD needs Dear ImGui v1.93.1. Run "
        "'python3 download_dependencies.py --dev' from the repository root.")
endif()

add_library(imgui_dev STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
    imgui_bgfx.cpp
)

target_include_directories(imgui_dev
    PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(imgui_dev
    PUBLIC
    SDL3::SDL3
    bgfx bx bimg
)

target_compile_definitions(imgui_dev
    PUBLIC
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS
)
