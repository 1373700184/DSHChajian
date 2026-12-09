cmake_minimum_required(VERSION 3.24)
project(UiaBridge LANGUAGES CXX)

add_executable(UiaBridge main.cpp)
target_compile_features(UiaBridge PRIVATE cxx_std_20)
target_compile_definitions(UiaBridge PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(UiaBridge PRIVATE Ole32 OleAut32 Uiautomationcore)

if(MSVC)
  target_compile_options(UiaBridge PRIVATE /W4 /EHsc /utf-8)
  target_link_options(UiaBridge PRIVATE /SUBSYSTEM:CONSOLE)
endif()
