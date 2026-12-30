cmake_minimum_required(VERSION 3.20)
project(RedRT VERSION 0.2.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RDNA4_BUILD_LAYER "Build VK_LAYER_REDRT_unlock shared library" ON)
option(RDNA4_BUILD_DX12_PROBE "Build Windows DX12 read-only RT diagnostic probe (.asi)" ON)
option(RDNA4_BUILD_SMOKE_EXE "Build Windows Vulkan smoke & hardware fixture executables" OFF)
option(RDNA4_BUILD_TESTS "Build offline unit tests (native host)" ON)

set(VULKAN_HEADERS_INCLUDE_DIR "" CACHE PATH "Path to Vulkan headers root containing vulkan/vk_layer.h")

# Locate Vulkan headers without leaking host /usr/include into cross-compilers.
if(NOT VULKAN_HEADERS_INCLUDE_DIR)
    if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vk_layer.h")
        set(VULKAN_HEADERS_INCLUDE_DIR "$ENV{VULKAN_SDK}/Include")
    else()
        file(GLOB _wsl_vksdk_dirs LIST_DIRECTORIES true "/mnt/c/VulkanSDK/*/Include")
        list(SORT _wsl_vksdk_dirs ORDER DESCENDING)
        foreach(_dir IN LISTS _wsl_vksdk_dirs)
            if(EXISTS "${_dir}/vulkan/vk_layer.h")
                set(VULKAN_HEADERS_INCLUDE_DIR "${_dir}")
                break()
            endif()
        endforeach()
    endif()
endif()

if(NOT VULKAN_HEADERS_INCLUDE_DIR)
    if(CMAKE_CROSSCOMPILING)
        if(EXISTS "/usr/include/vulkan/vk_layer.h")
            # Stage pure Vulkan headers into build tree so MinGW does not see glibc headers.
            set(_staged_vk_inc "${CMAKE_BINARY_DIR}/_staged_vk_headers")
            file(COPY "/usr/include/vulkan" DESTINATION "${_staged_vk_inc}")
            if(EXISTS "/usr/include/vk_video")
                file(COPY "/usr/include/vk_video" DESTINATION "${_staged_vk_inc}")
            endif()
            set(VULKAN_HEADERS_INCLUDE_DIR "${_staged_vk_inc}")
        endif()
    elseif(EXISTS "/usr/include/vulkan/vk_layer.h")
        set(VULKAN_HEADERS_INCLUDE_DIR "/usr/include")
    endif()
endif()

if(NOT VULKAN_HEADERS_INCLUDE_DIR OR NOT EXISTS "${VULKAN_HEADERS_INCLUDE_DIR}/vulkan/vk_layer.h")
    message(FATAL_ERROR "Could not locate vulkan/vk_layer.h. Set -DVULKAN_HEADERS_INCLUDE_DIR=<path>.")
endif()
message(STATUS "Using Vulkan headers from: ${VULKAN_HEADERS_INCLUDE_DIR}")

