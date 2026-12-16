cmake_minimum_required(VERSION 3.24)
project(RDR2_DLSSG_Reflex2 VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "RDR2-DLSSG-Reflex2 requires 64-bit Windows (x64).")
endif()

option(BUILD_DXGI_PROXY "Build as dxgi.dll proxy (recommended for early Streamline interposition)" ON)
option(BUILD_ASI_PLUGIN "Also build as RDR2_DLSSG_Reflex2.asi plugin for Ultimate ASI Loader" ON)
option(FETCH_MINHOOK "Fetch MinHook automatically via CMake FetchContent" ON)
option(USE_OFFICIAL_STREAMLINE_SDK "Use official NVIDIA Streamline SDK headers from STREAMLINE_SDK_DIR" OFF)
set(STREAMLINE_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/Streamline" CACHE PATH "Path to NVIDIA-RTX/Streamline repository root")

include(FetchContent)

if(FETCH_MINHOOK)
    FetchContent_Declare(
        minhook
        GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
        GIT_TAG        v1.3.4
    )
    FetchContent_MakeAvailable(minhook)
    if(NOT TARGET minhook)
        message(FATAL_ERROR "MinHook target was not created! Cannot build hooks without MinHook.")
    endif()
endif()

set(MOD_SOURCES
    src/dllmain.cpp
    src/core/config.cpp
    src/core/logger.cpp
    src/core/hotkeys.cpp
    src/streamline/streamline_bridge.cpp
    src/hooks/dxgi_proxy.cpp
    src/hooks/dx12_hook.cpp
    src/hooks/ngx_interceptor.cpp
    src/hooks/resource_capture.cpp
    src/reflex2/camera_bridge.cpp
    src/reflex2/raw_input_hook.cpp
    src/ui/osd_overlay.cpp
)

set(MOD_HEADERS
    src/core/config.h
    src/core/logger.h
    src/core/hotkeys.h
    src/core/runtime.h
    src/streamline/sl_abi_compat.h
    src/streamline/streamline_bridge.h
    src/hooks/dxgi_proxy.h
    src/hooks/dx12_hook.h
    src/hooks/ngx_interceptor.h
    src/hooks/resource_capture.h
    src/reflex2/camera_bridge.h
    src/reflex2/raw_input_hook.h
    src/ui/osd_overlay.h
)

function(configure_mod_target target_name)
    target_include_directories(${target_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    if(USE_OFFICIAL_STREAMLINE_SDK AND EXISTS "${STREAMLINE_SDK_DIR}/include/sl.h")
        target_include_directories(${target_name} PRIVATE "${STREAMLINE_SDK_DIR}/include")
        target_compile_definitions(${target_name} PRIVATE RDR2_USE_OFFICIAL_SL_HEADERS=1)
        message(STATUS "[${target_name}] Using official Streamline SDK headers from: ${STREAMLINE_SDK_DIR}/include")
    else()
        target_compile_definitions(${target_name} PRIVATE RDR2_USE_OFFICIAL_SL_HEADERS=0)
        message(STATUS "[${target_name}] Using built-in Streamline 2.7+/Reflex 2 ABI-compatible header layer")
    endif()

    target_compile_definitions(${target_name} PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /MP /EHsc /permissive-)
        target_link_options(${target_name} PRIVATE /INCREMENTAL:NO)
    endif()

    target_link_libraries(${target_name} PRIVATE
        d3d12
        dxgi
        dxguid
        user32
        gdi32
        gdiplus
        advapi32
        psapi
        version
    )

    if(TARGET minhook)
        target_link_libraries(${target_name} PRIVATE minhook)
        target_compile_definitions(${target_name} PRIVATE RDR2_HAS_MINHOOK=1)
    else()
        target_compile_definitions(${target_name} PRIVATE RDR2_HAS_MINHOOK=0)
    endif()
endfunction()

if(BUILD_DXGI_PROXY)
    add_library(dxgi_proxy SHARED
        ${MOD_SOURCES}
        ${MOD_HEADERS}
        src/hooks/dxgi_proxy.def
    )
    set_target_properties(dxgi_proxy PROPERTIES
        OUTPUT_NAME "dxgi"
        SUFFIX ".dll"
    )
    target_compile_definitions(dxgi_proxy PRIVATE RDR2_BUILD_AS_DXGI_PROXY=1)
    configure_mod_target(dxgi_proxy)
endif()

if(BUILD_ASI_PLUGIN)
    add_library(rdr2_asi SHARED
        ${MOD_SOURCES}
        ${MOD_HEADERS}
    )
    set_target_properties(rdr2_asi PROPERTIES
        OUTPUT_NAME "RDR2_DLSSG_Reflex2"
        SUFFIX ".asi"
    )
    target_compile_definitions(rdr2_asi PRIVATE RDR2_BUILD_AS_DXGI_PROXY=0)
    configure_mod_target(rdr2_asi)
endif()
