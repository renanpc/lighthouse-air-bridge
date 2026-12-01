cmake_minimum_required(VERSION 3.24)
project(PimaxLighthouseOpenXRLayer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OPENXR_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/openxr/include")

add_library(PimaxLighthouseOpenXRLayer SHARED openxr_layer.cpp)
target_include_directories(PimaxLighthouseOpenXRLayer PRIVATE "${OPENXR_INCLUDE}")
target_compile_definitions(PimaxLighthouseOpenXRLayer PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

if(MSVC)
  target_compile_options(PimaxLighthouseOpenXRLayer PRIVATE /W4 /WX /permissive-)
endif()

add_executable(openxr_layer_tests ../../tests/openxr/openxr_layer_tests.cpp)
target_include_directories(openxr_layer_tests PRIVATE "${OPENXR_INCLUDE}")
target_compile_definitions(openxr_layer_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
  target_compile_options(openxr_layer_tests PRIVATE /W4 /WX /permissive-)
endif()

add_executable(openxr_loader_smoke ../../tests/openxr/openxr_loader_smoke.cpp)
target_include_directories(openxr_loader_smoke PRIVATE "${OPENXR_INCLUDE}")
target_compile_definitions(openxr_loader_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
  target_compile_options(openxr_loader_smoke PRIVATE /W4 /WX /permissive-)
endif()

enable_testing()
add_test(NAME openxr_layer_tests COMMAND openxr_layer_tests)
