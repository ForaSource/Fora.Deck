cmake_minimum_required(VERSION 3.21)
project(foradeck_workspace_plugin LANGUAGES CXX)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core)
include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/plugin_abi.cmake")
add_library(foradeck_workspace_plugin MODULE workspace_plugin.cpp)
set_target_properties(foradeck_workspace_plugin PROPERTIES
        AUTOMOC ON CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON
        PREFIX "" OUTPUT_NAME plugin)
target_include_directories(foradeck_workspace_plugin PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../sdk")
target_link_libraries(foradeck_workspace_plugin PRIVATE Qt6::Core)
set(manifest_template [=[
{
  "id": "example.workspaces-cpp",
  "name": "Workspace list (C++)",
  "version": "1.0.0",
  "api_version": 1,
  "kind": "cpp",
  "abi": "@foradeck_plugin_abi@"
}
]=])
string(CONFIGURE "${manifest_template}" manifest @ONLY)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/manifests/$<CONFIG>/manifest.json" CONTENT "${manifest}")
# Keep the generated manifest separate from the binary's directory for single-config generators too.
add_custom_command(TARGET foradeck_workspace_plugin POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/manifests/$<CONFIG>/manifest.json"
        "$<TARGET_FILE_DIR:foradeck_workspace_plugin>/manifest.json")
