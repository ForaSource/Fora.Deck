find_package(Qt6 6.5 REQUIRED COMPONENTS Test)

function(foradeck_add_test name)
    add_executable(${name} ${ARGN})
    set_target_properties(${name} PROPERTIES AUTOMOC ON)
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/desktop")
    target_link_libraries(${name} PRIVATE foradeck_core Qt6::Test)
    if(MSVC)
        target_compile_options(${name} PRIVATE /utf-8)
    endif()
    # Windows runners can send Qt Test output to the debugger instead of CTest.
    if(WIN32 AND DEFINED ENV{GITHUB_ACTIONS})
        add_test(NAME ${name} COMMAND ${name} -o -,txt -o ${name}.txt,txt)
    else()
        add_test(NAME ${name} COMMAND ${name})
    endif()
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endfunction()

foradeck_add_test(update_checker_test update_checker_test.cpp
    ../desktop/UpdateChecker.cpp ../desktop/UpdateChecker.h)
target_link_libraries(update_checker_test PRIVATE Qt6::Network Qt6::Widgets)

foradeck_add_test(core_test core_test.cpp)
foradeck_add_test(catalog_test catalog_test.cpp)
foradeck_add_test(plugin_package_test plugin_package_test.cpp)
target_link_libraries(plugin_package_test PRIVATE Qt6::Network)
foradeck_add_test(plugin_catalog_test plugin_catalog_test.cpp)
target_link_libraries(plugin_catalog_test PRIVATE foradeck_desktop)
foradeck_add_test(mcp_test mcp_test.cpp)
target_compile_definitions(mcp_test PRIVATE FORADECK_BINARY="$<TARGET_FILE:foradeck>")
add_dependencies(mcp_test foradeck)
if(WIN32)
    add_test(NAME plugin_manual_test
            COMMAND ${CMAKE_COMMAND} -E compare_files "${PROJECT_SOURCE_DIR}/docs/plugin-authoring.md"
                    "$<TARGET_FILE_DIR:foradeck>/${plugin_manual_name}")
