cmake_minimum_required(VERSION 3.21)

project(ZuluFXNative VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ZuluFX Native Core currently targets Windows x64 only.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ZuluFX Native Core must be built for x64.")
endif()

add_library(zulufx_x64 SHARED
    native/src/extension.cpp
)

target_compile_features(zulufx_x64 PRIVATE cxx_std_17)

if(MSVC)
    target_compile_options(zulufx_x64 PRIVATE /W4 /permissive- /utf-8)
endif()
