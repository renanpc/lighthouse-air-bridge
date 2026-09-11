cmake_minimum_required(VERSION 3.22.1)
project(pimax_lighthouse_native LANGUAGES C)

if(NOT LIBSURVIVE_SOURCE_DIR)
    message(FATAL_ERROR "LIBSURVIVE_SOURCE_DIR is required")
endif()

set(PREBUILT_DIR "${CMAKE_CURRENT_LIST_DIR}/../jniLibs/${ANDROID_ABI}")

add_library(survive SHARED IMPORTED)
set_target_properties(survive PROPERTIES IMPORTED_LOCATION "${PREBUILT_DIR}/libsurvive.so")

add_library(driver_vive SHARED IMPORTED)
set_target_properties(driver_vive PROPERTIES IMPORTED_LOCATION "${PREBUILT_DIR}/libdriver_vive.so")

add_library(pimax_lighthouse_native SHARED native_tracking_bridge.c)
target_include_directories(pimax_lighthouse_native PRIVATE
        "${LIBSURVIVE_SOURCE_DIR}/include"
        "${LIBSURVIVE_SOURCE_DIR}/include/libsurvive"
        "${LIBSURVIVE_SOURCE_DIR}/src"
        "${LIBSURVIVE_SOURCE_DIR}/redist"
        "${LIBSURVIVE_SOURCE_DIR}/libs/cnmatrix/include"
        "${LIBSURVIVE_SOURCE_DIR}/libs/cnkalman/include")
target_link_libraries(pimax_lighthouse_native PRIVATE survive driver_vive log)
