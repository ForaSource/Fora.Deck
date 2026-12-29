# Only the machine-wide Windows Installer package may install this executable.
# It must not be copied to the user-writable Qt deployment directory.
configure_file(packaging/service_version.rc.in service_version.rc @ONLY)
add_executable(fora_service EXCLUDE_FROM_ALL
        src/Windows/ForaService.cpp src/Windows/ServicePipe.h src/ServiceProtocol.h
        src/NtfsRecords.h src/Windows/NtfsProvider.h src/Windows/NtfsProvider.cpp
        src/Windows/NtfsListing.h src/Windows/NtfsListing.cpp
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

set(local_service_default OFF)
if(CMAKE_HOST_WIN32 AND NOT CMAKE_CROSSCOMPILING AND CMAKE_SIZEOF_VOID_P EQUAL 8
        AND NOT CMAKE_GENERATOR_PLATFORM MATCHES "[Aa][Rr][Mm]" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM|arm|aarch)")
    set(local_service_default ON)
endif()
option(FORADECK_LOCAL_SERVICE "Sign a build-local Windows service package for development" ${local_service_default})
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
elseif(FORADECK_LOCAL_SERVICE)
    if(NOT local_service_default)
        message(FATAL_ERROR "Local service packaging requires a native Windows x64 build")
    endif()
    # Windows PowerShell ships with Windows 10/11. Neither a persistent signing key nor an
    # administrator prompt is required to build the package.
    set(service_shell "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0/powershell.exe")
    file(TO_CMAKE_PATH "${service_shell}" service_shell)
    set(FORADECK_WIX_EXECUTABLE "" CACHE FILEPATH "Optional preinstalled WiX 5 CLI for local service builds")
    if(FORADECK_WIX_EXECUTABLE)
        set(service_wix "${FORADECK_WIX_EXECUTABLE}")
    else()
        FetchContent_Declare(foradeck_wix
                URL https://api.nuget.org/v3-flatcontainer/wix/5.0.2/wix.5.0.2.nupkg
                DOWNLOAD_NAME wix-5.0.2.zip
                URL_HASH SHA256=f30ef0c74e2a986126539c5780be93ac24e8136eaf723b1937b26272703ae173
                TLS_VERIFY ON)
        FetchContent_MakeAvailable(foradeck_wix)
        set(service_wix "${foradeck_wix_SOURCE_DIR}/tools/net6.0/any/wix.exe")
    endif()
    if(NOT IS_ABSOLUTE "${service_wix}" OR NOT EXISTS "${service_wix}")
        message(FATAL_ERROR "Provide an absolute FORADECK_WIX_EXECUTABLE or allow the pinned WiX download")
    endif()

    # Each configuration owns one signed pair. Never modify the linker's output or include
    # the development package in cmake --install, the portable ZIP or Setup.
    set(local_dir "${CMAKE_CURRENT_BINARY_DIR}/service/local/$<CONFIG>")
    set(service_payload "${local_dir}/Fora.Service.msi")
    set(local_header "${local_dir}/service_package.h")
    add_custom_command(
            OUTPUT "${local_header}" "${service_payload}" "${local_dir}/Fora.Service.exe"
            COMMAND "${service_shell}" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned
                -File "${CMAKE_CURRENT_SOURCE_DIR}/packaging/build_service.ps1"
                -LocalImage "$<TARGET_FILE:fora_service>" -LocalOutput "${local_dir}"
                -Version "${FORADECK_NUMERIC_VERSION}" -Wix "${service_wix}"
            DEPENDS fora_service packaging/build_service.ps1 packaging/check_service_layout.ps1
                    packaging/fora_service.wxs "${service_wix}"
            COMMENT "Signing and packaging the local Fora.Service build" VERBATIM)
    add_custom_target(fora_service_package DEPENDS "${local_header}" "${service_payload}")
    add_dependencies(foradeck_core fora_service_package)
    set_property(SOURCE src/Windows/MetadataService.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${local_dir}")
    set_property(SOURCE src/Windows/MetadataService.cpp APPEND PROPERTY COMPILE_DEFINITIONS FORADECK_LOCAL_SERVICE)
    target_link_libraries(foradeck_core PRIVATE crypt32)
endif()

if(service_payload)
    # Stage only the installer. The SCM executable stays inside its build directory.
    add_custom_target(foradeck_service_payload
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:foradeck>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${service_payload}"
                    "$<TARGET_FILE_DIR:foradeck>/Fora.Service.msi"
            DEPENDS "${service_payload}" VERBATIM)
    if(TARGET fora_service_package)
        add_dependencies(foradeck_service_payload fora_service_package)
    endif()
    add_dependencies(foradeck foradeck_service_payload)
endif()

target_sources(foradeck_core PRIVATE src/Windows/MetadataService.cpp src/MetadataService.h)
target_compile_definitions(foradeck_core PRIVATE FORADECK_SERVICE_MSI_SHA256="${FORADECK_SERVICE_MSI_SHA256}"
        FORADECK_SERVICE_VERSION="${FORADECK_NUMERIC_VERSION}")
target_link_libraries(foradeck_core PRIVATE wintrust msi)
target_sources(foradeck_desktop PRIVATE desktop/service_settings.cpp desktop/service_settings.h)
