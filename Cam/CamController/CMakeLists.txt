cmake_minimum_required(VERSION 3.16)
project(CamController LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(CamController SHARED
    src/CamController.cpp

)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(CamController PRIVATE -Wall -Wextra)
endif()

target_include_directories(CamController
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        /usr/include/opencv4
)

find_package(OpenCV QUIET)
if(OpenCV_FOUND)
    target_link_libraries(CamController PRIVATE ${OpenCV_LIBS})
else()
    # 若系統環境需直接指定 408 函式庫，只挑實際用到的模組（例如 core、imgproc）
    target_link_libraries(CamController PRIVATE
        /usr/lib/libopencv_core.so.408
        /usr/lib/libopencv_imgproc.so.408
    )
endif()

set_target_properties(CamController PROPERTIES
    BUILD_RPATH "$ORIGIN"
    INSTALL_RPATH "$ORIGIN"
)

include(GNUInstallDirs)
install(TARGETS CamController
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
