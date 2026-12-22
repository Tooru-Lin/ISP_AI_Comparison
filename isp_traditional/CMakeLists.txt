cmake_minimum_required(VERSION 3.16)
project(isp_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(OpenCV REQUIRED)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBRAW libraw)
endif()

set(_DEFAULT_ORT_ROOT "")
if(EXISTS "/opt/onnxruntime/include/onnxruntime_cxx_api.h")
    set(_DEFAULT_ORT_ROOT "/opt/onnxruntime")
endif()

set(ONNXRUNTIME_ROOT "${_DEFAULT_ORT_ROOT}" CACHE PATH "Path to ONNX Runtime root directory")
set(ONNXRUNTIME_INCLUDE_DIRS "")
set(ONNXRUNTIME_LIB_DIRS "")

if(ONNXRUNTIME_ROOT)
    set(ONNXRUNTIME_INCLUDE_DIRS "${ONNXRUNTIME_ROOT}/include")
    set(ONNXRUNTIME_LIB_DIRS "${ONNXRUNTIME_ROOT}/lib")
endif()

# 先建立 target: isp_core
add_library(isp_core SHARED
    isp_traditional/isp.cpp
    isp_traditional/isp_c.cpp
)

target_include_directories(isp_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/isp_traditional
    /usr/include/opencv4
    ${OpenCV_INCLUDE_DIRS}
    ${ONNXRUNTIME_INCLUDE_DIRS}
    ${LIBRAW_INCLUDE_DIRS}
)

if(ONNXRUNTIME_LIB_DIRS)
    target_link_directories(isp_core PUBLIC ${ONNXRUNTIME_LIB_DIRS})
endif()
if(LIBRAW_LIBRARY_DIRS)
    target_link_directories(isp_core PUBLIC ${LIBRAW_LIBRARY_DIRS})
endif()

target_link_libraries(isp_core PUBLIC
    ${OpenCV_LIBS}
    ${LIBRAW_LIBRARIES}
    onnxruntime
)

set_target_properties(isp_core PROPERTIES
    BUILD_RPATH "$ORIGIN;${ONNXRUNTIME_LIB_DIRS}"
    INSTALL_RPATH "$ORIGIN;${ONNXRUNTIME_LIB_DIRS}"
)

option(BUILD_ISP_TEST "Build test executable from main.cpp" OFF)
if(BUILD_ISP_TEST)
    add_executable(isp_test isp_traditional/main.cpp)
    target_link_libraries(isp_test PRIVATE isp_core)
endif()


option(ENABLE_TENSORRT "Enable TensorRT AI denoise backend" OFF)
if(ENABLE_TENSORRT)
    find_package(CUDAToolkit REQUIRED)
    find_library(NVINFER_LIB NAMES nvinfer)

    if(NOT NVINFER_LIB)
        message(FATAL_ERROR "ENABLE_TENSORRT=ON 但找不到 libnvinfer")
    endif()

    target_compile_definitions(isp_core PRIVATE ENABLE_TENSORRT)
    target_link_libraries(isp_core PRIVATE
        ${NVINFER_LIB}
        CUDA::cudart
    )
endif()
