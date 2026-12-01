cmake_minimum_required(VERSION 3.20)
project(AnieThumbnail VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(ANIE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(MSVC)
    # A shell extension must not depend on a redistributable.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /permissive- /EHsc)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    if(ANIE_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
endif()

add_library(anie_core STATIC
    src/anie_format.cpp
)
target_include_directories(anie_core PUBLIC src)
target_compile_definitions(anie_core PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

add_library(AnieThumbnail SHARED
    src/provider.cpp
    res/AnieThumbnail.def
)
target_link_libraries(AnieThumbnail PRIVATE anie_core ole32 uuid gdi32 shell32)
set_target_properties(AnieThumbnail PROPERTIES
    OUTPUT_NAME "AnieThumbnail"
    PREFIX ""
)

add_executable(anie_thumb_cli src/cli.cpp)
target_link_libraries(anie_thumb_cli PRIVATE anie_core)
