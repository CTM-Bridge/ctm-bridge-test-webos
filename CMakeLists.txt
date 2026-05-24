cmake_minimum_required(VERSION 3.19)
project(cmu_bridge_test VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(SDL2_TTF REQUIRED SDL2_ttf)

set(LVGL_ROOT "${CMAKE_SOURCE_DIR}/third_party/lvgl")
if(NOT EXISTS "${LVGL_ROOT}/src/lvgl.h")
  message(FATAL_ERROR "LVGL source not found at ${LVGL_ROOT}. Put LVGL under third_party/lvgl.")
endif()

set(CMU_PREBUILT_LVGL "" CACHE FILEPATH "Optional prebuilt libcmu_lvgl.a to link instead of compiling LVGL")
if(CMU_PREBUILT_LVGL)
  if(NOT EXISTS "${CMU_PREBUILT_LVGL}")
    message(FATAL_ERROR "CMU_PREBUILT_LVGL does not exist: ${CMU_PREBUILT_LVGL}")
  endif()
  add_library(cmu_lvgl STATIC IMPORTED GLOBAL)
  set_target_properties(cmu_lvgl PROPERTIES IMPORTED_LOCATION "${CMU_PREBUILT_LVGL}")
  target_include_directories(cmu_lvgl INTERFACE
    "${LVGL_ROOT}"
    "${LVGL_ROOT}/src"
    "${CMAKE_SOURCE_DIR}/src/lvgl"
    ${SDL2_INCLUDE_DIRS}
  )
  target_compile_definitions(cmu_lvgl INTERFACE LV_CONF_INCLUDE_SIMPLE)
else()
  file(GLOB_RECURSE CMU_LVGL_SOURCES CONFIGURE_DEPENDS "${LVGL_ROOT}/src/*.c")
  add_library(cmu_lvgl STATIC ${CMU_LVGL_SOURCES})
  target_include_directories(cmu_lvgl PUBLIC
    "${LVGL_ROOT}"
    "${LVGL_ROOT}/src"
    "${CMAKE_SOURCE_DIR}/src/lvgl"
    ${SDL2_INCLUDE_DIRS}
  )
  target_compile_definitions(cmu_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
  target_compile_options(cmu_lvgl PRIVATE ${SDL2_CFLAGS_OTHER})
endif()

add_executable(cmu_bridge_test
  src/main.c
)

add_executable(cmu_bridge_lvgl_ui
  src/lvgl_ui.c
  src/tv_bridge_worker.c
)

add_executable(cmu_usbipd_webos
  src/usbip_exporter.c
)

# USB-HID bridge for the Steam Puck (or any /dev/hidrawN device) over TCP.
# No SDL, no UI -- pure POSIX. Same cmub_ protocol as main.c so the Windows
# side only needs a different physical backend pointing at this listener.
add_executable(cmu_hidraw_bridge
  src/hidraw_bridge.c
)
target_include_directories(cmu_hidraw_bridge PRIVATE src)
target_link_libraries(cmu_hidraw_bridge PRIVATE pthread)

target_include_directories(cmu_bridge_test PRIVATE
  src
  ${SDL2_INCLUDE_DIRS}
  ${SDL2_TTF_INCLUDE_DIRS}
)
target_compile_options(cmu_bridge_test PRIVATE
  ${SDL2_CFLAGS_OTHER}
  ${SDL2_TTF_CFLAGS_OTHER}
)
target_link_directories(cmu_bridge_test PRIVATE
  ${SDL2_LIBRARY_DIRS}
  ${SDL2_TTF_LIBRARY_DIRS}
)
target_link_libraries(cmu_bridge_test PRIVATE
  pthread
  ${SDL2_LIBRARIES}
  ${SDL2_TTF_LIBRARIES}
)

target_include_directories(cmu_bridge_lvgl_ui PRIVATE
  src
  ${SDL2_INCLUDE_DIRS}
  "${LVGL_ROOT}"
  "${LVGL_ROOT}/src"
)
target_compile_options(cmu_bridge_lvgl_ui PRIVATE
  ${SDL2_CFLAGS_OTHER}
)
target_link_directories(cmu_bridge_lvgl_ui PRIVATE
  ${SDL2_LIBRARY_DIRS}
)
target_link_libraries(cmu_bridge_lvgl_ui PRIVATE
  pthread
  m
  cmu_lvgl
  ${SDL2_LIBRARIES}
)

target_link_libraries(cmu_usbipd_webos PRIVATE
  pthread
)

install(FILES deploy/webos/appinfo.json DESTINATION .)
install(FILES "${CMAKE_SOURCE_DIR}/icon.png" DESTINATION . OPTIONAL)
install(FILES "${CMAKE_SOURCE_DIR}/icon_large.png" DESTINATION . OPTIONAL)
install(FILES "${CMAKE_SOURCE_DIR}/assets/font.ttf" DESTINATION assets)
install(TARGETS cmu_bridge_lvgl_ui cmu_usbipd_webos cmu_hidraw_bridge DESTINATION bin)

set(CPACK_PACKAGE_NAME "com.local.cmubridge")
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}_${PROJECT_VERSION}_arm")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_SOURCE_DIR}/dist")
set(CPACK_GENERATOR "External")
set(CPACK_EXTERNAL_ENABLE_STAGING TRUE)
set(CPACK_MONOLITHIC_INSTALL TRUE)
configure_file(cmake/AresPackage.cmake.in AresPackage.cmake @ONLY)
set(CPACK_EXTERNAL_PACKAGE_SCRIPT "${CMAKE_BINARY_DIR}/AresPackage.cmake")

include(CPack)
