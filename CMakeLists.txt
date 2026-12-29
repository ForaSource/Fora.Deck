cmake_minimum_required(VERSION 3.21)

include(cmake/version.cmake)
project(foradeck VERSION "${FORADECK_NUMERIC_VERSION}" LANGUAGES C CXX)

# Use extraction timestamps for files from downloaded archives.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Honor shared project flags when checking IPO/LTO support.
if(POLICY CMP0138)
    cmake_policy(SET CMP0138 NEW)
endif()

if(WIN32)
    foreach(foradeck_component IN ITEMS FORADECK_VERSION_MAJOR FORADECK_VERSION_MINOR FORADECK_VERSION_PATCH)
        if(${foradeck_component} GREATER 65535)
            message(FATAL_ERROR "Windows version components must be in the range 0..65535.")
        endif()
    endforeach()
    enable_language(RC)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Fora.Deck supports Windows and Linux.")
endif()

# ------------------------------------------------------------
# Language standard
# ------------------------------------------------------------

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Used by clang-tidy and other tools.
# Supported by Ninja and Makefiles generators.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ------------------------------------------------------------
# Build options
# ------------------------------------------------------------

option(FORADECK_ENABLE_IPO
        "Enable IPO/LTO for Release builds when supported"
        ON
)

option(FORADECK_NATIVE_CPU
        "Optimize Release builds for the build computer CPU (not portable)"
        OFF
)

option(FORADECK_ENABLE_CLANG_TIDY "Analyze the project's C++ sources with clang-tidy" OFF)
option(FORADECK_ENABLE_BROWSER_EXTENSION "Build and bundle the optional browser extension" OFF)
option(FORADECK_ENABLE_SMART_SEARCH "Include the local CPU image search runtime on x86-64" ON)

# ------------------------------------------------------------
# Dependencies
# ------------------------------------------------------------

include(CTest)
include(FetchContent)
find_package(Threads REQUIRED)
if(WIN32)
    set(CMAKE_INSTALL_BINDIR ".")
endif()
include(GNUInstallDirs)
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Concurrent Network Svg)
find_package(Qt6 6.5 REQUIRED COMPONENTS Qml)
find_package(Qt6 6.5 REQUIRED COMPONENTS LinguistTools)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(FORADECK_BWRAP_EXECUTABLE "" CACHE FILEPATH "Trusted absolute bubblewrap path for custom Linux builds")
    if(FORADECK_BWRAP_EXECUTABLE AND NOT IS_ABSOLUTE "${FORADECK_BWRAP_EXECUTABLE}")
        message(FATAL_ERROR "FORADECK_BWRAP_EXECUTABLE must be an absolute path.")
    endif()
    find_package(Qt6 6.5 REQUIRED COMPONENTS DBus)
    find_package(X11)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(workspace_x11 QUIET IMPORTED_TARGET xcb xcb-randr xcb-res)
    endif()
endif()

include(cmake/plugin_abi.cmake)
include(cmake/qtkeychain.cmake)

FetchContent_Declare(sqlite3
        URL
        https://sqlite.org/2026/sqlite-amalgamation-3540000.zip
        URL_HASH
        SHA3_256=7b670a62fdfbd672b75fef004cb703c8a3e87d3a5cc7d675b4a08337004a2d93
)

FetchContent_MakeAvailable(sqlite3)

# The amalgamation archive contains sources without a CMake project.
add_library(sqlite3 STATIC
        "${sqlite3_SOURCE_DIR}/sqlite3.c"
)
target_compile_definitions(sqlite3 PRIVATE SQLITE_ENABLE_FTS5)

target_include_directories(sqlite3 SYSTEM PUBLIC
        "${sqlite3_SOURCE_DIR}"
)

target_link_libraries(sqlite3 PUBLIC
        Threads::Threads
        ${CMAKE_DL_LIBS}
)

# ------------------------------------------------------------
# Application
# ------------------------------------------------------------

