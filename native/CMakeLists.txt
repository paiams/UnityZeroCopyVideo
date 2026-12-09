cmake_minimum_required(VERSION 3.20)
project(UnityZeroCopyVideo LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(UZCV_ENABLE_CUDA_D3D12 "Enable CUDA-D3D12 interop" OFF)
option(UZCV_ENABLE_VULKAN "Enable Vulkan rendering backend (headers only, dynamic loader)" ON)
option(UZCV_ENABLE_CUDA_VULKAN "Enable CUDA-Vulkan interop when CUDA headers are available" ON)
option(UZCV_BUILD_TESTS "Build native tests" ON)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "UnityZeroCopyVideo requires a 64-bit Windows toolchain.")
endif()

set(FFMPEG_ROOT "" CACHE PATH "Path to the FFmpeg 8.1 shared development package")
if(NOT FFMPEG_ROOT)
    if(NOT "$ENV{FFMPEG_ROOT}" STREQUAL "")
        set(FFMPEG_ROOT "$ENV{FFMPEG_ROOT}")
    else()
        set(FFMPEG_ROOT "$ENV{FFMPEG_DIR}")
    endif()
endif()

set(FFMPEG_INCLUDE_DIR "${FFMPEG_ROOT}/include")
if(NOT EXISTS "${FFMPEG_INCLUDE_DIR}/libavcodec/avcodec.h")
    message(FATAL_ERROR "Set FFMPEG_ROOT to an FFmpeg 8.1 package containing include/libavcodec/avcodec.h.")
endif()
foreach(component IN ITEMS avcodec avformat avutil swscale)
    set(import_library "${FFMPEG_ROOT}/lib/${component}.lib")
    if(NOT EXISTS "${import_library}")
        message(FATAL_ERROR "FFmpeg import library not found: ${import_library}")
    endif()
    list(APPEND FFMPEG_LIBRARIES "${import_library}")
endforeach()
set(UZCV_FFMPEG_BIN_DIR "${FFMPEG_ROOT}/bin")

find_path(D3DX12_INCLUDE_DIR NAMES d3dx12.h HINTS ENV D3DX12_INCLUDE_DIR
    DOC "Directory containing d3dx12.h")
if(NOT EXISTS "${D3DX12_INCLUDE_DIR}/d3dx12.h")
    message(FATAL_ERROR "Set D3DX12_INCLUDE_DIR to the directory containing d3dx12.h.")
endif()

add_library(UnityZeroCopyVideo SHARED
    src/UzcvPlugin.cpp
    src/StreamManager.cpp
    src/UrlInputWorker.cpp
    src/StreamDecoder.cpp
    src/PluginLog.cpp
    src/RenderAPI.cpp
    src/RenderAPI_D3D12.cpp
    src/RenderAPI_D3D11.cpp
)
target_compile_definitions(UnityZeroCopyVideo PRIVATE UZCV_EXPORTS NOMINMAX)
target_include_directories(UnityZeroCopyVideo
    PUBLIC include
    PRIVATE src "${FFMPEG_INCLUDE_DIR}" "${D3DX12_INCLUDE_DIR}"
)
target_link_libraries(UnityZeroCopyVideo PRIVATE ${FFMPEG_LIBRARIES} d3d12 dxgi d3d11)

set(UZCV_VULKAN_ENABLED OFF)
set(UZCV_VULKAN_INCLUDE_DIR "")
if(UZCV_ENABLE_VULKAN)
    set(vulkan_sdk_include)
    if(DEFINED ENV{VULKAN_SDK})
        set(vulkan_sdk_include "$ENV{VULKAN_SDK}/Include")
    endif()
    find_path(VULKAN_INCLUDE_DIR NAMES vulkan/vulkan.h
        HINTS ENV VULKAN_INCLUDE_DIR ${vulkan_sdk_include}
        PATHS "C:/vcpkg/installed/x64-windows/include"
        DOC "Directory containing vulkan/vulkan.h")
    if(EXISTS "${VULKAN_INCLUDE_DIR}/vulkan/vulkan.h")
        set(UZCV_VULKAN_ENABLED ON)
        set(UZCV_VULKAN_INCLUDE_DIR "${VULKAN_INCLUDE_DIR}")
        target_sources(UnityZeroCopyVideo PRIVATE src/RenderAPI_Vulkan.cpp)
        target_include_directories(UnityZeroCopyVideo PRIVATE "${UZCV_VULKAN_INCLUDE_DIR}")
    else()
        message(WARNING "Vulkan backend disabled because vulkan/vulkan.h was not found. Set VULKAN_INCLUDE_DIR to enable it.")
    endif()
endif()
target_compile_definitions(UnityZeroCopyVideo PRIVATE SUPPORT_VULKAN=$<BOOL:${UZCV_VULKAN_ENABLED}>)

if(UZCV_ENABLE_CUDA_D3D12 OR (UZCV_VULKAN_ENABLED AND UZCV_ENABLE_CUDA_VULKAN))
    set(cuda_toolkit_include)
    if(DEFINED ENV{CUDA_PATH})
        set(cuda_toolkit_include "$ENV{CUDA_PATH}/include")
    endif()
    find_path(CUDA_INCLUDE_DIR NAMES cuda.h HINTS ENV CUDA_INCLUDE_DIR ${cuda_toolkit_include}
        DOC "Directory containing cuda.h")
    if(EXISTS "${CUDA_INCLUDE_DIR}/cuda.h")
        target_include_directories(UnityZeroCopyVideo PRIVATE "${CUDA_INCLUDE_DIR}")
        if(UZCV_VULKAN_ENABLED AND UZCV_ENABLE_CUDA_VULKAN)
            target_compile_definitions(UnityZeroCopyVideo PRIVATE UZCV_CUDA_VULKAN)
        endif()
    elseif(UZCV_ENABLE_CUDA_D3D12)
        message(FATAL_ERROR "Set CUDA_INCLUDE_DIR to the directory containing cuda.h.")
    endif()
endif()
if(UZCV_ENABLE_CUDA_D3D12)
    target_compile_definitions(UnityZeroCopyVideo PRIVATE UZCV_CUDA_D3D12)
endif()

enable_testing()
if(UZCV_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()

install(TARGETS UnityZeroCopyVideo RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
