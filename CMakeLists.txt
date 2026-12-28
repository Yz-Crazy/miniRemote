cmake_minimum_required(VERSION 3.24)
project(miniRemote VERSION 0.1.0 LANGUAGES CXX)

if(NOT APPLE AND NOT WIN32)
    message(FATAL_ERROR "This development build targets macOS and Windows.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MINIREMOTE_API_ONLY "Configure only the Qt-free public API target" OFF)
add_library(remote-api INTERFACE)
target_include_directories(remote-api INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(remote-api INTERFACE cxx_std_20)
target_sources(remote-api INTERFACE
    src/api/Connection.h
    src/api/InputEvent.h
    src/api/SessionApi.h
    src/api/SessionDetails.h
    src/api/SessionState.h
    src/api/SessionStats.h
    src/api/VideoFrame.h
    src/api/VideoQuality.h
)

include(CTest)
if(BUILD_TESTING)
    add_executable(m15-api-types-tests tests/M15ApiTypesTest.cpp)
    target_link_libraries(m15-api-types-tests PRIVATE remote-api)
    add_test(NAME m15-api-types COMMAND m15-api-types-tests)
    set_tests_properties(m15-api-types PROPERTIES TIMEOUT 10)
endif()

if(MINIREMOTE_API_ONLY)
    return()
endif()

option(MINIREMOTE_BUILD_QT_APPS "Build the Qt host and viewer applications" ON)

set(qt_components Gui WebSockets)
if(MINIREMOTE_BUILD_QT_APPS)
    list(APPEND qt_components Quick QuickControls2)
endif()
if(BUILD_TESTING)
    list(APPEND qt_components Test)
endif()
find_package(Qt6 6.8.2 EXACT REQUIRED COMPONENTS ${qt_components})
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    # Qt 6.8.2 can find AGL on the host even when the selected SDK cannot link it.
    # Remove both forms of this unused dependency while keeping OpenGL.
    get_target_property(qt_opengl_links WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    list(REMOVE_ITEM qt_opengl_links "-framework AGL" "${WrapOpenGL_AGL}")
    set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY INTERFACE_LINK_LIBRARIES "${qt_opengl_links}")
endif()
find_package(OpenSSL 3.6.0 REQUIRED COMPONENTS Crypto)
qt_standard_project_setup(REQUIRES 6.8)

add_library(remote-core STATIC
    src/core/Identity.cpp
    src/core/Identity.h
    src/core/InputAuthorization.h
    src/core/InputStream.cpp
    src/core/InputStream.h
    src/core/Protocol.cpp
    src/core/Protocol.h
    src/core/SessionLifecycle.h
    src/core/VideoQualityState.h
    src/rtc/VideoCodec.h
    src/rtc/VideoRoute.h
)
target_include_directories(remote-core PUBLIC src third_party)
target_link_libraries(remote-core PUBLIC remote-api Qt6::Core Qt6::Network OpenSSL::Crypto)

if(MSVC)
    target_compile_options(remote-core PRIVATE /W4 /utf-8)
else()
    target_compile_options(remote-core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(remote-session STATIC
    src/input/DesktopKeyboard.cpp
    src/input/DesktopKeyboard.h
    src/input/DesktopMouse.cpp
    src/input/DesktopMouse.h
    src/media/MediaWakeup.h
    src/media/CaptureTiming.h
    src/media/CaptureFrame.h
    src/media/LatestCapture.h
    src/media/PreviewCodec.cpp
    src/media/PreviewFrame.cpp
    src/media/PreviewFrame.h
    src/media/PreviewCodec.h
    src/media/PreviewSource.cpp
    src/media/PreviewSource.h
    src/rtc/VideoCodec.h
    src/rtc/VideoPeer.h
    src/rtc/VideoMetrics.h
    src/session/PerformanceTest.cpp
    src/session/PerformanceTest.h
    src/session/PerformanceReport.cpp
    src/session/Session.cpp
    src/session/Session.h
)
if(WIN32)
    target_sources(remote-session PRIVATE platform/windows/PerformanceProbe.cpp)
    target_link_libraries(remote-session PRIVATE dxgi pdh)
endif()
target_include_directories(remote-session PUBLIC src third_party platform)
target_link_libraries(remote-session PUBLIC remote-core Qt6::Gui Qt6::WebSockets)
if(APPLE AND MINIREMOTE_BUILD_QT_APPS)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    # Qt exports QSGMetalTexture::fromNative with the Objective-C protocol type.
    set_source_files_properties(apps/qt/PreviewItem.cpp PROPERTIES LANGUAGE OBJCXX)
    add_library(remote-metal STATIC platform/apple/media/MetalVideo.mm platform/apple/media/MetalVideo.h)
    set_target_properties(remote-metal PROPERTIES AUTOMOC OFF AUTOUIC OFF OBJCXX_STANDARD 20)
    target_compile_options(remote-metal PRIVATE -fobjc-arc)
    target_link_libraries(remote-metal PRIVATE "-framework Foundation" "-framework Metal" "-framework CoreVideo")
endif()
if(MSVC)
    target_compile_options(remote-session PRIVATE /W4)
    add_compile_options(/utf-8)
    target_compile_options(remote-session PRIVATE /utf-8)
else()
    target_compile_options(remote-session PRIVATE -Wall -Wextra -Wpedantic)
endif()

function(add_remote_app role module)
    set(target remote-${role})
    qt_add_executable(${target} WIN32 MACOSX_BUNDLE apps/qt/main.cpp apps/qt/PreviewItem.cpp apps/qt/PreviewItem.h
        apps/qt/SessionPresentation.cpp apps/qt/SessionPresentation.h)
    target_compile_definitions(${target} PRIVATE REMOTE_ROLE="${role}" REMOTE_QML_MODULE="${module}")
    target_link_libraries(${target} PRIVATE remote-session Qt6::Quick Qt6::QuickControls2)
    set_target_properties(${target} PROPERTIES MACOSX_BUNDLE_GUI_IDENTIFIER "org.miniremote.${role}")
    set_source_files_properties(apps/qt/${role}/Main.qml PROPERTIES QT_RESOURCE_ALIAS Main.qml)
    qt_add_qml_module(${target} URI ${module}
        QML_FILES apps/qt/${role}/Main.qml apps/qt/Theme.js ${ARGN}
    )
endfunction()

if(MINIREMOTE_BUILD_QT_APPS)
    set_source_files_properties(apps/qt/Theme.js PROPERTIES QT_RESOURCE_ALIAS Theme.js)
    set_source_files_properties(apps/qt/viewer/SessionWindow.qml PROPERTIES QT_RESOURCE_ALIAS SessionWindow.qml)
    set_source_files_properties(apps/qt/viewer/FirstSwapDialog.qml PROPERTIES QT_RESOURCE_ALIAS FirstSwapDialog.qml)
    set_source_files_properties(apps/qt/viewer/SessionInfo.qml PROPERTIES QT_RESOURCE_ALIAS SessionInfo.qml)
    add_remote_app(host MiniRemote.Host)
    add_remote_app(viewer MiniRemote.Viewer apps/qt/viewer/SessionWindow.qml apps/qt/viewer/FirstSwapDialog.qml
        apps/qt/viewer/SessionInfo.qml)
endif()

if(WIN32 AND MINIREMOTE_BUILD_QT_APPS)
    if(OPENSSL_ROOT_DIR)
        get_filename_component(openssl_deploy_root "${OPENSSL_ROOT_DIR}" ABSOLUTE)
    else()
        get_filename_component(openssl_deploy_root "${OPENSSL_INCLUDE_DIR}" DIRECTORY)
    endif()

    install(TARGETS remote-host remote-viewer RUNTIME DESTINATION bin)
    string(CONFIGURE [=[
        set(stage_bin "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin")
        execute_process(
            COMMAND "$<TARGET_FILE:Qt6::windeployqt>"
                --qtpaths "$<TARGET_FILE:Qt6::qtpaths>"
                --qmldir "@CMAKE_CURRENT_SOURCE_DIR@/apps/qt"
                --openssl-root "@openssl_deploy_root@"
                --plugindir "${stage_bin}/plugins"
                --include-plugins qjpeg,qopensslbackend
                "${stage_bin}/$<TARGET_FILE_NAME:remote-host>"
                "${stage_bin}/$<TARGET_FILE_NAME:remote-viewer>"
            COMMAND_ERROR_IS_FATAL ANY
        )
        foreach(runtime_file IN ITEMS
            "plugins/platforms/$<TARGET_FILE_NAME:Qt6::QWindowsIntegrationPlugin>"
            "plugins/imageformats/$<TARGET_FILE_NAME:Qt6::QJpegPlugin>"
            "plugins/tls/$<TARGET_FILE_NAME:Qt6::QTlsBackendOpenSSLPlugin>"
            "qml/QtQuick/Controls/Basic/qmldir"
        )
            if(NOT EXISTS "${stage_bin}/${runtime_file}")
                message(FATAL_ERROR "Windows deployment is missing ${stage_bin}/${runtime_file}")
            endif()
        endforeach()
        file(WRITE "${stage_bin}/qt.conf" "[Paths]\nPrefix=.\n")
    ]=] windows_deploy_code @ONLY)
    install(CODE "${windows_deploy_code}")
endif()

if(WIN32 AND MSVC)
    qt_add_executable(remote-m0-dxgi-probe
        tests/M0DxgiCaptureProbe.cpp
        platform/windows/media/DxgiCapture.cpp
        platform/windows/media/DxgiCapture.h
    )
    target_include_directories(remote-m0-dxgi-probe PRIVATE src platform)
    target_compile_definitions(remote-m0-dxgi-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(remote-m0-dxgi-probe PRIVATE Qt6::Core d3d11 dxgi user32)
    qt_add_executable(remote-m1-audio-probe tests/M1AudioProbe.cpp tests/M1AudioTone.h
        platform/windows/media/WasapiLoopback.cpp platform/windows/media/WasapiLoopback.h src/media/AudioFrames.h)
    target_include_directories(remote-m1-audio-probe PRIVATE src platform)
    target_compile_definitions(remote-m1-audio-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(remote-m1-audio-probe PRIVATE Qt6::Core ole32)
    install(TARGETS remote-m1-audio-probe RUNTIME DESTINATION bin)
    qt_add_executable(remote-m0-sendinput-probe tests/M0SendInputProbe.cpp tests/M0InputSequence.h)
    target_compile_definitions(remote-m0-sendinput-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(remote-m0-sendinput-probe PRIVATE Qt6::Core user32)
    set(MINIREMOTE_OPENH264_HEADERS "" CACHE PATH "OpenH264 2.6.0 codec/api directory")
    set(MINIREMOTE_FFMPEG_HEADERS "" CACHE PATH "FFmpeg 8.1.1 include directory")
    set(MINIREMOTE_AMF_HEADERS "" CACHE PATH "Optional AMD AMF 1.4.36 public/include directory")
    set(MINIREMOTE_VPL_HEADERS "" CACHE PATH "Optional Intel oneVPL 2.13.0 api directory")
    set(MINIREMOTE_NV_HEADERS "" CACHE PATH "nv-codec-headers n12.2.72.0 include directory")
    set(MINIREMOTE_NV81_HEADERS "" CACHE PATH "Optional nv-codec-headers n8.1.24.15 include directory")
    if(MINIREMOTE_NV81_HEADERS AND (NOT MINIREMOTE_NV_HEADERS OR NOT EXISTS "${MINIREMOTE_NV81_HEADERS}/ffnvcodec/dynlink_loader.h"))
        message(FATAL_ERROR "NVENC 8.1 compatibility requires both the 12.2 and 8.1 include directories")
    endif()
    if(MINIREMOTE_NV_HEADERS)
        if(NOT EXISTS "${MINIREMOTE_NV_HEADERS}/ffnvcodec/dynlink_loader.h" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
            message(FATAL_ERROR "M0 NVDEC requires x64 and the nv-codec-headers include directory")
        endif()
    endif()
    if(MINIREMOTE_BUILD_QT_APPS)
        qt_add_executable(remote-m0-texture-probe tests/M0TextureProbe.cpp tests/M0TextureSequence.h)
        target_compile_definitions(remote-m0-texture-probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(remote-m0-texture-probe PRIVATE Qt6::Quick d3d11 dxgi)
        if(MINIREMOTE_NV_HEADERS)
            target_include_directories(remote-m0-texture-probe PRIVATE "${MINIREMOTE_NV_HEADERS}")
            target_compile_definitions(remote-m0-texture-probe PRIVATE MINIREMOTE_NVDEC)
        endif()
        install(TARGETS remote-m0-texture-probe RUNTIME DESTINATION bin)
    endif()
    install(TARGETS remote-m0-dxgi-probe remote-m0-sendinput-probe RUNTIME DESTINATION bin)
    install(FILES scripts/run-desktop-m0.py scripts/check-game-m0.py DESTINATION scripts)
    if(BUILD_TESTING)
        add_test(NAME m0-dxgi-probe-help COMMAND remote-m0-dxgi-probe --help)
        set_tests_properties(m0-dxgi-probe-help PROPERTIES TIMEOUT 10)
        add_test(NAME m1-audio-probe-help COMMAND remote-m1-audio-probe --help)
        set_tests_properties(m1-audio-probe-help PROPERTIES TIMEOUT 10)
        add_test(NAME m0-sendinput-probe-help COMMAND remote-m0-sendinput-probe --help)
        set_tests_properties(m0-sendinput-probe-help PROPERTIES TIMEOUT 10)
        if(TARGET remote-m0-texture-probe)
            add_test(NAME m0-texture-probe-help COMMAND remote-m0-texture-probe --help)
            set_tests_properties(m0-texture-probe-help PROPERTIES TIMEOUT 10)
        endif()
        if(TARGET remote-m0-texture-probe AND MINIREMOTE_NV_HEADERS)
            add_test(NAME m0-nvdec-invalid-stream COMMAND "${CMAKE_COMMAND}"
                "-DPROBE=$<TARGET_FILE:remote-m0-texture-probe>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0NvdecCli.cmake")
            set_tests_properties(m0-nvdec-invalid-stream PROPERTIES TIMEOUT 10)
        endif()
    endif()
endif()

set(MINIREMOTE_M0_RTC_DIR "" CACHE PATH "Output of scripts/build-webrtc-m0.py")
if(APPLE AND (MINIREMOTE_M0_RTC_DIR OR BUILD_TESTING))
    add_library(remote-platform-apple STATIC platform/apple/media/SystemAudio.cpp platform/apple/media/SystemAudio.h)
    target_include_directories(remote-platform-apple PUBLIC src third_party platform)
    target_link_libraries(remote-platform-apple PRIVATE remote-core Qt6::Gui "-framework AudioToolbox" "-framework CoreFoundation")
    if(MINIREMOTE_BUILD_QT_APPS)
        target_link_libraries(remote-host PRIVATE remote-platform-apple)
        target_link_libraries(remote-viewer PRIVATE remote-platform-apple)
        if(TARGET remote-metal)
            target_link_libraries(remote-host PRIVATE remote-metal)
            target_link_libraries(remote-viewer PRIVATE remote-metal)
        endif()
    endif()
    set(hardware_video_source platform/apple/media/VideoToolboxDecoder.cpp)
    set(hardware_video_libraries "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreFoundation")
elseif(WIN32 AND MINIREMOTE_M0_RTC_DIR AND MINIREMOTE_NV_HEADERS)
    set(hardware_video_source platform/windows/media/NvidiaVideo.cpp)
endif()
if(hardware_video_source)
    add_library(remote-h264 STATIC ${hardware_video_source} src/media/HardwareVideo.h third_party/webrtc-m0/HardwareH264.h)
    target_include_directories(remote-h264 PUBLIC src third_party)
    if(WIN32)
        target_include_directories(remote-h264 PRIVATE "${MINIREMOTE_NV_HEADERS}")
        target_sources(remote-h264 PRIVATE platform/windows/media/DxvaVideo.cpp platform/windows/media/WindowsH264.cpp)
        target_link_libraries(remote-h264 PRIVATE d3d11 dxgi dxguid user32 ole32 mfuuid wmcodecdspuuid)
        target_compile_definitions(remote-h264 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MINIREMOTE_OPENH264_HEADERS OR MINIREMOTE_FFMPEG_HEADERS)
            if(NOT EXISTS "${MINIREMOTE_OPENH264_HEADERS}/wels/codec_api.h" OR
               NOT EXISTS "${MINIREMOTE_FFMPEG_HEADERS}/libavcodec/avcodec.h" OR
               NOT EXISTS "${MINIREMOTE_FFMPEG_HEADERS}/libswscale/swscale.h")
                message(FATAL_ERROR "Software H.264 requires OpenH264 and FFmpeg development headers")
            endif()
            target_include_directories(remote-h264 PRIVATE "${MINIREMOTE_OPENH264_HEADERS}" "${MINIREMOTE_FFMPEG_HEADERS}")
            target_sources(remote-h264 PRIVATE platform/windows/media/SoftwareVideo.cpp)
            target_compile_definitions(remote-h264 PUBLIC MINIREMOTE_SOFTWARE_H264)
        endif()
        if(MINIREMOTE_AMF_HEADERS)
            if(NOT EXISTS "${MINIREMOTE_AMF_HEADERS}/core/Factory.h")
                message(FATAL_ERROR "MINIREMOTE_AMF_HEADERS must point to the AMF public/include directory")
            endif()
            target_include_directories(remote-h264 PRIVATE "${MINIREMOTE_AMF_HEADERS}")
            target_sources(remote-h264 PRIVATE platform/windows/media/AmdVideo.cpp)
            target_compile_definitions(remote-h264 PUBLIC MINIREMOTE_HAS_AMF)
        endif()
        if(MINIREMOTE_VPL_HEADERS)
            if(NOT EXISTS "${MINIREMOTE_VPL_HEADERS}/vpl/mfxvideo.h")
                message(FATAL_ERROR "MINIREMOTE_VPL_HEADERS must point to the oneVPL api directory")
            endif()
            target_include_directories(remote-h264 PRIVATE "${MINIREMOTE_VPL_HEADERS}")
            target_sources(remote-h264 PRIVATE platform/windows/media/IntelVideo.cpp)
            target_compile_definitions(remote-h264 PUBLIC MINIREMOTE_HAS_VPL)
        endif()
        if(MINIREMOTE_NV81_HEADERS)
            # Build the same backend against each ABI. Never pass SDK structs between them.
            add_library(remote-h264-81 OBJECT platform/windows/media/NvidiaVideo.cpp)
            target_include_directories(remote-h264-81 PRIVATE src third_party "${MINIREMOTE_NV81_HEADERS}")
            target_compile_definitions(remote-h264-81 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MINIREMOTE_NV81)
            target_sources(remote-h264 PRIVATE $<TARGET_OBJECTS:remote-h264-81>)
            target_compile_definitions(remote-h264 PRIVATE MINIREMOTE_HAS_NV81)
        endif()
    else()
        target_link_libraries(remote-h264 PRIVATE ${hardware_video_libraries})
    endif()
    if(MINIREMOTE_M0_RTC_DIR)
        target_link_libraries(remote-session PRIVATE remote-h264)
        target_compile_definitions(remote-session PRIVATE MINIREMOTE_HARDWARE_H264)
    endif()
    if(BUILD_TESTING)
        qt_add_executable(m1-h264-tests tests/M1HardwareVideoTest.cpp)
        if(WIN32)
            target_include_directories(m1-h264-tests PRIVATE platform)
        endif()
        target_link_libraries(m1-h264-tests PRIVATE remote-h264 Qt6::Core)
        if(WIN32)
            target_link_libraries(m1-h264-tests PRIVATE d3d11 dxgi dxguid)
            if(MINIREMOTE_OPENH264_HEADERS)
                add_test(NAME m1-software-h264 COMMAND m1-h264-tests --software)
                set_tests_properties(m1-software-h264 PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77
                    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            endif()
            if(MINIREMOTE_AMF_HEADERS)
                add_test(NAME m1-amf-checks COMMAND m1-h264-tests --amf-checks)
                set_tests_properties(m1-amf-checks PROPERTIES TIMEOUT 30 ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
                add_test(NAME m1-amf-h264 COMMAND m1-h264-tests --amf)
                set_tests_properties(m1-amf-h264 PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77
                    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            endif()
            if(MINIREMOTE_VPL_HEADERS)
                add_test(NAME m1-intel-h264 COMMAND m1-h264-tests --intel)
                set_tests_properties(m1-intel-h264 PROPERTIES TIMEOUT 45 SKIP_RETURN_CODE 77
                    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            endif()
            add_test(NAME m1-hevc-hardware COMMAND m1-h264-tests --hevc-legacy)
            add_test(NAME m1-hevc-high-rate COMMAND m1-h264-tests --hevc-high-rate)
            set_tests_properties(m1-hevc-hardware m1-hevc-high-rate PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77
                RESOURCE_LOCK hevc_adapters
                ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            add_test(NAME m1-dxva-probe COMMAND m1-h264-tests --probe-dxva)
            set_tests_properties(m1-dxva-probe PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77)
            add_test(NAME m1-dxva-decode COMMAND m1-h264-tests --decode-dxva)
            set_tests_properties(m1-dxva-decode PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77
                ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            install(TARGETS m1-h264-tests RUNTIME DESTINATION bin)
            install(FILES scripts/run-video-m1.py scripts/compare-video-m1.py scripts/m1_camera.py
                scripts/m0_markers.py scripts/check-av-m1.py scripts/check-first-frame-m1.py
                scripts/check-stability-m1.py DESTINATION scripts)
        endif()
        add_test(NAME m1-h264-hardware COMMAND m1-h264-tests)
        set_tests_properties(m1-h264-hardware PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77)
    endif()
endif()
if(MINIREMOTE_M0_RTC_DIR)
    set(rtc_revision_file "${MINIREMOTE_M0_RTC_DIR}/miniremote-webrtc-revision.txt")
    set(rtc_library "${MINIREMOTE_M0_RTC_DIR}/${CMAKE_SHARED_LIBRARY_PREFIX}miniremote_m0_rtc${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(rtc_files "${rtc_revision_file}" "${rtc_library}")
    if(WIN32)
        if(NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
            message(FATAL_ERROR "The Windows WebRTC build requires the x64 MSVC ABI.")
        endif()
        set(rtc_implib "${rtc_library}.lib")
        list(APPEND rtc_files "${rtc_implib}")
    endif()
    foreach(rtc_file IN LISTS rtc_files)
        if(NOT EXISTS "${rtc_file}")
            message(FATAL_ERROR "Missing ${rtc_file}. Run scripts/build-webrtc-m0.py first.")
        endif()
    endforeach()

    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/versions.lock" rtc_pin REGEX "^libwebrtc=")
    file(READ "${rtc_revision_file}" rtc_revision)
    string(STRIP "${rtc_revision}" rtc_revision)
    if(NOT rtc_pin STREQUAL "libwebrtc=${rtc_revision}")
        message(FATAL_ERROR "M0 WebRTC revision ${rtc_revision} does not match ${rtc_pin}.")
    endif()

    add_library(miniremote-m0-rtc SHARED IMPORTED)
    set_target_properties(miniremote-m0-rtc PROPERTIES
        IMPORTED_LOCATION "${rtc_library}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc-m0"
    )
    target_sources(remote-session PRIVATE src/rtc/VideoPeer.cpp)
    target_link_libraries(remote-session PRIVATE miniremote-m0-rtc)
    target_compile_definitions(remote-session PUBLIC MINIREMOTE_WEBRTC_VIDEO)
    if(APPLE)
        # GN's ./ install name bypasses LC_RPATH. Fix the consumers without
        # modifying the cached library or the copies embedded in the bundles.
        get_filename_component(rtc_name "${rtc_library}" NAME)
        function(fix_rtc_install_name target search_path)
            set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${search_path}")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND "${CMAKE_INSTALL_NAME_TOOL}" -change "./${rtc_name}" "@rpath/${rtc_name}"
                        "$<TARGET_FILE:${target}>"
                VERBATIM)
        endfunction()
        if(MINIREMOTE_BUILD_QT_APPS)
            foreach(app IN ITEMS remote-host remote-viewer)
                fix_rtc_install_name(${app} "@executable_path/../Frameworks")
                set(frameworks "$<TARGET_BUNDLE_DIR:${app}>/Contents/Frameworks")
                add_custom_command(TARGET ${app} POST_BUILD
                    COMMAND "${CMAKE_COMMAND}" -E make_directory "${frameworks}"
                    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${rtc_library}" "${frameworks}/${rtc_name}"
                    VERBATIM)
            endforeach()
        endif()
    endif()
endif()

if(WIN32 AND MINIREMOTE_M0_RTC_DIR)
    set_target_properties(miniremote-m0-rtc PROPERTIES IMPORTED_IMPLIB "${rtc_implib}")
    set(rtc_peer_probe "${MINIREMOTE_M0_RTC_DIR}/remote-m0-h264-peer-probe.exe")
    add_library(remote-platform-windows STATIC
        platform/windows/input/WindowsInput.cpp
        platform/windows/input/WindowsInput.h
        platform/windows/media/DxgiCapture.cpp
        platform/windows/media/DxgiDesktop.cpp
        platform/windows/media/DxgiDesktop.h
        platform/windows/media/SystemAudio.cpp
        platform/windows/media/SystemAudio.h
        platform/windows/media/WasapiLoopback.cpp
        platform/windows/media/WasapiLoopback.h
    )
    target_include_directories(remote-platform-windows PUBLIC src third_party platform)
    target_compile_definitions(remote-platform-windows PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(remote-platform-windows PRIVATE remote-session d3d11 dxgi user32 ole32)
    if(MINIREMOTE_BUILD_QT_APPS)
        target_link_libraries(remote-host PRIVATE remote-platform-windows)
        target_link_libraries(remote-viewer PRIVATE remote-platform-windows)
        function(enable_dxgi_preview target)
            target_sources(${target} PRIVATE platform/windows/media/DxgiPreview.cpp
                platform/windows/input/RelativeMouse.cpp platform/windows/input/RelativeMouse.h)
            target_include_directories(${target} PRIVATE platform)
            target_compile_definitions(${target} PRIVATE MINIREMOTE_NATIVE_DXGI NOMINMAX WIN32_LEAN_AND_MEAN)
            target_link_libraries(${target} PRIVATE d3d11 dxgi user32 gdi32)
        endfunction()
        enable_dxgi_preview(remote-viewer)
    endif()
    qt_add_executable(remote-m0-h264-probe tests/M0H264Probe.cpp)
    target_link_libraries(remote-m0-h264-probe PRIVATE miniremote-m0-rtc Qt6::Core)
    qt_add_executable(remote-m0-h264-rtp-probe tests/M0H264RtpProbe.cpp)
    target_link_libraries(remote-m0-h264-rtp-probe PRIVATE miniremote-m0-rtc Qt6::Core)
    configure_file("${rtc_library}" "${CMAKE_CURRENT_BINARY_DIR}/miniremote_m0_rtc.dll" COPYONLY)
    install(TARGETS remote-m0-h264-probe remote-m0-h264-rtp-probe RUNTIME DESTINATION bin)
    install(FILES "${rtc_library}" DESTINATION bin)
    if(BUILD_TESTING)
        add_test(NAME m0-h264-profile-level COMMAND remote-m0-h264-probe)
        add_test(NAME m0-h264-rtp-invalid-input COMMAND remote-m0-h264-rtp-probe --self-test)
        set_tests_properties(m0-h264-profile-level m0-h264-rtp-invalid-input PROPERTIES TIMEOUT 10)
    endif()
    if(EXISTS "${rtc_peer_probe}")
        install(PROGRAMS "${rtc_peer_probe}" DESTINATION bin)
        if(MINIREMOTE_NV_HEADERS)
            install(FILES "${rtc_revision_file}" DESTINATION bin)
            if(TARGET remote-m0-texture-probe)
                install(FILES scripts/run-nvidia-m0.py DESTINATION scripts)
            endif()
            install(FILES scripts/check-h264-rtp-m0.py scripts/m0_markers.py
                scripts/check-display-m0.py DESTINATION scripts)
        endif()
        if(BUILD_TESTING)
            add_test(NAME m0-h264-peer-probe-help COMMAND "${rtc_peer_probe}" --help)
            set_tests_properties(m0-h264-peer-probe-help PROPERTIES TIMEOUT 10)
        endif()
    endif()
endif()

if(BUILD_TESTING)
    if(MINIREMOTE_BUILD_QT_APPS)
        foreach(role IN ITEMS host viewer)
            add_test(NAME m0-${role}-startup COMMAND remote-${role} --smoke-test)
            set_tests_properties(m0-${role}-startup PROPERTIES TIMEOUT 20
                ENVIRONMENT "QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1")
            if(APPLE)
                set_property(TEST m0-${role}-startup APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
            endif()
        endforeach()
    endif()
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME m1-video-checks COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M1VideoChecksTest.py")
        set_tests_properties(m1-video-checks PROPERTIES TIMEOUT 10)
        add_test(NAME m1-a2-camera COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M1CameraTest.py")
        set_tests_properties(m1-a2-camera PROPERTIES TIMEOUT 30)
        add_test(NAME m1-a9-av COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M1AVSyncTest.py")
        set_tests_properties(m1-a9-av PROPERTIES TIMEOUT 30)
        add_test(NAME m1-a9-first-frame COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M1FirstFrameTest.py")
        set_tests_properties(m1-a9-first-frame PROPERTIES TIMEOUT 10)
        add_test(NAME m1-a9-stability COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M1StabilityTest.py")
        set_tests_properties(m1-a9-stability PROPERTIES TIMEOUT 10)
        add_test(NAME m0-webrtc-build COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0WebRTCBuildTest.py")
        set_tests_properties(m0-webrtc-build PROPERTIES TIMEOUT 10)
        add_test(NAME m0-h264-peer-verifier COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0H264PeerVerifierTest.py")
        set_tests_properties(m0-h264-peer-verifier PROPERTIES TIMEOUT 10)
        add_test(NAME m0-nvidia-suite COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0NvidiaSuiteTest.py")
        set_tests_properties(m0-nvidia-suite PROPERTIES TIMEOUT 10)
        add_test(NAME m0-display-verifier COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0DisplayTest.py")
        set_tests_properties(m0-display-verifier PROPERTIES TIMEOUT 10)
        add_test(NAME m0-game-verifier COMMAND Python3::Interpreter -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/M0GameVerifierTest.py")
        set_tests_properties(m0-game-verifier PROPERTIES TIMEOUT 10)
    endif()
    qt_add_executable(m0-input-sequence-tests tests/M0InputSequenceTest.cpp tests/M0InputSequence.h)
    target_link_libraries(m0-input-sequence-tests PRIVATE Qt6::Test)
    add_test(NAME m0-input-sequence COMMAND m0-input-sequence-tests)
    set_tests_properties(m0-input-sequence PROPERTIES TIMEOUT 10)
    qt_add_executable(m0-live-pipe-probe tests/M0LivePipeProbe.cpp tests/M0LiveFrames.h)
    target_link_libraries(m0-live-pipe-probe PRIVATE Qt6::Core)
    qt_add_executable(m0-texture-sequence-tests tests/M0TextureSequenceTest.cpp tests/M0TextureSequence.h)
    target_link_libraries(m0-texture-sequence-tests PRIVATE Qt6::Test)
    add_test(NAME m0-texture-sequence COMMAND m0-texture-sequence-tests)
    set_tests_properties(m0-texture-sequence PROPERTIES TIMEOUT 10)
    qt_add_executable(pairing-tests tests/PairingTest.cpp)
    qt_add_executable(m1-core-tests tests/CoreProtocolTest.cpp)
    target_link_libraries(m1-core-tests PRIVATE remote-core Qt6::Test)
    add_test(NAME m1-core COMMAND m1-core-tests -o -,txt)
    set_tests_properties(m1-core PROPERTIES TIMEOUT 15)
    qt_add_executable(audio-frame-tests tests/M1AudioFramesTest.cpp tests/M1AudioTone.h src/media/AudioFrames.h)
    target_include_directories(audio-frame-tests PRIVATE src)
    target_link_libraries(audio-frame-tests PRIVATE Qt6::Test)
    add_test(NAME m1-audio-frames COMMAND audio-frame-tests -o -,txt)
    set_tests_properties(m1-audio-frames PROPERTIES TIMEOUT 10 ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    qt_add_executable(video-recovery-tests tests/VideoRecoveryTest.cpp)
    target_link_libraries(video-recovery-tests PRIVATE remote-session Qt6::Test)
    add_test(NAME video-recovery COMMAND video-recovery-tests pendingProbe recover -o -,txt)
    add_test(NAME quality-negotiation COMMAND video-recovery-tests negotiatedQuality -o -,txt)
    set_tests_properties(video-recovery quality-negotiation PROPERTIES TIMEOUT 60 RESOURCE_LOCK lan_discovery
        ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    qt_add_executable(m1-video-tests tests/M1VideoTest.cpp)
    target_link_libraries(m1-video-tests PRIVATE remote-session Qt6::Test)
    if(TARGET remote-platform-apple)
        target_link_libraries(m1-video-tests PRIVATE remote-platform-apple)
    endif()
    add_test(NAME m1-video COMMAND m1-video-tests -o -,txt)
    set_tests_properties(m1-video PROPERTIES TIMEOUT 60 ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    set_tests_properties(m1-video PROPERTIES RESOURCE_LOCK lan_discovery)
    if(MINIREMOTE_BUILD_QT_APPS)
        qt_add_executable(m1-viewer-tests tests/M1ViewerTest.cpp apps/qt/PreviewItem.cpp apps/qt/PreviewItem.h
            apps/qt/SessionPresentation.cpp apps/qt/SessionPresentation.h)
        target_include_directories(m1-viewer-tests PRIVATE apps/qt)
        target_link_libraries(m1-viewer-tests PRIVATE remote-session Qt6::Quick Qt6::QuickControls2 Qt6::Test)
        if(COMMAND enable_dxgi_preview AND TARGET remote-h264)
            qt_add_executable(m2-dxgi-tests tests/M2DxgiTest.cpp apps/qt/PreviewItem.cpp apps/qt/PreviewItem.h
                apps/qt/SessionPresentation.cpp apps/qt/SessionPresentation.h)
            target_include_directories(m2-dxgi-tests PRIVATE apps/qt)
            target_link_libraries(m2-dxgi-tests PRIVATE remote-session remote-h264 Qt6::Quick Qt6::QuickControls2 Qt6::Test)
            enable_dxgi_preview(m2-dxgi-tests)
            qt_add_resources(m2-dxgi-tests viewer_ui PREFIX "/viewer"
                FILES apps/qt/viewer/SessionWindow.qml apps/qt/viewer/SessionInfo.qml apps/qt/Theme.js)
            add_test(NAME m2-avc-loopback COMMAND m2-dxgi-tests nvidiaAvcLoopback -o -,txt)
            set_tests_properties(m2-avc-loopback PROPERTIES TIMEOUT 45 RESOURCE_LOCK lan_discovery
                ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            # The routed session exercises hardware negotiation, reconnect,
            # all common HEVC resolutions and recovery. Keep its own time budget.
            set(dxgi_preview_cases sessionPreview unavailableSoftware nativePerformanceReport dxgiPreview)
            if(MINIREMOTE_OPENH264_HEADERS AND MINIREMOTE_FFMPEG_HEADERS)
                list(APPEND dxgi_preview_cases softwareSession)
                add_test(NAME m2-software-quality COMMAND m2-dxgi-tests softwareQuality -o -,txt)
                set_tests_properties(m2-software-quality PROPERTIES TIMEOUT 60 RESOURCE_LOCK lan_discovery
                    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
            endif()
            foreach(scale IN ITEMS "" "-scale-150")
                set(preview_test "m2-dxgi-preview${scale}")
                set(session_test "m2-dxgi-preview-session${scale}")
                add_test(NAME ${preview_test} COMMAND m2-dxgi-tests ${dxgi_preview_cases} -o -,txt)
                add_test(NAME ${session_test} COMMAND m2-dxgi-tests nativeSessionWindow -o -,txt)
                set_tests_properties(${preview_test} ${session_test} PROPERTIES TIMEOUT 45 RESOURCE_LOCK lan_discovery
                    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
                if(scale)
                    set_property(TEST ${preview_test} ${session_test} APPEND PROPERTY ENVIRONMENT "QT_SCALE_FACTOR=1.5")
                endif()
            endforeach()
        endif()
        if(TARGET remote-platform-apple)
            target_link_libraries(m1-viewer-tests PRIVATE remote-platform-apple)
        endif()
        if(TARGET remote-metal)
            target_link_libraries(m1-viewer-tests PRIVATE remote-metal)
        endif()
        qt_add_resources(m1-viewer-tests viewer_ui PREFIX "/viewer"
            FILES apps/qt/viewer/Main.qml apps/qt/viewer/SessionWindow.qml apps/qt/viewer/FirstSwapDialog.qml
                  apps/qt/viewer/SessionInfo.qml apps/qt/Theme.js)
        qt_add_resources(m1-viewer-tests host_ui PREFIX "/host"
            FILES apps/qt/host/Main.qml apps/qt/Theme.js)
        add_test(NAME m1-viewer COMMAND m1-viewer-tests -o -,txt)
        add_test(NAME m1-viewer-scale-150 COMMAND m1-viewer-tests -o -,txt)
        set_tests_properties(m1-viewer m1-viewer-scale-150 PROPERTIES TIMEOUT 60 RESOURCE_LOCK lan_discovery
            ENVIRONMENT "QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1")
        set_property(TEST m1-viewer-scale-150 APPEND PROPERTY ENVIRONMENT "QT_SCALE_FACTOR=1.5")
        if(APPLE)
            set_property(TEST m1-viewer m1-viewer-scale-150 APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
            target_link_libraries(m1-viewer-tests PRIVATE remote-h264)
            add_test(NAME m1-metal-preview COMMAND m1-viewer-tests metalPreview -o -,txt)
            set_tests_properties(m1-metal-preview PROPERTIES TIMEOUT 30
                ENVIRONMENT "QSG_RHI_BACKEND=metal;QT_FORCE_STDERR_LOGGING=1")
        endif()
    endif()
    target_link_libraries(pairing-tests PRIVATE remote-session Qt6::Test)
    add_test(NAME pairing COMMAND pairing-tests -o -,txt -o pairing.junit.xml,junitxml)
    set_tests_properties(pairing PROPERTIES RESOURCE_LOCK lan_discovery)
    set_tests_properties(pairing PROPERTIES TIMEOUT 75 ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    if(APPLE AND MINIREMOTE_M0_RTC_DIR)
        foreach(test_target IN ITEMS m1-video-tests video-recovery-tests pairing-tests m1-viewer-tests)
            if(TARGET ${test_target})
                fix_rtc_install_name(${test_target} "${MINIREMOTE_M0_RTC_DIR}")
            endif()
        endforeach()
    endif()
endif()
