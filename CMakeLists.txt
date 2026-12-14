cmake_minimum_required(VERSION 3.24)
project(miniRemote VERSION 0.1.0 LANGUAGES CXX)

if(NOT APPLE AND NOT WIN32)
    message(FATAL_ERROR "This development build targets macOS and Windows.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.8.2 EXACT REQUIRED COMPONENTS Gui Quick QuickControls2 WebSockets)
find_package(OpenSSL 3.6.0 REQUIRED COMPONENTS Crypto)
qt_standard_project_setup(REQUIRES 6.8)

add_library(remote-session STATIC
    src/media/PreviewCodec.cpp
    src/media/PreviewCodec.h
    src/media/PreviewSource.cpp
    src/media/PreviewSource.h
    src/session/Identity.cpp
    src/session/Identity.h
    src/session/Session.cpp
    src/session/Session.h
    src/signaling/Protocol.cpp
    src/signaling/Protocol.h
)
target_include_directories(remote-session PUBLIC src)
target_link_libraries(remote-session PUBLIC Qt6::Gui Qt6::WebSockets PRIVATE OpenSSL::Crypto)
if(MSVC)
    target_compile_options(remote-session PRIVATE /W4)
    add_compile_options(/utf-8)
    target_compile_options(remote-session PRIVATE /utf-8)
else()
    target_compile_options(remote-session PRIVATE -Wall -Wextra -Wpedantic)
endif()

function(add_remote_app role module)
    set(target remote-${role})
    qt_add_executable(${target} WIN32 MACOSX_BUNDLE apps/main.cpp apps/PreviewItem.cpp apps/PreviewItem.h)
    target_compile_definitions(${target} PRIVATE REMOTE_ROLE="${role}" REMOTE_QML_MODULE="${module}")
    target_link_libraries(${target} PRIVATE remote-session Qt6::Quick Qt6::QuickControls2)
    set_target_properties(${target} PROPERTIES MACOSX_BUNDLE_GUI_IDENTIFIER "org.miniremote.${role}")
    set_source_files_properties(apps/${role}/Main.qml PROPERTIES QT_RESOURCE_ALIAS Main.qml)
    qt_add_qml_module(${target} URI ${module}
        QML_FILES apps/${role}/Main.qml apps/Theme.js
    )
endfunction()

set_source_files_properties(apps/Theme.js PROPERTIES QT_RESOURCE_ALIAS Theme.js)
add_remote_app(host MiniRemote.Host)
add_remote_app(viewer MiniRemote.Viewer)

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 6.8.2 EXACT REQUIRED COMPONENTS Test)
    qt_add_executable(pairing-tests tests/PairingTest.cpp)
    target_link_libraries(pairing-tests PRIVATE remote-session Qt6::Test)
    add_test(NAME pairing COMMAND pairing-tests)
    set_tests_properties(pairing PROPERTIES TIMEOUT 40)
endif()
