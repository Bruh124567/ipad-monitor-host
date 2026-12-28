cmake_minimum_required(VERSION 3.20)
project(ipad_monitor_host CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(host_startup STATIC src/startup.cpp)
target_include_directories(host_startup PUBLIC src)
target_compile_definitions(host_startup PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(host_startup PRIVATE setupapi shell32)
if(MSVC)
  target_compile_options(host_startup PUBLIC /W4 /utf-8)
endif()

add_library(host_video STATIC
  src/capture.cpp
  src/desktop_stream.cpp
  src/h264_encoder_mf.cpp
  src/video_processor.cpp
  src/virtual_monitor.cpp
)
target_include_directories(host_video PUBLIC src PRIVATE common)
target_compile_definitions(host_video PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(host_video PUBLIC d3d11 dxgi mfplat mfuuid ole32 setupapi user32)
if(MSVC)
  target_compile_options(host_video PUBLIC /W4 /utf-8)
  # Windows N editions don't have mfplat.dll. Loading it late lets the host start there and say what is missing.
  target_link_libraries(host_video PUBLIC delayimp)
  target_link_options(host_video INTERFACE /DELAYLOAD:mfplat.dll)
endif()

add_executable(ipad_host src/main.cpp src/usbmux.cpp)
target_link_libraries(ipad_host PRIVATE host_startup host_video ws2_32 winmm)

option(BUILD_TESTING "Build the host tests" OFF)
if(BUILD_TESTING)
  enable_testing()
  add_executable(startup_tests tests/startup_tests.cpp)
  target_link_libraries(startup_tests PRIVATE host_startup)
  foreach(group IN ITEMS discovery parser setup readiness)
    add_test(NAME startup.${group} COMMAND startup_tests ${group})
    set_tests_properties(startup.${group} PROPERTIES LABELS unit TIMEOUT 15)
  endforeach()
  add_test(NAME startup.process COMMAND startup_tests process)
  set_tests_properties(startup.process PROPERTIES LABELS integration TIMEOUT 30)

  add_executable(video_tests tests/video_tests.cpp)
  target_link_libraries(video_tests PRIVATE host_video)
  foreach(group IN ITEMS protocol size annexb cursor convert)
    add_test(NAME video.${group} COMMAND video_tests ${group})
    set_tests_properties(video.${group} PROPERTIES LABELS unit TIMEOUT 15)
  endforeach()
  # Exit code 77 means that this PC has no usable encoder or display.
  foreach(group IN ITEMS encoder capture)
    add_test(NAME video.${group} COMMAND video_tests ${group})
    set_tests_properties(video.${group} PROPERTIES LABELS integration TIMEOUT 60 SKIP_RETURN_CODE 77)
  endforeach()
endif()
