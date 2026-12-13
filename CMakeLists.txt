cmake_minimum_required(VERSION 3.22)

# Prepare FabGL2 component discovery for Milestone 3 (unused until main REQUIRES fabgl)
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2/components/fabgl/CMakeLists.txt")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../FabGL2/components/fabgl")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(esp32-MultiBoot-fabgl2)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
endif()
