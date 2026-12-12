cmake_minimum_required(VERSION 3.21)

project(ZuluFXNative VERSION 0.5.0 LANGUAGES C CXX)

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
FetchContent_MakeAvailable(minhook)

add_library(zulufx_x64 SHARED
    native/src/extension.cpp
    native/src/dxgi_observer.cpp
    native/src/shader_sampling.cpp
    native/src/shader_identity.cpp
)

target_compile_features(zulufx_x64 PRIVATE cxx_std_17)
target_include_directories(zulufx_x64 PRIVATE native/include)
target_link_libraries(zulufx_x64 PRIVATE minhook d3d11 dxgi user32)

if(MSVC)
    target_compile_options(zulufx_x64 PRIVATE /W4 /permissive- /utf-8)
endif()
