cmake_minimum_required(VERSION 3.16)
project(fcitx5-touchvk VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)

find_package(ECM REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
find_package(Fcitx5Core REQUIRED)
find_package(Fcitx5Utils REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick DBus WaylandClient)
find_package(LayerShellQt REQUIRED)

# addon（轻量，无 GUI，管进程生命周期）
add_library(touchvk SHARED touchvk.cpp)
target_compile_definitions(touchvk PRIVATE QT_NO_FOREACH QT_NO_KEYWORDS)
target_link_libraries(touchvk Fcitx5::Core Fcitx5::Utils Qt6::Core Qt6::DBus)
install(TARGETS touchvk DESTINATION /usr/lib/fcitx5)

# 独立面板进程
add_executable(touchvk-panel panel-main.cpp)
target_compile_definitions(touchvk-panel PRIVATE QT_NO_FOREACH QT_NO_KEYWORDS)
target_link_libraries(touchvk-panel Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::DBus LayerShellQt::Interface)
install(TARGETS touchvk-panel DESTINATION /usr/lib/fcitx5)

install(FILES touchvk.conf DESTINATION /usr/share/fcitx5/addon)
install(FILES Keyboard.qml DESTINATION /usr/share/fcitx5/touchvk)
