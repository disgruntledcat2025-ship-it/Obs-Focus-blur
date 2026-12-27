cmake_minimum_required(VERSION 3.28...3.30)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)
project(${_name} VERSION ${_version})

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
find_package(Qt6 COMPONENTS Core Gui REQUIRED)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE
  OBS::libobs
  Qt6::Core
  Qt6::Gui
  windowsapp
  ole32
  uuid
)

target_compile_features(${CMAKE_PROJECT_NAME} PRIVATE cxx_std_20)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE
  src/plugin-main.cpp
  src/player-filter.cpp
  src/audio-meter.cpp
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src)
set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

install(DIRECTORY effects DESTINATION "${_name}/data")
install(DIRECTORY locale DESTINATION "${_name}/data")