function(rdna4_apply_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# Core common library (no GPU or vulkan-1.dll link dependency).
add_library(rdna4_rt_common STATIC
    src/common/diag_config.cpp
    src/common/dxil_scanner.cpp
    src/common/logger.cpp
    src/common/process_guard.cpp
    src/common/pnext_utils.cpp
    src/common/profile_loader.cpp
    src/common/sha256.cpp
    src/common/spirv_scanner.cpp
    src/common/shader_module_table.cpp
    src/common/toml_parser.cpp
)
target_include_directories(rdna4_rt_common
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${VULKAN_HEADERS_INCLUDE_DIR}"
)
target_compile_definitions(rdna4_rt_common PUBLIC VK_NO_PROTOTYPES)
if(UNIX AND NOT APPLE)
    set_target_properties(rdna4_rt_common PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
endif()
rdna4_apply_warnings(rdna4_rt_common)

if(RDNA4_BUILD_LAYER)
    set(_layer_sources
        src/vk_layer/layer_entry.cpp
        src/vk_layer/wave32_unlock.cpp
    )
    if(WIN32)
        list(APPEND _layer_sources src/vk_layer/redrt_layer.def)
    endif()

    add_library(rdna4_rt_layer SHARED ${_layer_sources})
    target_link_libraries(rdna4_rt_layer PRIVATE rdna4_rt_common)
    if(NOT WIN32)
        target_link_libraries(rdna4_rt_layer PRIVATE ${CMAKE_DL_LIBS})
    endif()
    target_compile_definitions(rdna4_rt_layer PRIVATE VK_NO_PROTOTYPES)
    set_target_properties(rdna4_rt_layer PROPERTIES
        PREFIX ""
        OUTPUT_NAME "redrt_layer"
    )
    rdna4_apply_warnings(rdna4_rt_layer)

    if(MINGW)
        # Zero external MinGW DLL dependencies on Windows (only system DLLs).
        target_link_options(rdna4_rt_layer PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,--enable-stdcall-fixup
        )
    elseif(UNIX AND NOT APPLE)
        # Prevent libvulkan.so.1 PLT/GOT symbol interposition and avoid host libstdc++ ABI skew.
        set_target_properties(rdna4_rt_layer PROPERTIES
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
            LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/vk_layer/redrt_layer_linux.map"
        )
        target_link_options(rdna4_rt_layer PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,-Bsymbolic
            -Wl,-z,nodelete
            -Wl,--exclude-libs,ALL
            "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/vk_layer/redrt_layer_linux.map"
        )
    endif()

    # Copy manifest alongside built layer artifact.
    if(WIN32)
        set(_layer_manifest_src "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VK_LAYER_REDRT_unlock.json")
    else()
        set(_layer_manifest_src "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VK_LAYER_REDRT_unlock_linux.json")
    endif()
    add_custom_command(TARGET rdna4_rt_layer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${_layer_manifest_src}"
            "$<TARGET_FILE_DIR:rdna4_rt_layer>/VK_LAYER_REDRT_unlock.json"
        COMMENT "Staging VK_LAYER_REDRT_unlock.json next to layer binary"
    )

    if(WIN32)
        set(_dist_dir "$<TARGET_FILE_DIR:rdna4_rt_layer>/dist-win64")
        add_custom_target(rdna4_dist_win64 ALL
            DEPENDS rdna4_rt_layer
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_dist_dir}/profiles"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:rdna4_rt_layer>"
                "${_dist_dir}/redrt_layer.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VK_LAYER_REDRT_unlock_autostart.json"
                "${_dist_dir}/VK_LAYER_REDRT_unlock_autostart.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/profiles/rtx-remix-universal.toml"
                "${_dist_dir}/profiles/rtx-remix-universal.toml"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/profiles/rtx-remix-universal-radv.toml"
                "${_dist_dir}/profiles/rtx-remix-universal-radv.toml"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/windows/install_user_layer.cmd"
                "${_dist_dir}/install_user_layer.cmd"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/windows/uninstall_user_layer.cmd"
                "${_dist_dir}/uninstall_user_layer.cmd"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/manifests/compat.json"
                "${_dist_dir}/compat.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                "${_dist_dir}/LICENSE"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"
                "${_dist_dir}/NOTICE"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/redrt_triage.py"
                "${_dist_dir}/redrt_triage.py"
            COMMENT "Staging standalone Windows dist-win64 installer bundle"
        )
    else()
        set(_dist_dir "$<TARGET_FILE_DIR:rdna4_rt_layer>/dist-linux64")
        add_custom_target(rdna4_dist_linux64 ALL
            DEPENDS rdna4_rt_layer
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_dist_dir}/profiles"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:rdna4_rt_layer>"
                "${_dist_dir}/redrt_layer.so"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VK_LAYER_REDRT_unlock_linux_autostart.json"
                "${_dist_dir}/VK_LAYER_REDRT_unlock_autostart.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VK_LAYER_REDRT_unlock_linux.json"
                "${_dist_dir}/VK_LAYER_REDRT_unlock.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/profiles/rtx-remix-universal.toml"
                "${_dist_dir}/profiles/rtx-remix-universal.toml"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/profiles/rtx-remix-universal-radv.toml"
                "${_dist_dir}/profiles/rtx-remix-universal-radv.toml"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/linux/install_user_layer.sh"
                "${_dist_dir}/install_user_layer.sh"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/linux/uninstall_user_layer.sh"
                "${_dist_dir}/uninstall_user_layer.sh"
            COMMAND chmod 0755
                "${_dist_dir}/install_user_layer.sh"
                "${_dist_dir}/uninstall_user_layer.sh"
                "${_dist_dir}/redrt_layer.so"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/manifests/compat.json"
                "${_dist_dir}/compat.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                "${_dist_dir}/LICENSE"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE"
                "${_dist_dir}/NOTICE"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/redrt_triage.py"
                "${_dist_dir}/redrt_triage.py"
            COMMENT "Staging standalone Linux dist-linux64 installer bundle"
        )
    endif()
