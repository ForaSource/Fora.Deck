# CPack executes this section only when explicitly creating a package.
if(FORADECK_CPACK_PROJECT_CONFIG)
    if(CPACK_GENERATOR STREQUAL "DEB")
        if(NOT CPACK_FORADECK_NATIVE_AMD64)
            message(FATAL_ERROR "DEB packaging requires a native Linux x86_64 build.")
        endif()
        if(NOT EXISTS "/etc/os-release")
            message(FATAL_ERROR "DEB packaging requires Debian 13. The packaging system has no /etc/os-release.")
        endif()
        file(STRINGS "/etc/os-release" foradeck_os_release REGEX "^(ID|VERSION_ID)=")
        string(REPLACE "\"" "" foradeck_os_release "${foradeck_os_release}")
        list(FIND foradeck_os_release "ID=debian" foradeck_debian)
        list(FIND foradeck_os_release "VERSION_ID=13" foradeck_debian_13)
        if(foradeck_debian LESS 0 OR foradeck_debian_13 LESS 0)
            message(FATAL_ERROR "DEB packaging requires Debian 13. Found ${foradeck_os_release}.")
        endif()
        execute_process(COMMAND dpkg --print-architecture
                RESULT_VARIABLE foradeck_arch_result OUTPUT_VARIABLE foradeck_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
        execute_process(COMMAND getconf GNU_LIBC_VERSION
                RESULT_VARIABLE foradeck_libc_result OUTPUT_VARIABLE foradeck_libc OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT foradeck_arch_result EQUAL 0 OR NOT foradeck_arch STREQUAL "amd64"
                OR NOT foradeck_libc_result EQUAL 0 OR NOT foradeck_libc STREQUAL "glibc 2.41")
            message(FATAL_ERROR
                    "DEB packaging requires Debian 13 amd64 with glibc 2.41. "
                    "Found architecture '${foradeck_arch}' and libc '${foradeck_libc}'.")
        endif()
        set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
        # System Qt from testing/unstable also belongs to dpkg but is incompatible with the release baseline.
        if(NOT CPACK_FORADECK_QT_VERSION VERSION_EQUAL "6.8.2")
            message(FATAL_ERROR
                    "DEB packaging for Debian 13 requires its system Qt 6.8.2; "
                    "this build uses Qt ${CPACK_FORADECK_QT_VERSION}. "
                    "Reconfigure and rebuild in a clean build directory on Debian 13 "
                    "with its system Qt 6.8.2, or package this build as AppImage. "
                    "Do not lower the generated package dependencies manually.")
        endif()
        if(NOT CPACK_FORADECK_QT_LIBRARY_TYPE STREQUAL "SHARED_LIBRARY")
            message(FATAL_ERROR "DEB packaging requires shared system Qt libraries.")
        endif()
        find_program(foradeck_dpkg_query NAMES dpkg-query REQUIRED)
        foreach(foradeck_qt_library IN LISTS CPACK_FORADECK_QT_LIBRARIES)
            file(REAL_PATH "${foradeck_qt_library}" foradeck_qt_real_library)
            execute_process(COMMAND "${foradeck_dpkg_query}" --search "${foradeck_qt_real_library}"
                    RESULT_VARIABLE foradeck_qt_owner_result
                    OUTPUT_QUIET ERROR_QUIET)
            if(NOT foradeck_qt_owner_result EQUAL 0)
                message(FATAL_ERROR
                        "DEB packaging requires distribution Qt libraries managed by dpkg. "
                        "${foradeck_qt_real_library} is not owned by an installed package. "
                        "Configure a separate build with the target distribution's system Qt; "
                        "use AppImage to distribute an SDK Qt build.")
            endif()
        endforeach()
    endif()
    return()
endif()

get_target_property(foradeck_qmake Qt6::qmake LOCATION)
get_target_property(foradeck_qt_core_library Qt6::Core LOCATION)
configure_file("${CMAKE_CURRENT_LIST_DIR}/linux_build_config.json.in"
        "${CMAKE_CURRENT_BINARY_DIR}/linux-packaging-config.json" @ONLY)

install(FILES "${CMAKE_CURRENT_LIST_DIR}/debian/copyright"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/foradeck")

set(CPACK_PACKAGE_NAME "foradeck")
set(CPACK_PACKAGE_VENDOR "ForaSource")
if(CPACK_PACKAGE_CONTACT STREQUAL "lappland-open (https://github.com/lappland-open)")
    unset(CPACK_PACKAGE_CONTACT CACHE)
endif()
set(CPACK_PACKAGE_CONTACT "ForaSource (https://github.com/ForaSource)" CACHE STRING
        "Package maintainer contact (name and email for distribution releases)")
set(CPACK_PACKAGE_VERSION "${FORADECK_RELEASE_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Application launcher and organizer")
set(CPACK_PACKAGE_DESCRIPTION
        "Fora.Deck organizes desktop applications, tags, launch scenarios and workspaces in a Qt interface.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/ForaSource/Fora.Deck")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_DEBIAN_PACKAGE_NAME "foradeck")
set(CPACK_DEBIAN_PACKAGE_CONFLICTS "xlibrary")
set(CPACK_DEBIAN_PACKAGE_REPLACES "xlibrary")
set(CPACK_DEBIAN_PACKAGE_VERSION "${FORADECK_DEBIAN_VERSION}")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
# Qt platform plugins are loaded dynamically and are invisible to dpkg-shlibdeps.
set(CPACK_DEBIAN_PACKAGE_DEPENDS "qt6-qpa-plugins, qt6-wayland, qt6-svg-plugins, xdg-utils, libsecret-1-0, bubblewrap")

foreach(foradeck_qt_module IN ITEMS Core Gui Widgets Concurrent Network DBus Qml Svg)
    get_target_property(foradeck_qt_library Qt6::${foradeck_qt_module} LOCATION)
    list(APPEND CPACK_FORADECK_QT_LIBRARIES "${foradeck_qt_library}")
endforeach()
get_target_property(CPACK_FORADECK_QT_LIBRARY_TYPE Qt6::Core TYPE)
set(CPACK_FORADECK_QT_VERSION "${Qt6_VERSION}")
set(CPACK_FORADECK_NATIVE_AMD64 OFF)
if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
    set(CPACK_FORADECK_NATIVE_AMD64 ON)
endif()
set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_CURRENT_BINARY_DIR}/linux-cpack-project.cmake")
file(WRITE "${CPACK_PROJECT_CONFIG_FILE}"
        "set(FORADECK_CPACK_PROJECT_CONFIG ON)\ninclude([==[${CMAKE_CURRENT_LIST_FILE}]==])\n")

include(CPack)
