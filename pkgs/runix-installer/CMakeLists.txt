cmake_minimum_required(VERSION 3.25)
project(runix-installer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

# runix-installer-gui: the same installer drawn with vw, for desktop images.
# The console installer stays small and needs only ncurses.
option(RUNIX_INSTALLER_GUI "Build runix-installer-gui with vw" OFF)
option(RUNIX_INSTALLER_CONSOLE "Build the console installer and its tests" ON)

add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)

# Everything but the drawing: the screens' logic, config, install, probes, games.
add_library(installer-core STATIC
  src/app.cpp
  src/bricks.cpp
  src/config.cpp
  src/fetch.cpp
  src/games.cpp
  src/i18n.cpp
  src/install.cpp
  src/json.cpp
  src/nixlog.cpp
  src/process.cpp
  src/report.cpp
  src/snake.cpp
  src/system.cpp
  src/util.cpp
  src/view.cpp
  src/xpbd.cpp
)
target_include_directories(installer-core PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(installer-core PUBLIC Threads::Threads)

if(RUNIX_INSTALLER_CONSOLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(NCURSES REQUIRED IMPORTED_TARGET ncursesw)

  add_library(installer-console STATIC src/ui.cpp)
  target_link_libraries(installer-console PUBLIC installer-core PkgConfig::NCURSES)
  target_compile_definitions(installer-console PUBLIC NCURSES_WIDECHAR=1)

  add_executable(runix-installer src/main.cpp)
  target_link_libraries(runix-installer PRIVATE installer-console)
  install(TARGETS runix-installer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

  add_executable(runix-installer-tests tests/tests.cpp)
  target_link_libraries(runix-installer-tests PRIVATE installer-console)
  enable_testing()
  add_test(NAME runix-installer-tests COMMAND runix-installer-tests)
endif()

if(RUNIX_INSTALLER_GUI)
  find_package(vw 0.1 REQUIRED)
  add_executable(runix-installer-gui src/gui.cpp)
  target_link_libraries(runix-installer-gui PRIVATE installer-core vw::vw)
  install(TARGETS runix-installer-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
