# Only the machine-wide Windows Installer package may install this executable.
# It must not be copied to the user-writable Qt deployment directory.
configure_file(packaging/service_version.rc.in service_version.rc @ONLY)
add_executable(fora_service
        src/Windows/ForaService.cpp src/Windows/ServicePipe.h src/ServiceProtocol.h
        src/NtfsRecords.h src/Windows/NtfsProvider.h src/Windows/NtfsProvider.cpp
        src/Windows/VolumeJournal.h src/Windows/VolumeJournal.cpp
        "${CMAKE_CURRENT_BINARY_DIR}/service_version.rc")
set_target_properties(fora_service PROPERTIES OUTPUT_NAME "Fora.Service"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/service"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(fora_service PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(fora_service PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000000)
target_link_libraries(fora_service PRIVATE advapi32)
if(MINGW)
    target_link_options(fora_service PRIVATE -static)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/service_version.rc" APPEND PROPERTY
            COMPILE_OPTIONS --use-temp-file)
endif()

set(FORADECK_SERVICE_MSI "" CACHE FILEPATH "Trusted, signed x64 Fora.Service MSI to bundle")
set(FORADECK_SERVICE_MSI_SHA256 "" CACHE STRING "Independently verified SHA256 of the signed MSI")
if(FORADECK_SERVICE_MSI OR FORADECK_SERVICE_MSI_SHA256)
    if(NOT IS_ABSOLUTE "${FORADECK_SERVICE_MSI}" OR NOT EXISTS "${FORADECK_SERVICE_MSI}"
            OR NOT FORADECK_SERVICE_MSI MATCHES "\\.[mM][sS][iI]$")
        message(FATAL_ERROR "FORADECK_SERVICE_MSI must name a signed MSI at an absolute path")
    endif()
    file(SHA256 "${FORADECK_SERVICE_MSI}" package_hash)
    string(TOLOWER "${FORADECK_SERVICE_MSI_SHA256}" expected_hash)
    if(NOT expected_hash STREQUAL package_hash)
        message(FATAL_ERROR "Missing or mismatched FORADECK_SERVICE_MSI_SHA256")
    endif()
    # Pin a verified copy. Replacing the input between configuration and a direct cmake --install
    # must not substitute a different installer in the deployed client.
    set(service_payload "${CMAKE_CURRENT_BINARY_DIR}/verified-payload/Fora.Service.msi")
    configure_file("${FORADECK_SERVICE_MSI}" "${service_payload}" COPYONLY)
    find_program(FORADECK_PWSH NAMES pwsh REQUIRED)
    execute_process(COMMAND "${FORADECK_PWSH}" -NoLogo -NoProfile -NonInteractive
            -File "${CMAKE_CURRENT_SOURCE_DIR}/.github/scripts/check_service_package.ps1"
            -Package "${service_payload}" -ExpectedVersion "${FORADECK_NUMERIC_VERSION}"
            -ExpectedHash "${package_hash}" COMMAND_ERROR_IS_FATAL ANY)
    install(FILES "${service_payload}" DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

target_sources(foradeck_core PRIVATE src/Windows/MetadataService.cpp src/MetadataService.h)
target_compile_definitions(foradeck_core PRIVATE FORADECK_SERVICE_MSI_SHA256="${FORADECK_SERVICE_MSI_SHA256}"
        FORADECK_SERVICE_VERSION="${FORADECK_NUMERIC_VERSION}")
target_link_libraries(foradeck_core PRIVATE wintrust msi)
target_sources(foradeck_desktop PRIVATE desktop/service_settings.cpp desktop/service_settings.h)
