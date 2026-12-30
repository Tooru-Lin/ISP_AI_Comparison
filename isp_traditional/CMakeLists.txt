cmake_minimum_required(VERSION 3.18)
project(isp_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(ISP_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/isp_traditional")

# ---------------------------------------------------------
# 選項開關
# ---------------------------------------------------------
option(ENABLE_CUDA "Enable CUDA GPU kernels and lifecycle" ON)
option(ENABLE_ONNXRUNTIME "Enable ONNX Runtime backend" ON)
option(ENABLE_TENSORRT "Enable TensorRT AI denoise backend" ON)
option(BUILD_ISP_TEST "Build test executable from main.cpp" OFF)

# ---------------------------------------------------------
# 基礎相依套件
# ---------------------------------------------------------
find_package(OpenCV REQUIRED)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBRAW libraw)
endif()

# ---------------------------------------------------------
# 來源檔案清單
# ---------------------------------------------------------
set(ISP_SOURCES
    "${ISP_SRC_DIR}/isp.cpp"
    "${ISP_SRC_DIR}/isp_c.cpp"
)

set(ISP_PUBLIC_LIBS
    ${OpenCV_LIBS}
)

set(ISP_PRIVATE_LIBS)
set(ISP_COMPILE_DEFS)

# ---------------------------------------------------------
# CUDA / GPU 後端
# ---------------------------------------------------------
if(ENABLE_CUDA OR ENABLE_TENSORRT)
    enable_language(CUDA)
    find_package(CUDAToolkit REQUIRED)

    set(CMAKE_CUDA_STANDARD 17)
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
    set(CMAKE_CUDA_SEPARABLE_COMPILATION ON)

    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
        set(CMAKE_CUDA_ARCHITECTURES native)
    endif()

    list(APPEND ISP_SOURCES
        "${ISP_SRC_DIR}/isp_gpu_kernels.cu"
        "${ISP_SRC_DIR}/isp_gpu_bilateral.cu"
        "${ISP_SRC_DIR}/isp_gpu_lifecycle.cpp"
    )
    list(APPEND ISP_COMPILE_DEFS ENABLE_CUDA)
    list(APPEND ISP_PRIVATE_LIBS CUDA::cudart)
endif()

# ---------------------------------------------------------
# ONNX Runtime 後端
# ---------------------------------------------------------
set(_DEFAULT_ORT_ROOT "")
if(EXISTS "/opt/onnxruntime/include/onnxruntime_cxx_api.h")
    set(_DEFAULT_ORT_ROOT "/opt/onnxruntime")
endif()

set(ONNXRUNTIME_ROOT "${_DEFAULT_ORT_ROOT}" CACHE PATH "Path to ONNX Runtime root directory")
set(ONNXRUNTIME_INCLUDE_DIRS "")
set(ONNXRUNTIME_LIB_DIRS "")

if(ENABLE_ONNXRUNTIME)
    if(ONNXRUNTIME_ROOT)
        set(ONNXRUNTIME_INCLUDE_DIRS "${ONNXRUNTIME_ROOT}/include")
        set(ONNXRUNTIME_LIB_DIRS "${ONNXRUNTIME_ROOT}/lib")
    endif()

    find_library(ONNXRUNTIME_LIB
        NAMES onnxruntime
        HINTS ${ONNXRUNTIME_LIB_DIRS}
    )
    if(NOT ONNXRUNTIME_LIB)
        message(FATAL_ERROR "ENABLE_ONNXRUNTIME=ON 但找不到 libonnxruntime，請指定 -DONNXRUNTIME_ROOT=/path/to/onnxruntime")
    endif()

    list(APPEND ISP_SOURCES "${ISP_SRC_DIR}/isp_gpu_onnx.cpp")
    list(APPEND ISP_COMPILE_DEFS ENABLE_ONNXRUNTIME)
    list(APPEND ISP_PUBLIC_LIBS ${ONNXRUNTIME_LIB})
endif()

# ---------------------------------------------------------
# TensorRT 後端
# ---------------------------------------------------------
if(ENABLE_TENSORRT)
    find_library(NVINFER_LIB NAMES nvinfer)
    if(NOT NVINFER_LIB)
        message(FATAL_ERROR "ENABLE_TENSORRT=ON 但找不到 libnvinfer")
    endif()

    list(APPEND ISP_SOURCES "${ISP_SRC_DIR}/isp_gpu_trt.cpp")
    list(APPEND ISP_COMPILE_DEFS ENABLE_TENSORRT ${ISP_COMPILE_DEFS})
    list(APPEND ISP_PRIVATE_LIBS ${NVINFER_LIB})
endif()

# ---------------------------------------------------------
# 建立 target: isp_core
# ---------------------------------------------------------
add_library(isp_core SHARED ${ISP_SOURCES})

target_include_directories(isp_core PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${ONNXRUNTIME_INCLUDE_DIRS}
)

if(LIBRAW_LIBRARY_DIRS)
    target_link_directories(isp_core PUBLIC ${LIBRAW_LIBRARY_DIRS})
endif()

if(LIBRAW_LIBRARIES)
    list(APPEND ISP_PUBLIC_LIBS ${LIBRAW_LIBRARIES})
endif()

target_compile_definitions(isp_core PRIVATE ${ISP_COMPILE_DEFS})

target_link_libraries(isp_core
    PUBLIC ${ISP_PUBLIC_LIBS}
    PRIVATE ${ISP_PRIVATE_LIBS}
)

set(_RPATH_DIRS "$ORIGIN")
if(ONNXRUNTIME_LIB_DIRS)
    list(APPEND _RPATH_DIRS "${ONNXRUNTIME_LIB_DIRS}")
endif()
list(JOIN _RPATH_DIRS ";" _RPATH_STR)

set_target_properties(isp_core PROPERTIES
    BUILD_RPATH "${_RPATH_STR}"
    INSTALL_RPATH "${_RPATH_STR}"
)

# ---------------------------------------------------------
# 測試執行檔
# ---------------------------------------------------------
if(BUILD_ISP_TEST)
    add_executable(isp_test "${ISP_SRC_DIR}/main.cpp")
    target_link_libraries(isp_test PRIVATE isp_core)
endif()
