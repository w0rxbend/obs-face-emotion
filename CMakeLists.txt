cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(obs-smartcam VERSION 0.2.0 LANGUAGES C CXX ASM)

if(NOT DEFINED SMARTCAM_VERSION OR SMARTCAM_VERSION STREQUAL "")
    set(SMARTCAM_VERSION "${PROJECT_VERSION}")
endif()

option(SMARTCAM_EMBED_MODELS "Embed ncnn AI models directly in .rodata for a single self-contained binary" ON)
option(SMARTCAM_STATIC_TURBOJPEG "Statically link libturbojpeg.a when available for a self-contained binary" ON)
option(SMARTCAM_SANITIZERS "Enable ASan+UBSan on obs_smartcam_core, obs-smartcam, and test targets" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)

# Resolve static libturbojpeg.a when enabled so the binary has zero non-glibc shared deps.
set(SMARTCAM_TURBOJPEG_TARGET PkgConfig::TURBOJPEG)
if(SMARTCAM_STATIC_TURBOJPEG)
    find_library(TURBOJPEG_STATIC_LIB
        NAMES libturbojpeg.a
        HINTS
            "${TURBOJPEG_LIBDIR}"
            ${TURBOJPEG_LIBRARY_DIRS}
            "/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}"
        PATHS
            /usr/lib/x86_64-linux-gnu
            /usr/lib/aarch64-linux-gnu
            /usr/lib64
            /usr/lib
            /usr/local/lib
        NO_DEFAULT_PATH
    )
    if(NOT TURBOJPEG_STATIC_LIB)
        find_library(TURBOJPEG_STATIC_LIB NAMES libturbojpeg.a)
    endif()
    if(TURBOJPEG_STATIC_LIB)
        set(SMARTCAM_TURBOJPEG_INCLUDE_DIRS "${TURBOJPEG_INCLUDE_DIRS}")
        if(NOT SMARTCAM_TURBOJPEG_INCLUDE_DIRS AND TURBOJPEG_INCLUDEDIR)
            set(SMARTCAM_TURBOJPEG_INCLUDE_DIRS "${TURBOJPEG_INCLUDEDIR}")
        endif()
        add_library(smartcam_turbojpeg STATIC IMPORTED)
        set_target_properties(smartcam_turbojpeg PROPERTIES
            IMPORTED_LOCATION "${TURBOJPEG_STATIC_LIB}"
        )
        if(SMARTCAM_TURBOJPEG_INCLUDE_DIRS)
            set_target_properties(smartcam_turbojpeg PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${SMARTCAM_TURBOJPEG_INCLUDE_DIRS}"
            )
        endif()
        set(SMARTCAM_TURBOJPEG_TARGET smartcam_turbojpeg)
        message(STATUS "obs-smartcam: statically linking ${TURBOJPEG_STATIC_LIB}")
    else()
        message(WARNING "obs-smartcam: libturbojpeg.a not found; falling back to dynamic libturbojpeg")
    endif()
endif()

# Configure static ncnn with Vulkan GPU compute (runtime libvulkan.so.1 via simplevk)
# and built-in pthread OpenMP (NCNN_SIMPLEOMP) to eliminate libgomp.so.1 dependency.
set(NCNN_VULKAN ON CACHE BOOL "" FORCE)
set(NCNN_SIMPLEVK ON CACHE BOOL "" FORCE)
set(NCNN_SIMPLEOMP ON CACHE BOOL "" FORCE)
set(NCNN_SYSTEM_GLSLANG OFF CACHE BOOL "" FORCE)
set(NCNN_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NCNN_PYTHON OFF CACHE BOOL "" FORCE)
set(NCNN_DISABLE_RTTI OFF CACHE BOOL "" FORCE)
set(ENABLE_RTTI ON CACHE BOOL "" FORCE)
set(NCNN_DISABLE_EXCEPTION OFF CACHE BOOL "" FORCE)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ncnn/CMakeLists.txt")
    add_subdirectory(third_party/ncnn EXCLUDE_FROM_ALL)
else()
    include(FetchContent)
    FetchContent_Declare(
        ncnn
        URL https://github.com/Tencent/ncnn/releases/download/20261020/ncnn-20261020-full-source.zip
    )
    FetchContent_MakeAvailable(ncnn)
endif()

include(cmake/embed_models.cmake)

