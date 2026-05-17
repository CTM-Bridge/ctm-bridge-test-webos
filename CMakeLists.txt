cmake_minimum_required(VERSION 3.19)
project(cmu_bridge_test VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(SDL2_TTF REQUIRED SDL2_ttf)

add_executable(cmu_bridge_test
  src/main.c
)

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

install(FILES deploy/webos/appinfo.json DESTINATION .)
install(FILES "${CMAKE_SOURCE_DIR}/icon.png" DESTINATION . OPTIONAL)
install(FILES "${CMAKE_SOURCE_DIR}/assets/font.ttf" DESTINATION assets)
install(TARGETS cmu_bridge_test DESTINATION bin)

set(CPACK_PACKAGE_NAME "com.local.cmubridge")
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}_${PROJECT_VERSION}_arm")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_SOURCE_DIR}/dist")
set(CPACK_GENERATOR "External")
set(CPACK_EXTERNAL_ENABLE_STAGING TRUE)
set(CPACK_MONOLITHIC_INSTALL TRUE)
configure_file(cmake/AresPackage.cmake.in AresPackage.cmake @ONLY)
set(CPACK_EXTERNAL_PACKAGE_SCRIPT "${CMAKE_BINARY_DIR}/AresPackage.cmake")

include(CPack)
