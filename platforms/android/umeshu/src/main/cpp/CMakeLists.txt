cmake_minimum_required(VERSION 3.22)
project(umeshu_android LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(crates "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../crates")
include_directories("${crates}/umeshu-protocol/include")

# Compile only the upstream decoder into the host library, never the game process.
set(zstd "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../upstream/src/zstd")
if(NOT EXISTS "${zstd}/lib/zstd.h")
    message(FATAL_ERROR "Run python3 tools/upstream.py fetch --component zstd from the repository root")
endif()
add_library(umeshu_zstd STATIC "${zstd}/build/single_file_libs/zstddeclib-in.c")
target_include_directories(umeshu_zstd PUBLIC "${zstd}/lib")
target_compile_options(umeshu_zstd PRIVATE -Os -fvisibility=hidden -ffunction-sections -fdata-sections)

add_library(umeshu_android_jni SHARED host/host_jni.cpp host/host_vulkan_presenter.cpp host/bundle_jni.c
    "${crates}/umeshu-display/cpp/umeshu_vk_display_core.cpp")
target_include_directories(umeshu_android_jni PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/host" "${crates}/umeshu-host/include"
    "${crates}/umeshu-display/include" "${crates}/umeshu-display/cpp" "${crates}/umeshu-display/shaders")
target_link_libraries(umeshu_android_jni PRIVATE android binder_ndk log dl umeshu_zstd)
set(host_prebuilt "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}/libumeshu_host.so")
if(EXISTS "${host_prebuilt}")
    # Rust cdylibs may omit DT_SONAME. Link by basename for Android's runtime loader.
    target_link_directories(umeshu_android_jni PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}")
    set_property(TARGET umeshu_android_jni APPEND PROPERTY LINK_DEPENDS "${host_prebuilt}")
    target_compile_definitions(umeshu_android_jni PRIVATE UMESHU_HAS_RUST_HOST=1)
    target_link_libraries(umeshu_android_jni PRIVATE umeshu_host)
endif()

set(display_prebuilt "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}/libumeshu_display.so")
if(EXISTS "${display_prebuilt}")
    # Rust cdylibs may omit DT_SONAME. Link by basename for Android's runtime loader.
    target_link_directories(umeshu_android_jni PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}")
    set_property(TARGET umeshu_android_jni APPEND PROPERTY LINK_DEPENDS "${display_prebuilt}")
    target_compile_definitions(umeshu_android_jni PRIVATE UMESHU_HAS_RUST_DISPLAY=1)
    target_link_libraries(umeshu_android_jni PRIVATE umeshu_display)
endif()

add_executable(umeshu_exec_probe probe/exec_probe_main.c)
target_include_directories(umeshu_exec_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/host")
set_target_properties(umeshu_exec_probe PROPERTIES PREFIX "lib" SUFFIX ".so")
if(CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set_target_properties(umeshu_exec_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
endif()
target_link_libraries(umeshu_exec_probe PRIVATE dl log)
add_dependencies(umeshu_android_jni umeshu_exec_probe)

add_library(umeshu_vk_loader SHARED vk_loader/umeshu_vk_loader.cpp)
target_include_directories(umeshu_vk_loader PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/host" "${crates}/umeshu-display/cpp")
target_link_libraries(umeshu_vk_loader PRIVATE android dl log)
add_dependencies(umeshu_android_jni umeshu_vk_loader)