add_library(obs_smartcam_core STATIC
    src/app_config.cpp
    src/features/auto_framer.cpp
    src/features/emotion_trigger.cpp
    src/features/gesture_reactions.cpp
    src/server/obs_server.cpp
)
target_include_directories(obs_smartcam_core PUBLIC src)
target_link_libraries(obs_smartcam_core PUBLIC Threads::Threads)
target_compile_options(obs_smartcam_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(obs-smartcam
    src/main.cpp
    src/capture/v4l2_camera.cpp
    src/capture/jpeg_encoder.cpp
    src/vision/face_detector.cpp
    src/vision/hand_detector.cpp
    src/vision/emotion.cpp
)
smartcam_configure_embedded_models(obs-smartcam)
target_include_directories(obs-smartcam PRIVATE src)
target_link_libraries(obs-smartcam PRIVATE
    obs_smartcam_core
    ncnn
    ${SMARTCAM_TURBOJPEG_TARGET}
    Threads::Threads
)
target_link_options(obs-smartcam PRIVATE
    -Wl,--as-needed
    -Wl,-z,relro,-z,now
    -Wl,-z,noexecstack
)
if(NOT SMARTCAM_SANITIZERS)
    target_link_options(obs-smartcam PRIVATE
        -static-libstdc++
        -static-libgcc
    )
endif()
target_compile_definitions(obs-smartcam PRIVATE SMARTCAM_VERSION="${SMARTCAM_VERSION}")
target_compile_options(obs-smartcam PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(trigger_test tests/trigger_test.cpp)
target_link_libraries(trigger_test PRIVATE obs_smartcam_core)
target_compile_options(trigger_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME trigger_test COMMAND trigger_test)

add_executable(auto_framer_test
    tests/auto_framer_test.cpp
    src/capture/jpeg_encoder.cpp
)
target_link_libraries(auto_framer_test PRIVATE
    obs_smartcam_core
    ${SMARTCAM_TURBOJPEG_TARGET}
)
target_compile_options(auto_framer_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME auto_framer_test COMMAND auto_framer_test)

add_executable(reactions_test tests/reactions_test.cpp)
target_link_libraries(reactions_test PRIVATE obs_smartcam_core)
target_compile_options(reactions_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME reactions_test COMMAND reactions_test)

add_executable(capture_vision_test
    tests/capture_vision_test.cpp
    src/capture/v4l2_camera.cpp
    src/capture/jpeg_encoder.cpp
    src/vision/face_detector.cpp
    src/vision/hand_detector.cpp
    src/vision/emotion.cpp
)
target_include_directories(capture_vision_test PRIVATE src)
target_link_libraries(capture_vision_test PRIVATE
    obs_smartcam_core
    ncnn
    ${SMARTCAM_TURBOJPEG_TARGET}
    Threads::Threads
)
target_compile_definitions(capture_vision_test PRIVATE
    SMARTCAM_MODELS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/models"
)
target_compile_options(capture_vision_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME capture_vision_test COMMAND capture_vision_test)

add_executable(main_cli_test
    tests/main_cli_test.cpp
    src/capture/jpeg_encoder.cpp
)
target_include_directories(main_cli_test PRIVATE src)
target_link_libraries(main_cli_test PRIVATE
    ${SMARTCAM_TURBOJPEG_TARGET}
)
target_compile_definitions(main_cli_test PRIVATE
    SMARTCAM_MODELS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/models"
)
target_compile_options(main_cli_test PRIVATE -Wall -Wextra -Wpedantic)
add_dependencies(main_cli_test obs-smartcam)
add_test(NAME main_cli_test COMMAND main_cli_test $<TARGET_FILE:obs-smartcam>)

add_executable(obs_server_test tests/obs_server_test.cpp)
target_link_libraries(obs_server_test PRIVATE obs_smartcam_core)
target_compile_options(obs_server_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME obs_server_test COMMAND obs_server_test)

add_executable(app_config_test tests/app_config_test.cpp)
target_link_libraries(app_config_test PRIVATE obs_smartcam_core)
target_compile_options(app_config_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME app_config_test COMMAND app_config_test)

add_executable(server_test tests/server_test.cpp)
target_link_libraries(server_test PRIVATE obs_smartcam_core)
target_compile_options(server_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME server_test COMMAND server_test)

add_executable(vision_test
    tests/vision_test.cpp
    src/vision/face_detector.cpp
    src/vision/hand_detector.cpp
    src/vision/emotion.cpp
)
target_include_directories(vision_test PRIVATE src)
target_link_libraries(vision_test PRIVATE
    obs_smartcam_core
    ncnn
    Threads::Threads
)
target_compile_definitions(vision_test PRIVATE
    SMARTCAM_MODELS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/models"
)
target_compile_options(vision_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME vision_test COMMAND vision_test)

if(SMARTCAM_SANITIZERS)
    target_compile_options(obs_smartcam_core PRIVATE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
    )
    target_link_options(obs_smartcam_core PUBLIC
        -fsanitize=address,undefined
    )
    foreach(_san_target IN ITEMS
        obs-smartcam
        trigger_test
        auto_framer_test
        reactions_test
        obs_server_test
        capture_vision_test
        main_cli_test
        app_config_test
        server_test
        vision_test
    )
        target_compile_options(${_san_target} PRIVATE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer
        )
        target_link_options(${_san_target} PRIVATE
            -fsanitize=address,undefined
        )
    endforeach()
endif()