add_library(foradeck_core STATIC
        src/BrowserSession.h src/BrowserSession.cpp
        src/BrowserDevTools.cpp
        src/WorkspaceTypes.h src/WorkspaceTypes.cpp
        src/CatalogTypes.h src/FileCollection.h src/FileCollection.cpp
        src/OperationTypes.h
        src/PluginApi.h src/PluginApi.cpp
        src/PluginMcp.h src/PluginMcp.cpp
        src/AssistantTools.h src/AssistantTools.cpp src/CloudModels.cpp
        src/PluginPackage.h src/PluginPackage.cpp
        src/PluginMarket.h src/PluginMarket.cpp
        src/PathHelpers.h
        src/ApplicationPaths.h
        src/SearchQuery.h
        src/SearchQuery.cpp
        src/FileQuery.h src/FileQuery.cpp
        src/ProfileBackup.h
        src/ProfileBackup.cpp
        src/ProfileSettings.h
        src/ProfileSettings.cpp

        src/ProfileSchema.h src/ProfileSchema.cpp
        src/LaunchIdentity.h src/LaunchIdentity.cpp
        src/LaunchArguments.h src/LaunchArguments.cpp
        src/SqliteHelpers.h

        src/Application.cpp
        src/Application.h
        src/DiscoveryWatch.cpp
        src/DiscoveryWatch.h
        src/ProcessingBudget.cpp
        src/ProcessingBudget.h
        src/ProcessingSensors.cpp
        src/ProcessingSensors.h

        src/Archive.h src/Archive.cpp src/ArchiveStorage.h src/ArchiveStorage.cpp
        src/ArchiveDrives.cpp src/ArchiveHistory.cpp src/ArchiveBackup.cpp
        src/VolumeIndex.h src/VolumeIndex.cpp
        src/PhotoAlbums.h src/PhotoAlbums.cpp
        src/IndexStorage.h src/IndexStorage.cpp
        src/FileManager.h src/FileManager.cpp src/FileWatch.h src/FileWatch.cpp
        src/JournalWatch.cpp
        src/ContentModels.h src/ContentModels.cpp src/ModelCatalog.cpp
        src/ContentIndex.h src/ContentIndex.cpp
        src/ContentQueue.cpp src/ContentQueue.h
        src/DocumentReview.h src/DocumentReview.cpp
        src/StorageSurvey.h src/StorageSurvey.cpp
        src/StorageCleanup.h src/StorageCleanup.cpp
        src/AttachmentExport.h src/AttachmentExport.cpp
        src/ContentDocuments.h src/ContentDocuments.cpp
        src/ContentOcr.h src/ContentOcr.cpp
        src/ContentSpeech.h src/ContentSpeech.cpp
        src/ContentVideo.h src/ContentVideo.cpp
        src/ContentWorker.h src/ContentWorker.cpp
        src/Manager.cpp
        src/Manager.h

        src/Heartbeat.h src/Heartbeat.cpp
        src/ActivityHistory.h src/ActivityHistory.cpp

        src/Database.cpp
        src/Database.h

        src/Backend.h

        src/WindowManager.cpp
        src/WindowManager.h

)

if(WIN32)
    target_sources(foradeck_core PRIVATE
            src/Windows/Application.cpp
            src/Windows/Database.cpp
            src/Windows/Heartbeat.cpp
            src/Windows/NtfsListing.cpp src/Windows/NtfsListing.h
            src/Windows/RegistryScan.cpp src/Windows/RegistryScan.h
    )
    # Expose the Windows 10 APIs required by the application, including AUMID activation.
    target_compile_definitions(foradeck_core PUBLIC
            NOMINMAX WIN32_LEAN_AND_MEAN
            WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000000
    )
    target_link_libraries(foradeck_core PUBLIC version shell32 advapi32 ole32 uuid PRIVATE cfgmgr32 runtimeobject pdh dxgi)
else()
    target_sources(foradeck_core PRIVATE
            src/Linux/Application.cpp
            src/Linux/Database.cpp
            src/Linux/LinuxProcessor.cpp src/Linux/LinuxProcessor.h
    )
