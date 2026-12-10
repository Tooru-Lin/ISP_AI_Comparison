cmake_minimum_required(VERSION 3.16)
project(MultiModuleProject VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 1. 設定 OpenCV 4.8.0 的標頭檔路徑
set(OpenCV_INCLUDE_DIRS /usr/include/opencv4)

# 2. 精準抓取 /usr/lib/ 底下帶有 .408 的 OpenCV 共用函式庫
file(GLOB OpenCV_LIBS 
    "/usr/lib/libopencv_*.so.408"
)

# 輸出找到的庫確認是否正確
message(STATUS "Found OpenCV 4.8 libraries: ${OpenCV_LIBS}")

# 3. 引入 CamController 子模組
add_subdirectory(CamController)

# 建立測試執行檔
add_executable(run_test main.cpp)

# 連結你的 CamController 函式庫與 OpenCV
target_link_libraries(run_test PRIVATE 
    CamController
    ${OpenCV_LIBS}
)

# 確保測試檔找得到 CamController 的標頭檔
target_include_directories(run_test PRIVATE 
    CamController/include
    /usr/include/opencv4
)