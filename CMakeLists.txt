cmake_minimum_required(VERSION 3.21)

project(ZuluFXNative VERSION 0.6.7 LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ZuluFX Native Core currently targets Windows x64 only.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ZuluFX Native Core must be built for x64.")
endif()

include(FetchContent)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE
)
# MinHook v1.3.4 advertises legacy CMake policy compatibility (3.5).
# CMake 4.0+ lets the parent project raise that policy floor for dependencies,
# avoiding the 3.10 deprecation without changing MinHook source or its version.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.0)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
endif()

FetchContent_MakeAvailable(minhook)

add_library(zulufx_x64 SHARED
    native/src/extension.cpp
    native/src/engine_graphics.cpp
    native/src/engine_pipeline.cpp
    native/src/pipeline_capture.cpp
    native/src/dxgi_observer.cpp
    native/src/shader_sampling.cpp
    native/src/shader_identity.cpp
)

target_compile_features(zulufx_x64 PRIVATE cxx_std_17)
# Prevent Windows.h from defining min/max macros that collide with std::min/max.
target_compile_definitions(zulufx_x64 PRIVATE NOMINMAX)
target_include_directories(zulufx_x64 PRIVATE native/include)
target_link_libraries(zulufx_x64 PRIVATE minhook d3d11 dxgi user32)

if(MSVC)
    target_compile_options(zulufx_x64 PRIVATE /W4 /permissive- /utf-8)
endif()
