# Exact build family for the C++ SDK. An ABI label is a compatibility check, not a trust check.
set(foradeck_plugin_abi
    "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}-${CMAKE_SIZEOF_VOID_P}-${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-qt${Qt6Core_VERSION}-$<IF:$<CONFIG:Debug>,debug,release>")
