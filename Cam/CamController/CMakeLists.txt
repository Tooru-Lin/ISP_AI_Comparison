cmake_minimum_required(VERSION 3.16)
project(CamController)

# 1. 建立共用函式庫
add_library(CamController SHARED 
    src/CamController.cpp
    src/CamWrapper.cpp
)

# 2. 設定模組自身的標頭檔路徑
target_include_directories(CamController PUBLIC 
    include
)

# 3. 直接在模組內明確指定 OpenCV 4.8.0 的標頭檔路徑
target_include_directories(CamController PRIVATE
    /usr/include/opencv4
)

# 4. 直接連結 /usr/lib/ 底下的 .so.408 函式庫
file(GLOB OpenCV_LIBS "/usr/lib/libopencv_*.so.408")
target_link_libraries(CamController PRIVATE
    ${OpenCV_LIBS}
)