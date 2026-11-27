cmake_minimum_required(VERSION 3.20)
project(LteLabUi LANGUAGES CXX)

find_package(Qt6 6.2 REQUIRED COMPONENTS Widgets)
find_package(PkgConfig REQUIRED)
find_package(spdlog REQUIRED)
pkg_check_modules(GNURADIO REQUIRED IMPORTED_TARGET gnuradio-blocks>=3.10 gnuradio-zeromq>=3.10)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)

add_executable(lte-lab-ui
    src/main.cpp
    src/mainwindow.cpp src/mainwindow.h src/mainwindow.ui
    src/labrunner.cpp src/labrunner.h
)
target_link_libraries(lte-lab-ui PRIVATE Qt6::Widgets)
target_compile_definitions(lte-lab-ui PRIVATE LTE_LAB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(lte-lab-broker radio/iq_broker.cpp)
target_link_libraries(lte-lab-broker PRIVATE PkgConfig::GNURADIO spdlog::spdlog)

add_dependencies(lte-lab-ui lte-lab-broker)
