add_executable(uzcv_c_abi_test uzcv_c_abi_test.c)
target_compile_features(uzcv_c_abi_test PRIVATE c_std_11)
target_link_libraries(uzcv_c_abi_test PRIVATE UnityZeroCopyVideo)

add_executable(uzcv_smoke_test uzcv_smoke_test.cpp)
target_compile_features(uzcv_smoke_test PRIVATE cxx_std_17)
target_compile_definitions(uzcv_smoke_test PRIVATE NOMINMAX)
target_include_directories(uzcv_smoke_test PRIVATE ../src "${D3DX12_INCLUDE_DIR}")
target_link_libraries(uzcv_smoke_test PRIVATE UnityZeroCopyVideo d3d11 d3d12 dxgi)

add_executable(uzcv_benchmark uzcv_benchmark.cpp)
target_compile_features(uzcv_benchmark PRIVATE cxx_std_17)
target_compile_definitions(uzcv_benchmark PRIVATE NOMINMAX)
target_include_directories(uzcv_benchmark PRIVATE ../src "${D3DX12_INCLUDE_DIR}" "${FFMPEG_INCLUDE_DIR}")
target_link_libraries(uzcv_benchmark PRIVATE UnityZeroCopyVideo d3d12 dxgi ${FFMPEG_LIBRARIES})

set(native_tests uzcv_c_abi_test uzcv_smoke_test)
if(UZCV_VULKAN_ENABLED)
    add_executable(uzcv_vulkan_test uzcv_vulkan_test.cpp)
    target_compile_features(uzcv_vulkan_test PRIVATE cxx_std_17)
    target_compile_definitions(uzcv_vulkan_test PRIVATE NOMINMAX)
    get_target_property(plugin_definitions UnityZeroCopyVideo COMPILE_DEFINITIONS)
    if("UZCV_CUDA_VULKAN" IN_LIST plugin_definitions)
        target_compile_definitions(uzcv_vulkan_test PRIVATE UZCV_CUDA_VULKAN)
    endif()
    target_include_directories(uzcv_vulkan_test PRIVATE ../src "${UZCV_VULKAN_INCLUDE_DIR}")
    target_link_libraries(uzcv_vulkan_test PRIVATE UnityZeroCopyVideo)
    list(APPEND native_tests uzcv_vulkan_test)
endif()

file(GLOB ffmpeg_dlls CONFIGURE_DEPENDS "${UZCV_FFMPEG_BIN_DIR}/*.dll")
foreach(target IN ITEMS ${native_tests} uzcv_benchmark)
    # Separate directories keep parallel builds from copying to the same DLLs.
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${target}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:UnityZeroCopyVideo>" ${ffmpeg_dlls} "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
endforeach()

foreach(test IN LISTS native_tests)
    add_test(NAME ${test} COMMAND ${test})
    set_tests_properties(${test} PROPERTIES TIMEOUT 90)
endforeach()