endif()
foradeck_add_test(plugin_presentation_test plugin_presentation_test.cpp)
target_link_libraries(plugin_presentation_test PRIVATE foradeck_desktop)
# The GUI suites take longer on hosted runners with MSVC Debug.
if(MSVC)
    set_tests_properties(plugin_presentation_test PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,240,60>")
endif()
foradeck_add_test(plugin_runner_test plugin_runner_test.cpp)
target_link_libraries(plugin_runner_test PRIVATE foradeck_desktop)
set_target_properties(plugin_runner_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
add_dependencies(plugin_runner_test foradeck-plugin-host)
if(EXISTS "${PROJECT_SOURCE_DIR}/examples/plugins/native/CMakeLists.txt")
    add_subdirectory(../examples/plugins/native native_plugin_example EXCLUDE_FROM_ALL)
    foradeck_add_test(plugin_native_test plugin_native_test.cpp)
    target_link_libraries(plugin_native_test PRIVATE foradeck_desktop)
    if(MSVC)
        set_tests_properties(plugin_native_test PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,180,60>")
    endif()
    target_compile_definitions(plugin_native_test PRIVATE SAMPLE_PLUGIN="$<TARGET_FILE:foradeck_workspace_plugin>")
    add_dependencies(plugin_native_test foradeck_workspace_plugin)
    set(plugin_native_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/plugin_native_fixture/$<CONFIG>")
    set_target_properties(plugin_native_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${plugin_native_fixture_dir}")
    add_library(removed_ui_plugin_fixture MODULE removed_ui_plugin_fixture.cpp)
    set_target_properties(removed_ui_plugin_fixture PROPERTIES AUTOMOC ON
        LIBRARY_OUTPUT_DIRECTORY "${plugin_native_fixture_dir}/plugins"
        RUNTIME_OUTPUT_DIRECTORY "${plugin_native_fixture_dir}/plugins")
    target_link_libraries(removed_ui_plugin_fixture PRIVATE Qt6::Core)
    target_compile_definitions(plugin_native_test PRIVATE REMOVED_UI_PLUGIN="$<TARGET_FILE_NAME:removed_ui_plugin_fixture>")
    add_dependencies(plugin_native_test removed_ui_plugin_fixture)
else()
    message(STATUS "Native example absent, skipping plugin_native_test")
endif()

if(IS_DIRECTORY "${PROJECT_SOURCE_DIR}/examples/plugins/javascript" AND
   IS_DIRECTORY "${PROJECT_SOURCE_DIR}/examples/plugins/javascript-pages" AND
   IS_DIRECTORY "${PROJECT_SOURCE_DIR}/examples/plugins/javascript-violet-theme")
    foradeck_add_test(plugin_javascript_test plugin_javascript_test.cpp)
    target_link_libraries(plugin_javascript_test PRIVATE foradeck_desktop)
    set_target_properties(plugin_javascript_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    target_compile_definitions(plugin_javascript_test PRIVATE SAMPLE_JS_DIR="${PROJECT_SOURCE_DIR}/examples/plugins/javascript")
    add_dependencies(plugin_javascript_test foradeck-plugin-host)
    if(MSVC)
        set_tests_properties(plugin_javascript_test PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,480,60>")
    endif()
else()
    message(STATUS "JavaScript examples missing, skipping plugin_javascript_test")
endif()
foradeck_add_test(file_manager_test file_manager_test.cpp)
foradeck_add_test(launch_test launch_test.cpp)
target_link_libraries(launch_test PRIVATE Qt6::Network)
foradeck_add_test(system_monitor_test system_monitor_test.cpp)
target_link_libraries(system_monitor_test PRIVATE foradeck_desktop)
foradeck_add_test(profile_settings_test profile_settings_test.cpp)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(FORADECK_DBUS_RUN_SESSION dbus-run-session REQUIRED)
    add_executable(linux_portal_test linux_portal_test.cpp
        ../desktop/LinuxIntegration.cpp ../desktop/PlatformIntegration.h)
    set_target_properties(linux_portal_test PROPERTIES AUTOMOC ON)
    target_include_directories(linux_portal_test PRIVATE "${PROJECT_SOURCE_DIR}/desktop")
    target_link_libraries(linux_portal_test PRIVATE foradeck_core Qt6::Widgets Qt6::DBus Qt6::Test)
    add_test(NAME linux_portal_test COMMAND "${FORADECK_DBUS_RUN_SESSION}" -- $<TARGET_FILE:linux_portal_test>)
    set_tests_properties(linux_portal_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XDG_SESSION_TYPE=wayland" TIMEOUT 60)
endif()

foradeck_add_test(path_search_test path_search_test.cpp)
target_link_libraries(path_search_test PRIVATE Qt6::Widgets)

foradeck_add_test(library_model_test library_model_test.cpp
    ../desktop/LibraryModel.cpp ../desktop/LibraryModel.h ../desktop/appearance.cpp)
target_link_libraries(library_model_test PRIVATE Qt6::Widgets Qt6::Concurrent Qt6::Svg)

foradeck_add_test(desktop_motion_test desktop_motion_test.cpp)
target_link_libraries(desktop_motion_test PRIVATE foradeck_desktop)
if(FORADECK_ENABLE_BROWSER_EXTENSION)
    add_dependencies(desktop_motion_test foradeck-browser-host)
    target_compile_definitions(desktop_motion_test PRIVATE
        FORADECK_BROWSER_HOST="$<TARGET_FILE:foradeck-browser-host>")
endif()
# The combined GUI suite opens over a hundred windows. MSVC Debug is slower on hosted runners.
if(MSVC)
    set_tests_properties(desktop_motion_test PROPERTIES TIMEOUT "$<IF:$<CONFIG:Debug>,1440,300>")
elseif(WIN32)
    set_tests_properties(desktop_motion_test PROPERTIES TIMEOUT 240)
else()
    set_tests_properties(desktop_motion_test PROPERTIES TIMEOUT 120)
endif()

foradeck_add_test(notification_banner_test notification_banner_test.cpp
    ../desktop/NotificationBanner.cpp ../desktop/appearance.cpp)
target_link_libraries(notification_banner_test PRIVATE Qt6::Widgets Qt6::Svg)

option(FORADECK_BUILD_BENCHMARKS "Build optional local poll timing tool (not installed)" OFF)
if(FORADECK_BUILD_BENCHMARKS)
    add_executable(poll_benchmark poll_benchmark.cpp)
    target_link_libraries(poll_benchmark PRIVATE foradeck_core)
    add_executable(monitor_benchmark monitor_benchmark.cpp)
    target_include_directories(monitor_benchmark PRIVATE "${PROJECT_SOURCE_DIR}/desktop")
    target_link_libraries(monitor_benchmark PRIVATE foradeck_desktop)
endif()

foradeck_add_test(workspaces_test workspaces_test.cpp
    ../desktop/WorkspaceCapture.cpp ../desktop/WorkspaceCapture.h ../desktop/WorkspaceWindowBackend.h
    ../desktop/WorkspaceCoordinator.cpp ../desktop/WorkspaceCoordinator.h)
target_link_libraries(workspaces_test PRIVATE Qt6::Concurrent)

foradeck_add_test(automation_test automation_test.cpp)
target_link_libraries(automation_test PRIVATE foradeck_desktop)
if(WIN32)
    add_executable(automation_client_a automation_client.cpp)
    add_executable(automation_client_b automation_client.cpp)
    target_compile_definitions(automation_client_b PRIVATE FORADECK_SECOND_CLIENT=1)
    add_dependencies(automation_test automation_client_a automation_client_b)
    target_compile_definitions(automation_test PRIVATE
        CLIENT_A="$<TARGET_FILE:automation_client_a>" CLIENT_B="$<TARGET_FILE:automation_client_b>")
endif()
