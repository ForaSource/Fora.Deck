# The desktop downloads weights separately. Native decoders come from the verified build.
set(foradeck_search_enabled false)
set(foradeck_search_libraries "")
if(NOT FORADECK_ENABLE_SMART_SEARCH OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$" OR CMAKE_GENERATOR_PLATFORM MATCHES "ARM")
    return()
endif()
set(foradeck_search_enabled true)

set(ort_version 1.32.0)
if(WIN32)
    set(ort_archive "onnxruntime-win-x64-${ort_version}.zip")
    set(ort_sha256 aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127)
    set(ort_library onnxruntime.dll)
    set(pdfium_archive pdfium-win-x64.tgz)
    set(pdfium_sha256 87e9e231c61305fb571cd18e2fa19f9d95a2f3604bd2214a82153da9bfaebdfa)
    set(pdfium_binary bin/pdfium.dll)
    set(ort_destination "${CMAKE_INSTALL_BINDIR}")
    set(search_package_prefix "")
    set(ort_licenses licenses/onnxruntime)
else()
    set(ort_archive "onnxruntime-linux-x64-${ort_version}.tgz")
    set(ort_sha256 bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503)
    set(ort_library libonnxruntime.so.${ort_version})
    set(pdfium_archive pdfium-linux-x64.tgz)
    set(pdfium_sha256 c6574db9540041abed514ec5ab51a764a281b9c36bee764b81397ac39ead63a8)
    set(pdfium_binary lib/libpdfium.so)
    set(ort_destination "${CMAKE_INSTALL_LIBDIR}/foradeck")
    set(search_package_prefix "usr/${ort_destination}/")
    set(ort_licenses "${CMAKE_INSTALL_DATADIR}/licenses/Fora.Deck/onnxruntime")
endif()

FetchContent_Declare(onnxruntime
    URL "https://github.com/microsoft/onnxruntime/releases/download/v${ort_version}/${ort_archive}"
    URL_HASH SHA256=${ort_sha256}
)
FetchContent_Declare(pdfium
    URL "https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F8230/${pdfium_archive}"
    URL_HASH SHA256=${pdfium_sha256}
)
FetchContent_Declare(miniz
    URL "https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip"
    URL_HASH SHA256=f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a
)
FetchContent_MakeAvailable(onnxruntime pdfium miniz)
add_library(foradeck_miniz STATIC "${miniz_SOURCE_DIR}/miniz.c")
target_include_directories(foradeck_miniz SYSTEM PUBLIC "${miniz_SOURCE_DIR}")
target_compile_definitions(foradeck_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_STDIO)
target_link_libraries(foradeck_core PRIVATE foradeck_miniz)
get_filename_component(pdfium_library "${pdfium_binary}" NAME)
target_include_directories(foradeck_core SYSTEM PRIVATE "${onnxruntime_SOURCE_DIR}/include" "${pdfium_SOURCE_DIR}/include")
target_compile_definitions(foradeck_core PRIVATE FORADECK_ORT_LIBRARY="${ort_library}"
                                                FORADECK_PDFIUM_LIBRARY="${pdfium_library}")
if(NOT WIN32)
    file(RELATIVE_PATH ort_relative "/${CMAKE_INSTALL_BINDIR}" "/${ort_destination}")
    target_compile_definitions(foradeck_core PRIVATE FORADECK_ORT_DIRECTORY="${ort_relative}")
endif()
# Check packaged libraries against the verified inputs, including files loaded only on demand.
file(SHA256 "${onnxruntime_SOURCE_DIR}/lib/${ort_library}" ort_file_sha256)
file(SHA256 "${pdfium_SOURCE_DIR}/${pdfium_binary}" pdfium_file_sha256)
set(foradeck_search_libraries
    "{\"file\":\"${search_package_prefix}${ort_library}\",\"component\":\"onnxruntime\",\"sha256\":\"${ort_file_sha256}\"},
    {\"file\":\"${search_package_prefix}${pdfium_library}\",\"component\":\"pdfium\",\"sha256\":\"${pdfium_file_sha256}\"}")
set(search_libraries "${onnxruntime_SOURCE_DIR}/lib/${ort_library}" "${pdfium_SOURCE_DIR}/${pdfium_binary}")
add_custom_command(TARGET foradeck_core POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${search_libraries} "$<TARGET_FILE_DIR:foradeck_core>"
    VERBATIM)
install(FILES ${search_libraries} DESTINATION "${ort_destination}")
get_filename_component(search_licenses "${ort_licenses}" DIRECTORY)
install(FILES "${pdfium_SOURCE_DIR}/LICENSE" DESTINATION "${search_licenses}/pdfium")
install(DIRECTORY "${pdfium_SOURCE_DIR}/licenses" DESTINATION "${search_licenses}/pdfium")
install(FILES "${miniz_SOURCE_DIR}/LICENSE" DESTINATION "${search_licenses}/miniz")
install(FILES "${onnxruntime_SOURCE_DIR}/LICENSE" "${onnxruntime_SOURCE_DIR}/ThirdPartyNotices.txt"
        DESTINATION "${ort_licenses}")
