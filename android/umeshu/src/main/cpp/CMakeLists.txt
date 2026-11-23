cmake_minimum_required(VERSION 3.22)
project(umeshu_stage0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(crates "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../crates")
include_directories("${crates}/umeshu-protocol/include")

add_library(umeshu_android_jni SHARED host_jni.cpp)
target_link_libraries(umeshu_android_jni PRIVATE android binder_ndk log dl)
set(host_prebuilt "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}/libumeshu_host.so")
if(EXISTS "${host_prebuilt}")
    # Rust cdylibs may omit DT_SONAME. Link by basename for Android's runtime loader.
    target_link_directories(umeshu_android_jni PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}")
    set_property(TARGET umeshu_android_jni APPEND PROPERTY LINK_DEPENDS "${host_prebuilt}")
    target_include_directories(umeshu_android_jni PRIVATE "${crates}/umeshu-host/include")
    target_compile_definitions(umeshu_android_jni PRIVATE UMESHU_HAS_RUST_HOST=1)
    target_link_libraries(umeshu_android_jni PRIVATE umeshu_host)
endif()

add_library(umeshu_stage0_renderer SHARED renderer_service_jni.cpp cpu_producer.c
            vk_producer.c umeshu_stage0_tiles.c)
target_link_libraries(umeshu_stage0_renderer PRIVATE android binder_ndk log dl m)

add_executable(umeshu_stage0_exec_probe exec_probe_main.c)
set_target_properties(umeshu_stage0_exec_probe PROPERTIES PREFIX "lib" SUFFIX ".so")
if(CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set_target_properties(umeshu_stage0_exec_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}")
endif()
target_link_libraries(umeshu_stage0_exec_probe PRIVATE dl log)
add_dependencies(umeshu_android_jni umeshu_stage0_exec_probe)
