cmake_minimum_required(VERSION 3.20)
project(northstar-sdk-demo LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(NS_SDK_ARCH "x86")
else()
  set(NS_SDK_ARCH "x64")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include/northstar_gui_sdk.h")
  set(_NS_DEFAULT_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/sdk")
else()
  set(_NS_DEFAULT_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../sdk")
endif()
set(NS_SDK_ROOT "${_NS_DEFAULT_SDK_ROOT}" CACHE PATH "Path to exported SDK directory")

file(RELATIVE_PATH NS_SDK_LIB_DIR "${CMAKE_CURRENT_BINARY_DIR}"
     "${NS_SDK_ROOT}/lib/${NS_SDK_ARCH}")

set(APP_RC "")
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/app.rc")
  set(APP_RC assets/app.rc)
endif()

# Default target: C++17 launcher (0 third-party DLLs, Windows GUI)
add_executable(sdk-demo WIN32 src/main.cpp ${APP_RC})
target_include_directories(sdk-demo PRIVATE "${NS_SDK_ROOT}/include")
target_compile_options(sdk-demo PRIVATE -Os -ffunction-sections -fdata-sections)
target_link_libraries(sdk-demo PRIVATE
  "-L${NS_SDK_LIB_DIR}"
  northstar_gui_sdk
  -static-libstdc++
  -static-libgcc
  -Wl,-Bstatic winpthread -Wl,-Bdynamic
  gdi32 winmm shell32 ole32 oleaut32 uuid imm32 version setupapi bcrypt advapi32 user32 ws2_32 msimg32 m
)
target_link_options(sdk-demo PRIVATE -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608)

add_custom_command(TARGET sdk-demo POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:sdk-demo>/web"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/web/index.html"
    "$<TARGET_FILE_DIR:sdk-demo>/web/index.html"
)

# Optional reference target: pure C11 minimal launcher
add_executable(sdk-demo-c WIN32 src/main_c_minimal.c ${APP_RC})
target_include_directories(sdk-demo-c PRIVATE "${NS_SDK_ROOT}/include")
target_compile_options(sdk-demo-c PRIVATE -Os -ffunction-sections -fdata-sections)
target_link_libraries(sdk-demo-c PRIVATE
  "-L${NS_SDK_LIB_DIR}"
  northstar_gui_sdk
  -static-libgcc
  -Wl,-Bstatic winpthread -Wl,-Bdynamic
  gdi32 winmm shell32 ole32 oleaut32 uuid imm32 version setupapi bcrypt advapi32 user32 ws2_32 msimg32 m
)
target_link_options(sdk-demo-c PRIVATE -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608)
