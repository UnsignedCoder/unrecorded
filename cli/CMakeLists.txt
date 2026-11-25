# ytm-cli — headless driver for the engine (dev tooling, live tests, Jam test clients).
add_executable(ytm-cli Main.cpp)
target_link_libraries(ytm-cli PRIVATE ytm_engine)