endif()
target_include_directories(foradeck_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(foradeck_core PROPERTIES AUTOMOC ON)
include(cmake/smart_search.cmake)
if(TARGET foradeck_miniz)
    set_property(SOURCE src/AttachmentExport.cpp APPEND PROPERTY COMPILE_DEFINITIONS FORADECK_ENABLE_ZIP)
endif()
qt_add_resources(foradeck_core plugin_registry
        PREFIX "/"
        FILES assets/plugin_market.json
)
target_link_libraries(foradeck_core PUBLIC
        Qt6::Core Qt6::Gui Qt6::Concurrent
        sqlite3
        Threads::Threads
    PRIVATE Qt6::Network
)

target_compile_definitions(foradeck_core PRIVATE FORADECK_PLUGIN_ABI="${foradeck_plugin_abi}")

add_library(foradeck_desktop STATIC
        desktop/ai_service.h desktop/ai_service.cpp desktop/ai_actions.cpp
        desktop/ai_review.h desktop/ai_review.cpp
        desktop/ai_cloud.h desktop/ai_cloud.cpp desktop/ai_settings.cpp
        desktop/PluginCatalog.h desktop/PluginCatalog.cpp
        desktop/PluginManager.h desktop/PluginManager.cpp
        desktop/NativePluginImage.h desktop/NativePluginImage.cpp
        desktop/PluginPresentation.h desktop/PluginPresentation.cpp
        desktop/plugin_page.h desktop/plugin_page.cpp
        desktop/plugin_background.h desktop/plugin_background.cpp
        desktop/PluginRunner.h desktop/PluginRunner.cpp
        sdk/foradeck/plugin_v1.h
        desktop/CatalogReview.h desktop/CatalogReview.cpp
        desktop/ProfileView.h desktop/ProfileView.cpp
        desktop/PlatformIntegration.h
        desktop/localization.h desktop/localization.cpp
        desktop/LibraryModel.h desktop/LibraryModel.cpp
        desktop/system_monitor.h desktop/system_monitor.cpp
        desktop/installation_manager.h desktop/installation_manager.cpp
        desktop/storage_view.h desktop/storage_view.cpp
        desktop/storage_tree.h desktop/storage_tree.cpp
        desktop/storage_cleanup.h desktop/storage_cleanup.cpp
        desktop/usage_charts.h desktop/usage_charts.cpp
        desktop/SearchTools.h desktop/SearchTools.cpp
        desktop/file_filters.cpp
        desktop/SearchResults.h desktop/SearchResults.cpp
        desktop/search_preview.h desktop/search_preview.cpp
        desktop/SearchOverlay.h desktop/SearchOverlay.cpp
        desktop/DesktopService.h desktop/DesktopService.cpp
        desktop/index_activity.cpp desktop/index_activity.h
        desktop/file_search_setup.cpp desktop/file_search_setup.h desktop/collection_editor.cpp
        desktop/overview.h desktop/overview.cpp
        desktop/organizer_view.h desktop/organizer_view.cpp
        desktop/document_checklist.h desktop/document_checklist.cpp
        desktop/document_review.h desktop/document_review.cpp
        desktop/attachments.h desktop/attachments.cpp
        desktop/attachment_export_dialog.h desktop/attachment_export_dialog.cpp
        desktop/archive_view.h desktop/archive_view.cpp
        desktop/photo_albums.h desktop/photo_albums.cpp
        desktop/WorkspaceWindowBackend.h
        desktop/workspace_action.h desktop/workspace_action.cpp
        desktop/workspace_automation.h desktop/workspace_automation.cpp
        desktop/workspace_recorder.cpp
        desktop/WorkspaceCapture.h desktop/WorkspaceCapture.cpp
        desktop/WorkspaceCoordinator.h desktop/WorkspaceCoordinator.cpp
        desktop/WorkspacesView.h desktop/WorkspacesView.cpp
        desktop/browser_import.h desktop/browser_import.cpp
        desktop/appearance.h desktop/appearance.cpp
        desktop/SelectionButton.h desktop/SelectionButton.cpp
        desktop/LibrarySplitter.h desktop/LibrarySplitter.cpp
        desktop/UiRegistry.h desktop/UiHelpers.h
        desktop/NotificationBanner.h desktop/NotificationBanner.cpp
        desktop/editors.h desktop/editors.cpp
        desktop/LibraryViews.h desktop/LibraryViews.cpp
        desktop/SettingsView.h desktop/SettingsView.cpp
        desktop/local_models.cpp desktop/local_models.h
        desktop/GithubTokenStore.h desktop/GithubTokenStore.cpp
        desktop/UpdateChecker.h desktop/UpdateChecker.cpp
        desktop/MainWindow.h desktop/MainWindow.cpp
)
set_target_properties(foradeck_desktop PROPERTIES AUTOMOC ON)
qt_add_executable(foradeck WIN32 main.cpp)
set(plugin_manual_name AI-PLUGIN-GENERATION-MANUAL.md)
qt_add_resources(foradeck_desktop plugin_authoring
        PREFIX "/authoring"
        FILES docs/plugin-authoring.md sdk/foradeck/plugin_v1.h
)
qt_add_executable(foradeck-plugin-host WIN32 src/PluginScriptHost.cpp src/PluginProtocol.h)
set_target_properties(foradeck-plugin-host PROPERTIES AUTOMOC ON)
target_link_libraries(foradeck-plugin-host PRIVATE Qt6::Core Qt6::Qml)
add_dependencies(foradeck foradeck-plugin-host)
if(WIN32)
    # Restore a missing or outdated guide even when the executable does not need relinking.
    add_custom_target(foradeck_plugin_manual
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:foradeck>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/docs/plugin-authoring.md"
                    "$<TARGET_FILE_DIR:foradeck>/${plugin_manual_name}"
            VERBATIM)
    add_dependencies(foradeck foradeck_plugin_manual)

    target_link_libraries(foradeck-plugin-host PRIVATE advapi32)
    target_link_libraries(foradeck_desktop PRIVATE userenv)
endif()
if(FORADECK_ENABLE_BROWSER_EXTENSION)
    add_executable(foradeck-browser-host src/BrowserImportHost.cpp src/BrowserImportProtocol.h)
    target_link_libraries(foradeck-browser-host PRIVATE Qt6::Network)
    if(WIN32)
        target_link_libraries(foradeck-browser-host PRIVATE advapi32)
    endif()
    add_dependencies(foradeck foradeck-browser-host)

    set(browser_extension_files manifest.json open_import.js workspace_links.js import.html import.css import.js
            _locales/en/messages.json _locales/ru/messages.json)
    foreach(extension_file IN LISTS browser_extension_files)
        file(GENERATE OUTPUT "$<TARGET_FILE_DIR:foradeck>/browser-extension/${extension_file}"
                INPUT "${CMAKE_CURRENT_SOURCE_DIR}/browser-extension/${extension_file}")
    endforeach()
    set(FORADECK_FIREFOX_ADDON "" CACHE FILEPATH "Mozilla-signed Fora.Deck add-on to bundle")
    set(firefox_addon "${FORADECK_FIREFOX_ADDON}")
    set(bundled_firefox_addon "${CMAKE_CURRENT_SOURCE_DIR}/packaging/foradeck.xpi")
    if(NOT firefox_addon AND EXISTS "${bundled_firefox_addon}")
        set(firefox_addon "${bundled_firefox_addon}")
    endif()
    if(firefox_addon)
        if(NOT firefox_addon MATCHES "\\.[xX][pP][iI]$"
                OR NOT EXISTS "${firefox_addon}" OR IS_DIRECTORY "${firefox_addon}")
            message(FATAL_ERROR "FORADECK_FIREFOX_ADDON must point to the Mozilla-signed .xpi file")
        endif()
        add_custom_target(foradeck_firefox_addon
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${firefox_addon}"
                        "$<TARGET_FILE_DIR:foradeck>/browser-extension/foradeck.xpi"
                DEPENDS "${firefox_addon}"
                VERBATIM)
        add_dependencies(foradeck foradeck_firefox_addon)
    endif()
    if(WIN32)
        set(browser_extension_directory browser-extension)
    else()
        set(browser_extension_directory "${CMAKE_INSTALL_DATADIR}/foradeck/browser-extension")
    endif()
    if(IS_ABSOLUTE "${browser_extension_directory}")
        set(browser_extension_install_path "${browser_extension_directory}")
    else()
        file(RELATIVE_PATH browser_extension_install_path "${CMAKE_INSTALL_FULL_BINDIR}"
                "${CMAKE_INSTALL_PREFIX}/${browser_extension_directory}")
    endif()
    target_compile_definitions(foradeck_desktop
            PUBLIC FORADECK_ENABLE_BROWSER_EXTENSION
            PRIVATE FORADECK_EXTENSION_INSTALL_PATH="${browser_extension_install_path}")
endif()
qt_add_lrelease(foradeck TS_FILES translations/foradeck_ru.ts translations/qt_widgets_ru.ts
        QM_FILES_OUTPUT_VARIABLE foradeck_qm_files)
qt_add_resources(foradeck application_translations
        PREFIX "/i18n"
        BASE "${CMAKE_CURRENT_BINARY_DIR}"
        FILES ${foradeck_qm_files}
)
if(WIN32)
    target_sources(foradeck_desktop PRIVATE desktop/WindowsIntegration.cpp desktop/WindowsWorkspaceBackend.cpp
            desktop/native_dpi_scope.h)
    target_sources(foradeck PRIVATE assets/application_icon.rc)
    target_include_directories(foradeck PRIVATE "$<$<COMPILE_LANGUAGE:RC>:${CMAKE_CURRENT_SOURCE_DIR}>")
    set_source_files_properties(assets/application_icon.rc PROPERTIES
            OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/foradeck.ico"
    )
    if(MINGW)
        # windres via popen mishandles spaces in the preprocessor path.
        set_property(SOURCE assets/application_icon.rc APPEND PROPERTY COMPILE_OPTIONS --use-temp-file)
    endif()
else()
    target_sources(foradeck_desktop PRIVATE desktop/LinuxIntegration.cpp desktop/LinuxWorkspaceBackend.cpp)
    if(workspace_x11_FOUND)
        target_link_libraries(foradeck_desktop PRIVATE PkgConfig::workspace_x11)
        target_compile_definitions(foradeck_desktop PRIVATE FORADECK_HAVE_WORKSPACE_X11=1)
    endif()
    target_link_libraries(foradeck_core PUBLIC Qt6::DBus)
    if(X11_FOUND)
        target_link_libraries(foradeck_desktop PRIVATE X11::X11)
        target_compile_definitions(foradeck_desktop PRIVATE FORADECK_HAVE_X11=1)
    endif()
endif()
qt_add_resources(foradeck_desktop application_images
        PREFIX "/"
        FILES assets/foradeck.ico
        assets/fora_deck_mark.svg
        assets/forasource_mark.svg
        assets/checkbox-check.png
        assets/checkbox-mixed.png
        assets/combobox-chevron.png
        assets/fonts/inter-regular.ttf
        assets/fonts/inter-medium.ttf
        assets/fonts/inter-semibold.ttf
        assets/fonts/OFL.txt
)
if(FORADECK_BWRAP_EXECUTABLE)
    target_compile_definitions(foradeck_desktop PRIVATE FORADECK_BWRAP_EXECUTABLE="${FORADECK_BWRAP_EXECUTABLE}")
endif()
target_compile_definitions(foradeck PRIVATE FORADECK_VERSION="${FORADECK_RELEASE_VERSION}")

target_link_libraries(foradeck_desktop PUBLIC foradeck_core Qt6::Widgets Qt6::Network PRIVATE Qt6::Svg qt6keychain)
target_link_libraries(foradeck PRIVATE foradeck_desktop)

if(WIN32)
    target_link_libraries(foradeck_desktop PRIVATE ole32 oleaut32 uuid dwmapi shlwapi)
    configure_file(packaging/windows_version.rc.in windows_version.rc @ONLY)
    target_sources(foradeck PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/windows_version.rc")
    if(MINGW)
        set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/windows_version.rc" APPEND PROPERTY
                COMPILE_OPTIONS --use-temp-file)
    endif()

    # The selected toolchain's metadata is needed only for explicit packaging.
    include(cmake/windows_service.cmake)
    configure_file(packaging/build_config.json.in packaging-config.json @ONLY)
endif()

set(foradeck_targets foradeck foradeck_desktop foradeck_core foradeck-plugin-host)
if(WIN32)
    list(APPEND foradeck_targets fora_service)
endif()
if(FORADECK_ENABLE_BROWSER_EXTENSION)
    list(APPEND foradeck_targets foradeck-browser-host)
endif()
foreach(foradeck_target IN LISTS foradeck_targets)
    if(MSVC)
        target_compile_options(${foradeck_target} PRIVATE /utf-8 /W4)
    else()
        target_compile_options(${foradeck_target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

if(FORADECK_ENABLE_CLANG_TIDY)
    if(CMAKE_VERSION VERSION_LESS 3.27)
        message(FATAL_ERROR "FORADECK_ENABLE_CLANG_TIDY requires CMake 3.27+ to exclude generated sources.")
    endif()
    if(NOT CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
        message(FATAL_ERROR "FORADECK_ENABLE_CLANG_TIDY requires a Ninja or Makefiles generator.")
    endif()
    find_program(FORADECK_CLANG_TIDY NAMES clang-tidy REQUIRED)
    set(foradeck_tidy_command "${FORADECK_CLANG_TIDY}")
    if(MSVC)
        # clang-tidy's tooling driver drops the exception mode from MSVC commands.
        list(APPEND foradeck_tidy_command "--extra-arg-before=--driver-mode=cl" "--extra-arg=/EHsc")
    endif()
    # Qt marks RCC sources with SKIP_LINTING. Exclude generated MOC units for each target too.
    foreach(foradeck_target IN LISTS foradeck_targets)
        set_property(TARGET ${foradeck_target} PROPERTY CXX_CLANG_TIDY "${foradeck_tidy_command}")
        get_target_property(foradeck_sources ${foradeck_target} SOURCES)
        foreach(foradeck_source IN LISTS foradeck_sources)
            if(IS_ABSOLUTE "${foradeck_source}")
                set_property(SOURCE "${foradeck_source}" PROPERTY SKIP_LINTING ON)
            endif()
        endforeach()
        get_target_property(foradeck_automoc ${foradeck_target} AUTOMOC)
        if(foradeck_automoc)
            set(foradeck_moc_base "${CMAKE_CURRENT_BINARY_DIR}/${foradeck_target}_autogen/mocs_compilation")
            set_source_files_properties("${foradeck_moc_base}.cpp" PROPERTIES SKIP_LINTING ON)
            foreach(foradeck_configuration IN LISTS CMAKE_CONFIGURATION_TYPES)
                set_source_files_properties("${foradeck_moc_base}_${foradeck_configuration}.cpp"
                        PROPERTIES SKIP_LINTING ON)
            endforeach()
        endif()
    endforeach()
endif()

install(TARGETS foradeck foradeck-plugin-host RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(FORADECK_ENABLE_BROWSER_EXTENSION)
    install(TARGETS foradeck-browser-host RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY browser-extension/ DESTINATION ${browser_extension_directory})
    if(firefox_addon)
        install(FILES "${firefox_addon}" DESTINATION "${browser_extension_directory}"
                RENAME foradeck.xpi)
    endif()
endif()
if(WIN32)
    install(FILES assets/fonts/OFL.txt DESTINATION licenses/inter)
else()
    install(FILES assets/fonts/OFL.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/Fora.Deck/inter)
endif()
if(WIN32)
    # The worker embeds ECMAScript without importing QML modules or loading QML tooling.
    install(IMPORTED_RUNTIME_ARTIFACTS Qt6::Concurrent Qt6::Qml RUNTIME DESTINATION .)
    # Deploy Qt only during install; the packager adds the CRT from the selected toolchain.
    qt_generate_deploy_app_script(TARGET foradeck OUTPUT_SCRIPT foradeck_deploy_script
            NO_TRANSLATIONS NO_COMPILER_RUNTIME)
    install(SCRIPT "${foradeck_deploy_script}")
    install(FILES LICENSE DESTINATION .)
    install(FILES docs/plugin-authoring.md DESTINATION . RENAME ${plugin_manual_name})
else()
    install(FILES docs/plugin-authoring.md DESTINATION ${CMAKE_INSTALL_DATADIR}/foradeck
            RENAME ${plugin_manual_name})
    install(FILES packaging/io.github.ForaSource.ForaDeck.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES assets/github_avatar_256.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
            RENAME io.github.ForaSource.ForaDeck.png)
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/Fora.Deck)
    include(packaging/linux_package.cmake)
endif()

# ------------------------------------------------------------
# Release: O2
# ------------------------------------------------------------

# MSVC also covers cl-compatible compilers such as
# clang-cl. Use /O2 for these compilers.
#
# Use -O2 for GCC and Clang with a GNU-compatible interface.
# Target options follow the default configuration flags.

foreach(foradeck_target IN ITEMS foradeck foradeck_core sqlite3)
    if(MSVC)
        target_compile_options(${foradeck_target} PRIVATE
                "$<$<CONFIG:Release>:/O2>"
        )
    else()
        target_compile_options(${foradeck_target} PRIVATE
                "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:C,GNU,Clang,AppleClang>>:-O2>"
                "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-O2>"
        )
    endif()
endforeach()

# ------------------------------------------------------------
# IPO / LTO for Release
# ------------------------------------------------------------

if(FORADECK_ENABLE_IPO)
    include(CheckIPOSupported)

    check_ipo_supported(
            RESULT FORADECK_IPO_SUPPORTED
            OUTPUT FORADECK_IPO_ERROR
            LANGUAGES C CXX
    )

    if(FORADECK_IPO_SUPPORTED)
        # Targets created later must also link the LTO-enabled static libraries.
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
        set_property(TARGET foradeck foradeck_core sqlite3 PROPERTY
                INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE
        )
    else()
        message(STATUS
                "IPO/LTO is unavailable and will be disabled: "
                "${FORADECK_IPO_ERROR}"
        )
    endif()
endif()

# ------------------------------------------------------------
# Optimize for the build computer's CPU
# ------------------------------------------------------------

# Leave OFF for publicly distributed binaries.
# The generated code may not run on a different processor.

if(FORADECK_NATIVE_CPU)
    if(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR
                "FORADECK_NATIVE_CPU cannot be used when cross-compiling."
        )
    endif()

    if(MSVC)
        message(FATAL_ERROR
                "FORADECK_NATIVE_CPU is not implemented for MSVC or clang-cl. "
                "Configure with -DFORADECK_NATIVE_CPU=OFF."
        )
    endif()

    if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"
            OR NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
        message(FATAL_ERROR
                "FORADECK_NATIVE_CPU requires GCC or Clang "
                "with a GNU-compatible command-line interface."
        )
    endif()

    include(CheckCCompilerFlag)
    include(CheckCXXCompilerFlag)

    check_c_compiler_flag(
            "-march=native"
            FORADECK_C_NATIVE_SUPPORTED
    )

    check_cxx_compiler_flag(
            "-march=native"
            FORADECK_CXX_NATIVE_SUPPORTED
    )

    if(NOT FORADECK_C_NATIVE_SUPPORTED
            OR NOT FORADECK_CXX_NATIVE_SUPPORTED)
        message(FATAL_ERROR
                "FORADECK_NATIVE_CPU was requested, but -march=native "
                "is not supported by both configured compilers."
        )
    endif()

    target_compile_options(sqlite3 PRIVATE
            "$<$<CONFIG:Release>:-march=native>"
    )

    target_compile_options(foradeck PRIVATE
            "$<$<CONFIG:Release>:-march=native>"
    )
    target_compile_options(foradeck_core PRIVATE "$<$<CONFIG:Release>:-march=native>")
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
