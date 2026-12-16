cmake_minimum_required(VERSION 3.16)
project(MultiModuleProject VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()
add_compile_options(-g -O0)

# 優先找系統 OpenCV；找不到再退回指定的 4.8.0 (.so.408) 模組
find_package(OpenCV QUIET)
if(OpenCV_FOUND)
    set(CAM_OPENCV_LIBS ${OpenCV_LIBS})
    set(CAM_OPENCV_INC ${OpenCV_INCLUDE_DIRS})
else()
    set(CAM_OPENCV_INC /usr/include/opencv4)
    set(CAM_OPENCV_LIBS
        /usr/lib/libopencv_core.so.408
        /usr/lib/libopencv_imgproc.so.408
        /usr/lib/libopencv_highgui.so.408
    )
endif()

add_subdirectory(CamController)

add_executable(run_test main.cpp)

target_include_directories(run_test PRIVATE
    ${CAM_OPENCV_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/isp_traditional
)

target_link_directories(run_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/build
)

target_link_libraries(run_test PRIVATE
    CamController
    isp_core
    ${CAM_OPENCV_LIBS}
)

set_target_properties(run_test PROPERTIES
    BUILD_RPATH "${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/build;/opt/onnxruntime/lib"
    INSTALL_RPATH "$ORIGIN"
)
