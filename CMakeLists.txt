cmake_minimum_required(VERSION 3.21)
# The rack CLI core builds with the Makefile; this project is the window:
# a Qt6/QML app in src/gui over the same scan/state/emit C code.
project(hururack-gui VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)
# Qt6::Test is only needed for the test executables; requiring it for a
# plain application build forces test components onto every builder.
option(HURURACK_BUILD_TESTS "Build the Qt test executables" ON)

add_library(hururack_gui_core STATIC
  src/hururack_scan.c
  src/hururack_state.c
  src/hururack_emit.c
  src/glue_clock.c
  src/gui/rackmodel.cpp src/gui/rackmodel.h
  src/gui/theme.cpp src/gui/theme.h)
target_include_directories(hururack_gui_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/gui ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(hururack_gui_core PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 m dl)
target_compile_options(hururack_gui_core PUBLIC -Wall -Wextra)
target_compile_definitions(hururack_gui_core PUBLIC HURURACK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

qt_add_executable(hururack-gui src/gui/main.cpp)
target_link_libraries(hururack-gui PRIVATE hururack_gui_core)
target_compile_definitions(hururack-gui PRIVATE HURURACK_GUI_VERSION="${PROJECT_VERSION}")

set(qml_files Main.qml)
set(qml_sources "")
foreach(qml IN LISTS qml_files)
  set_source_files_properties(src/gui/${qml} PROPERTIES QT_RESOURCE_ALIAS ${qml})
  list(APPEND qml_sources src/gui/${qml})
endforeach()
qt_add_qml_module(hururack-gui
  URI HuruRack
  VERSION 1.0
  RESOURCE_PREFIX /qt/qml
  OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/HuruRack
  QML_FILES ${qml_sources})

install(TARGETS hururack-gui RUNTIME DESTINATION bin)
install(FILES pkgbuild/hururack-gui.desktop
        DESTINATION share/applications)
install(FILES pkgbuild/hururack-gui.svg
        DESTINATION share/icons/hicolor/scalable/apps)

if(HURURACK_BUILD_TESTS)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  enable_testing()
  add_executable(hururack_gui_tests tests/gui_tests.cpp)
  target_link_libraries(hururack_gui_tests PRIVATE hururack_gui_core Qt6::Test)
  add_test(NAME hururack_gui_tests COMMAND hururack_gui_tests)
  set_tests_properties(hururack_gui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

  add_executable(hururack_qml_wiring_tests tests/qml_wiring_tests.cpp)
  target_link_libraries(hururack_qml_wiring_tests PRIVATE hururack_gui_core Qt6::Test Qt6::Quick)
  target_compile_definitions(hururack_qml_wiring_tests PRIVATE HURURACK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME hururack_qml_wiring_tests COMMAND hururack_qml_wiring_tests)
  set_tests_properties(hururack_qml_wiring_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
