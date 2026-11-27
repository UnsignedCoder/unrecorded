# drift-meter (roadmap 10.8.2): measures real audio drift between two app instances in a Jam.
# The analysis library is portable C++ (no Windows headers) so it builds and is unit-tested
# everywhere; the capture executable uses WASAPI process loopback and is Windows-only.
add_library(ytm_drift_analysis STATIC
        Analysis/Fft.cpp
        Analysis/SignalPrep.cpp
        Analysis/WavFile.cpp
        Analysis/DriftAnalyzer.cpp
        Analysis/DriftReportFormatter.cpp
)
target_link_libraries(ytm_drift_analysis PUBLIC ytm_compile_options)

if (WIN32)
    add_executable(drift-meter
            Main.cpp
            Capture/ProcessLoopbackCapture.cpp
    )
    # System libraries only: ActivateAudioInterfaceAsync lives in mmdevapi.lib.
    target_link_libraries(drift-meter PRIVATE ytm_drift_analysis mmdevapi ole32)
endif ()