endif()

if(RDNA4_BUILD_DX12_PROBE AND WIN32)
    add_library(redrt_dx12_probe SHARED
        src/dx12_probe/dx12_probe_entry.cpp
        src/dx12_probe/redrt_dx12_probe.def
    )
    target_link_libraries(redrt_dx12_probe PRIVATE rdna4_rt_common)
    set_target_properties(redrt_dx12_probe PROPERTIES
        PREFIX ""
        OUTPUT_NAME "redrt_dx12_probe"
        SUFFIX ".asi"
    )
    rdna4_apply_warnings(redrt_dx12_probe)
    if(MINGW)
        target_link_options(redrt_dx12_probe PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,--enable-stdcall-fixup
        )
    endif()
    if(TARGET rdna4_dist_win64)
        add_dependencies(rdna4_dist_win64 redrt_dx12_probe)
        add_custom_command(TARGET rdna4_dist_win64 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:redrt_dx12_probe>"
                "$<TARGET_FILE_DIR:rdna4_rt_layer>/dist-win64/redrt_dx12_probe.asi"
            COMMENT "Staging redrt_dx12_probe.asi into dist-win64"
        )
    endif()
endif()

if(RDNA4_BUILD_SMOKE_EXE AND WIN32)
    add_executable(dx12_probe_smoke tests/dx12_probe_smoke.cpp)
    rdna4_apply_warnings(dx12_probe_smoke)
    if(MINGW)
        target_link_options(dx12_probe_smoke PRIVATE -static-libgcc -static-libstdc++)
    endif()
    add_executable(rdna4_layer_smoke tests/rdna4_layer_smoke.cpp)
    target_include_directories(rdna4_layer_smoke PRIVATE "${VULKAN_HEADERS_INCLUDE_DIR}")
    target_compile_definitions(rdna4_layer_smoke PRIVATE VK_NO_PROTOTYPES)
    rdna4_apply_warnings(rdna4_layer_smoke)
    if(MINGW)
        target_link_options(rdna4_layer_smoke PRIVATE -static-libgcc -static-libstdc++)
    endif()

    add_executable(rdna4_phase1_fixture tests/rdna4_phase1_fixture.cpp)
    target_include_directories(rdna4_phase1_fixture PRIVATE "${VULKAN_HEADERS_INCLUDE_DIR}")
    target_compile_definitions(rdna4_phase1_fixture PRIVATE VK_NO_PROTOTYPES)
    rdna4_apply_warnings(rdna4_phase1_fixture)
    if(MINGW)
        target_link_options(rdna4_phase1_fixture PRIVATE -static-libgcc -static-libstdc++)
    endif()

    add_executable(rdna4_phase2_fixture tests/rdna4_phase2_fixture.cpp)
    target_include_directories(rdna4_phase2_fixture PRIVATE
        "${VULKAN_HEADERS_INCLUDE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_compile_definitions(rdna4_phase2_fixture PRIVATE VK_NO_PROTOTYPES)
    rdna4_apply_warnings(rdna4_phase2_fixture)
    if(MINGW)
        target_link_options(rdna4_phase2_fixture PRIVATE -static-libgcc -static-libstdc++)
    endif()
endif()

if(RDNA4_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    enable_testing()
    find_package(Threads REQUIRED)

    add_executable(rdna4_unit_tests
        tests/test_main.cpp
        tests/test_process_guard.cpp
        tests/test_pnext_utils.cpp
        tests/test_spirv_scanner.cpp
        tests/test_shader_module_table.cpp
        tests/test_layer_dispatch.cpp
        tests/test_phase1_wave32.cpp
        tests/test_phase2_profile_audit.cpp
        tests/test_diag_and_scanners.cpp
        src/vk_layer/layer_entry.cpp
        src/vk_layer/wave32_unlock.cpp
    )
    target_link_libraries(rdna4_unit_tests PRIVATE rdna4_rt_common Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_definitions(rdna4_unit_tests PRIVATE
        VK_NO_PROTOTYPES
        RDNA4_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    rdna4_apply_warnings(rdna4_unit_tests)

    add_test(NAME rdna4_unit_tests COMMAND rdna4_unit_tests)
endif()
