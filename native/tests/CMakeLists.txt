add_executable(uzcv_c_abi_test uzcv_c_abi_test.c)
target_compile_features(uzcv_c_abi_test PRIVATE c_std_11)
target_link_libraries(uzcv_c_abi_test PRIVATE UnityZeroCopyVideo)

add_executable(uzcv_smoke_test uzcv_smoke_test.cpp)
target_compile_features(uzcv_smoke_test PRIVATE cxx_std_17)
target_compile_definitions(uzcv_smoke_test PRIVATE NOMINMAX)
target_include_directories(uzcv_smoke_test PRIVATE ../src "${D3DX12_INCLUDE_DIR}")
target_link_libraries(uzcv_smoke_test PRIVATE UnityZeroCopyVideo d3d12 dxgi)

file(GLOB ffmpeg_dlls CONFIGURE_DEPENDS "${UZCV_FFMPEG_BIN_DIR}/*.dll")
foreach(test IN ITEMS uzcv_c_abi_test uzcv_smoke_test)
    # Separate directories keep parallel builds from copying to the same DLLs.
    set_target_properties(${test} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${test}")
    add_custom_command(TARGET ${test} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:UnityZeroCopyVideo>" ${ffmpeg_dlls} "$<TARGET_FILE_DIR:${test}>"
        VERBATIM)
    add_test(NAME ${test} COMMAND ${test})
    set_tests_properties(${test} PROPERTIES TIMEOUT 90)
endforeach()
