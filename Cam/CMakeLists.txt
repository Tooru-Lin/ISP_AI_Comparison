cmake_minimum_required(VERSION 3.16)
project(MultiModuleProject VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_BUILD_TYPE Debug)
add_compile_options(-g -O0)

# 1. 設定 OpenCV 4.8.0 的標頭檔路徑
set(OpenCV_INCLUDE_DIRS /usr/include/opencv4)

# 2. 精準抓取 /usr/lib/ 底下帶有 .408 的 OpenCV 共用函式庫
file(GLOB OpenCV_LIBS 
    "/usr/lib/libopencv_*.so.408"
)

message(STATUS "Found OpenCV 4.8 libraries: ${OpenCV_LIBS}")

# 3. 引入 CamController 子模組
add_subdirectory(CamController)

# 建立測試執行檔
add_executable(run_test main.cpp)

# 確保測試檔找得到標頭檔（指到目錄，不指到 .h 檔）
target_include_directories(run_test PRIVATE 
    CamController/include
    /usr/include/opencv4
    ${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/isp_traditional
)

# 函式庫搜尋目錄放在 target_link_libraries 之前
target_link_directories(run_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/build
)

# 連結 CamController、isp_core 與 OpenCV
target_link_libraries(run_test PRIVATE 
    CamController
    isp_core
    ${OpenCV_LIBS}
)

# 讓執行檔在執行期找得到 libisp_core.so（視需要加上 onnxruntime 路徑）
set_target_properties(run_test PROPERTIES
    BUILD_RPATH "${CMAKE_CURRENT_SOURCE_DIR}/../isp_traditional/build;/opt/onnxruntime/lib"
)
