cmake_minimum_required(VERSION 3.24)

project(LiteClip
    VERSION 1.0.2
    DESCRIPTION "Lightweight native Windows retrospective clipping utility"
    LANGUAGES CXX RC)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "LiteClip targets x64 only.")
endif()
if(NOT MSVC)
    message(FATAL_ERROR "LiteClip is built with the Microsoft Visual C++ compiler.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: the portable exe runs without the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(LITECLIP_BUILD_TESTS "Build unit, integration and end-to-end tests" ON)
option(LITECLIP_ENGINE_ONLY "Build only the engine library (bring-up)" OFF)
option(LITECLIP_UNIT_TESTS_ONLY "Build the unit tests but not the GPU/desktop test executables" OFF)
option(LITECLIP_BUILD_E2E "Build the end-to-end test driver and the synthetic test game" ON)

add_compile_definitions(
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000F
    # C++/WinRT error checks would otherwise embed the build machine's source paths in the exe.
    WINRT_NO_SOURCE_LOCATION)

set(LITECLIP_WARNINGS /W4 /permissive- /Zc:__cplusplus /utf-8 /EHsc /bigobj
    /wd4324  # structure padded due to alignment specifier (C++/WinRT)
    /sdl /guard:cf)

# ---------------------------------------------------------------------------
# Engine library: everything except the UI shell, shared with the tests.
# ---------------------------------------------------------------------------
add_library(liteclip_engine STATIC
    src/core/Log.cpp
    src/core/Json.cpp
    src/core/Util.cpp
    src/core/Config.cpp
    src/core/ConfigStore.cpp
    src/core/CaptureState.cpp
    src/core/Hotkey.cpp
    src/core/FileNaming.cpp
    src/core/Budget.cpp
    src/core/Paths.cpp
    src/buffer/ByteStore.cpp
    src/buffer/ReplayBuffer.cpp
    src/media/H264Nal.cpp
    src/media/Mp4Muxer.cpp
    src/media/Mp4Inspect.cpp
    src/media/AudioMixer.cpp
    src/media/MediaTime.cpp
    src/capture/D3DContext.cpp
    src/capture/VideoScaler.cpp
    src/capture/WgcCapture.cpp
    src/capture/Displays.cpp
    src/encode/VideoEncoder.cpp
    src/encode/AudioEncoder.cpp
    src/audio/AudioDevices.cpp
    src/audio/AudioCapture.cpp
    src/audio/AudioApps.cpp
    src/audio/SoundEffect.cpp
    src/export/ClipExporter.cpp
    src/detect/GameClassifier.cpp
    src/detect/ProcessInfo.cpp
    src/resource/ResourceMonitor.cpp
    src/session/SessionClock.cpp
    src/session/CaptureSession.cpp
    src/edit/EditModel.cpp
    src/edit/ClipInfo.cpp
    src/edit/ClipDecoders.cpp
    src/edit/FrameBlitter.cpp
    src/edit/ClipPlayer.cpp
    src/edit/ClipRender.cpp
    src/edit/ClipLibrary.cpp
    src/edit/Waveform.cpp
)
target_include_directories(liteclip_engine PUBLIC src)
target_compile_options(liteclip_engine PRIVATE ${LITECLIP_WARNINGS})
target_compile_options(liteclip_engine PUBLIC /await:strict)
target_link_libraries(liteclip_engine PUBLIC
    d3d11 dxgi dxguid
    mfplat mfuuid mf mfreadwrite
    ole32 oleaut32 uuid shlwapi shell32 user32 gdi32 advapi32
    version dwmapi mmdevapi avrt windowsapp propsys winmm)

if(LITECLIP_ENGINE_ONLY)
    return()
endif()

# ---------------------------------------------------------------------------
# The application.
# ---------------------------------------------------------------------------
add_executable(LiteClip WIN32
    src/app/main.cpp
    src/app/Controller.cpp
    src/app/GameMonitor.cpp
    src/app/HotkeyManager.cpp
    src/ui/MainWindow.cpp
    src/ui/Theme.cpp
    src/ui/Tray.cpp
    src/ui/Dialogs.cpp
    src/ui/Icons.cpp
    src/ui/ClipsWindow.cpp
    src/ui/ClipGrid.cpp
    src/ui/Timeline.cpp
    src/ui/Toast.cpp
    res/LiteClip.rc
)
target_include_directories(LiteClip PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_options(LiteClip PRIVATE ${LITECLIP_WARNINGS})
target_link_libraries(LiteClip PRIVATE liteclip_engine comctl32 uxtheme wtsapi32 shcore)
target_link_options(LiteClip PRIVATE /MANIFEST:NO /guard:cf /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA)

if(LITECLIP_BUILD_TESTS)
    enable_testing()

    add_executable(liteclip_unit
        tests/unit/TestMain.cpp
        tests/unit/test_json.cpp
        tests/unit/test_config.cpp
        tests/unit/test_state.cpp
        tests/unit/test_hotkey.cpp
        tests/unit/test_naming.cpp
        tests/unit/test_budget.cpp
        tests/unit/test_buffer.cpp
        tests/unit/test_nal.cpp
        tests/unit/test_mp4.cpp
        tests/unit/test_classifier.cpp
        tests/unit/test_time.cpp
        tests/unit/test_mixer.cpp
        tests/unit/test_edit.cpp
    tests/unit/test_library.cpp
    tests/unit/test_audioapps.cpp
    tests/unit/test_sound.cpp
        res/Manifest.rc
    )
    target_compile_options(liteclip_unit PRIVATE ${LITECLIP_WARNINGS})
    target_link_options(liteclip_unit PRIVATE /MANIFEST:NO)
    target_link_libraries(liteclip_unit PRIVATE liteclip_engine)
    add_test(NAME unit COMMAND liteclip_unit)
endif()

if(LITECLIP_BUILD_TESTS AND NOT LITECLIP_UNIT_TESTS_ONLY)

    add_executable(liteclip_integration
        tests/integration/IntegrationMain.cpp
        tests/common/MediaProbe.cpp
        tests/common/TestWindow.cpp
        src/app/Controller.cpp
        src/ui/Toast.cpp
        src/ui/Theme.cpp
        res/Manifest.rc
    )
    target_include_directories(liteclip_integration PRIVATE tests ${CMAKE_SOURCE_DIR})
    target_compile_options(liteclip_integration PRIVATE ${LITECLIP_WARNINGS})
    target_link_options(liteclip_integration PRIVATE /MANIFEST:NO)
    target_link_libraries(liteclip_integration PRIVATE liteclip_engine psapi shcore uxtheme comctl32)
    add_dependencies(liteclip_integration liteclip_clipsui)  # editor_ui drives the Clips window host

endif()

if(LITECLIP_BUILD_TESTS AND LITECLIP_BUILD_E2E AND NOT LITECLIP_UNIT_TESTS_ONLY)
    add_executable(liteclip_e2e
        tests/e2e/E2EMain.cpp
        tests/common/MediaProbe.cpp
        tests/common/TestWindow.cpp
        res/Manifest.rc
    )
    target_include_directories(liteclip_e2e PRIVATE tests)
    target_compile_options(liteclip_e2e PRIVATE ${LITECLIP_WARNINGS})
    target_link_options(liteclip_e2e PRIVATE /MANIFEST:NO)
    target_link_libraries(liteclip_e2e PRIVATE liteclip_engine psapi windowscodecs pdh dwmapi winmm)

    # Test host for the Clips window (no capture): e2e "clips" scenario and screenshots.
    add_executable(liteclip_clipsui WIN32
        tests/ui/ClipsUiHost.cpp
        src/ui/ClipsWindow.cpp
        src/ui/ClipGrid.cpp
        src/ui/Timeline.cpp
        src/ui/Theme.cpp
        src/ui/Dialogs.cpp
        src/ui/Toast.cpp
        res/LiteClip.rc
    )
    target_include_directories(liteclip_clipsui PRIVATE ${CMAKE_SOURCE_DIR})
    target_compile_options(liteclip_clipsui PRIVATE ${LITECLIP_WARNINGS})
    target_link_options(liteclip_clipsui PRIVATE /MANIFEST:NO /ENTRY:wmainCRTStartup)
    target_link_libraries(liteclip_clipsui PRIVATE liteclip_engine comctl32 uxtheme windowscodecs shcore)

    add_executable(liteclip_testgame WIN32 tests/testgame/TestGame.cpp res/Manifest.rc)
    target_compile_options(liteclip_testgame PRIVATE ${LITECLIP_WARNINGS})
    target_link_options(liteclip_testgame PRIVATE /MANIFEST:NO)
    target_link_libraries(liteclip_testgame PRIVATE d3d11 dxgi d3dcompiler ole32 shell32)
endif()
