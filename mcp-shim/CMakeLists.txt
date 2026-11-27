# unrecorded-mcp.exe: the stdio MCP shim (plan 13.3, ADR-0114). No Qt, no engine library,
# static CRT. Lives next to ytm-desktop.exe (the app accepts only that image as a pipe client).

if (NOT WIN32)
    return()
endif ()

# Development builds are unsigned, so the shim's signer check (server signed by the shim's own
# signer) would always fail. This flag accepts exactly "both unsigned" and is refused for
# release builds at configure time and again by an #error in the source.
if (YTM_RELEASE_BUILD)
    set(_ytmMcpDevDefault OFF)
else ()
    set(_ytmMcpDevDefault ON)
endif ()
option(YTM_MCP_ALLOW_UNSIGNED_DEV "Dev builds: the MCP shim accepts an unsigned app when it is unsigned itself" ${_ytmMcpDevDefault})
if (YTM_RELEASE_BUILD AND YTM_MCP_ALLOW_UNSIGNED_DEV)
    message(FATAL_ERROR "YTM_MCP_ALLOW_UNSIGNED_DEV must be OFF for release builds")
endif ()

find_package(nlohmann_json CONFIG REQUIRED)

add_executable(unrecorded-mcp
        ShimMain.cpp
        ${PROJECT_SOURCE_DIR}/engine/Private/Platform/Win/ProcessIdentity.cpp)
target_link_libraries(unrecorded-mcp PRIVATE ytm_compile_options nlohmann_json::nlohmann_json wintrust crypt32 advapi32 delayimp)
set_target_properties(unrecorded-mcp PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/app)
target_compile_definitions(unrecorded-mcp PRIVATE
        $<$<BOOL:${YTM_MCP_ALLOW_UNSIGNED_DEV}>:UNRECORDED_MCP_ALLOW_UNSIGNED_DEV>
        $<$<BOOL:${YTM_RELEASE_BUILD}>:YTM_RELEASE_BUILD_FLAG>)
target_compile_options(unrecorded-mcp PRIVATE /guard:cf /sdl)
# 0x800 = LOAD_LIBRARY_SEARCH_SYSTEM32 for every import; wintrust/crypt32 are delay-loaded so they
# resolve only after main() restricted the DLL search to System32.
target_link_options(unrecorded-mcp PRIVATE /DEPENDENTLOADFLAG:0x800 /DELAYLOAD:wintrust.dll /DELAYLOAD:crypt32.dll
        /guard:cf /CETCOMPAT /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT)
