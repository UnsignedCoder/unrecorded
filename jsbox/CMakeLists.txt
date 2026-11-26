# ytm-jsbox: the out-of-process JavaScript sandbox (ADR-0010). Deliberately tiny and isolated:
# no engine code, no network code. Just QuickJS + a JSON line protocol.
find_package(qjs CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

add_executable(ytm-jsbox Main.cpp)
target_link_libraries(ytm-jsbox PRIVATE ytm_compile_options qjs nlohmann_json::nlohmann_json)
# Dynamic CRT like the rest of the triplet (qjs.lib is /MD). Isolation comes from the
# low-integrity token + job object the engine launches it with, not from the CRT choice.
