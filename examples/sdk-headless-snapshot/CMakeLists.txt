cmake_minimum_required(VERSION 3.18)
project(northstar_headless_snapshot C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(NS_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../dist/sdk" CACHE PATH "Path to exported SDK directory")
if(WIN32)
  set(NS_ARCH "x64" CACHE STRING "Target architecture (x64 or x86)")
else()
  set(NS_ARCH "linux-x64" CACHE STRING "Target architecture (e.g. linux-x64)")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(NS_DEPS REQUIRED glib-2.0 gobject-2.0 gio-2.0 cairo harfbuzz fontconfig freetype2 zlib)
endif()

foreach(target_pair "headless-snapshot;main.c" "headless-snapshot-cpp;main.cpp")
  list(GET target_pair 0 TGT)
  list(GET target_pair 1 SRC)
  add_executable(${TGT} ${SRC})
  target_include_directories(${TGT} PRIVATE "${NS_SDK_ROOT}/include")
  target_link_libraries(${TGT} PRIVATE
    "${NS_SDK_ROOT}/lib/${NS_ARCH}/libnorthstar_gui_headless.a"
  )
  if(WIN32)
    target_link_options(${TGT} PRIVATE
      -static-libgcc -Wl,-Bstatic -lwinpthread -lstdc++ -Wl,-Bdynamic
      -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608
    )
    target_link_libraries(${TGT} PRIVATE
      gdi32 ole32 oleaut32 uuid advapi32 user32 ws2_32 msimg32 shell32 bcrypt m
    )
  else()
    target_include_directories(${TGT} PRIVATE ${NS_DEPS_INCLUDE_DIRS})
    target_link_libraries(${TGT} PRIVATE ${NS_DEPS_LIBRARIES} m dl pthread)
    target_link_options(${TGT} PRIVATE -Wl,--gc-sections -Wl,-s)
  endif()
endforeach()
