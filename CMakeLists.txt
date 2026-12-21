cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(obs-face-emotion VERSION 0.1.2 LANGUAGES C CXX)

if(NOT DEFINED OFE_VERSION OR OFE_VERSION STREQUAL "")
    set(OFE_VERSION "${PROJECT_VERSION}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)

# Configure static ncnn with Vulkan GPU compute (runtime libvulkan.so.1 via simplevk)
set(NCNN_VULKAN ON CACHE BOOL "" FORCE)
set(NCNN_SIMPLEVK ON CACHE BOOL "" FORCE)
set(NCNN_SYSTEM_GLSLANG OFF CACHE BOOL "" FORCE)
set(NCNN_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NCNN_PYTHON OFF CACHE BOOL "" FORCE)
set(NCNN_DISABLE_RTTI OFF CACHE BOOL "" FORCE)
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

add_library(obs_face_emotion_core STATIC
    src/trigger.cpp
    src/obs_overlay_server.cpp
)
target_include_directories(obs_face_emotion_core PUBLIC src)
target_link_libraries(obs_face_emotion_core PUBLIC Threads::Threads)
target_compile_options(obs_face_emotion_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(obs-face-emotion
    src/main.cpp
    src/v4l2_camera.cpp
    src/retinaface.cpp
    src/emotion.cpp
)
target_include_directories(obs-face-emotion PRIVATE src)
target_link_libraries(obs-face-emotion PRIVATE
    obs_face_emotion_core
    ncnn
    PkgConfig::TURBOJPEG
    Threads::Threads
)
target_link_options(obs-face-emotion PRIVATE
    -static-libstdc++
    -static-libgcc
)
set_target_properties(obs-face-emotion PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN/lib"
)
target_compile_definitions(obs-face-emotion PRIVATE OFE_VERSION="${OFE_VERSION}")
target_compile_options(obs-face-emotion PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(trigger_test tests/trigger_test.cpp)
target_link_libraries(trigger_test PRIVATE obs_face_emotion_core)
target_compile_options(trigger_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME trigger_test COMMAND trigger_test)
