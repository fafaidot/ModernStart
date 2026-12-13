cmake_minimum_required(VERSION 3.20)
project(ModernStart VERSION 1.0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Statically link the MSVC runtime so ModernStartShell.dll has zero non-OS DLL
# dependencies when injected into explorer.exe.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(MSVC)
    add_compile_options(/W4 /utf-8 /permissive- /EHsc)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

add_library(ModernStartTap SHARED
    src/tap/TapMain.cpp
    src/tap/ModernStartTap.def
    src/common/Version.rc
)

target_include_directories(ModernStartTap PRIVATE src)
target_compile_definitions(ModernStartTap PRIVATE
    NSM_FILE_DESCRIPTION="ModernStart XAML TAP"
    NSM_INTERNAL_NAME="ModernStartTap"
    NSM_ORIGINAL_FILENAME="ModernStartTap.dll"
    NSM_FILE_TYPE=VFT_DLL
)

target_link_libraries(ModernStartTap PRIVATE
    ole32
    oleaut32
)

add_library(ModernStartDwm SHARED
    src/dwm/ModernStartDwm.cpp
    src/dwm/ModernStartDwm.def
    src/common/Version.rc
)

target_include_directories(ModernStartDwm PRIVATE src)
target_compile_definitions(ModernStartDwm PRIVATE
    NSM_FILE_DESCRIPTION="ModernStart DWM Window Corner Hook"
    NSM_INTERNAL_NAME="ModernStartDwm"
    NSM_ORIGINAL_FILENAME="ModernStartDwm.dll"
    NSM_FILE_TYPE=VFT_DLL
)

target_link_libraries(ModernStartDwm PRIVATE
    user32
    advapi32
    dwmapi
    shell32
)

add_library(ModernStartShell SHARED
    src/common/Config.cpp
    src/shell/CompositionHost.cpp
    src/shell/ContextMenuStyler.cpp
    src/shell/DesktopWidgets.cpp
    src/shell/DllMain.cpp
    src/shell/ExplorerHook.cpp
    src/shell/AppIndexer.cpp
    src/shell/AudioController.cpp
    src/shell/MenuWindow.cpp
    src/shell/PowerActions.cpp
    src/shell/TaskbarManager.cpp
    src/shell/WidgetWindow.cpp
    src/shell/ModernStartShell.def
    src/common/Version.rc
)

target_include_directories(ModernStartShell PRIVATE src)
target_compile_definitions(ModernStartShell PRIVATE
    NSM_FILE_DESCRIPTION="ModernStart Explorer Shell Extension"
    NSM_INTERNAL_NAME="ModernStartShell"
    NSM_ORIGINAL_FILENAME="ModernStartShell.dll"
    NSM_FILE_TYPE=VFT_DLL
)

target_link_libraries(ModernStartShell PRIVATE
    d2d1
    dwrite
    d3d11
    dxgi
    dcomp
    dwmapi
    coremessaging
    runtimeobject
    windowscodecs
    comctl32
    shell32
    ole32
    oleaut32
    shlwapi
    powrprof
    advapi32
    user32
    gdi32
    winmm
    uiautomationcore
)

add_executable(ModernStartLoader
    src/loader/LoaderMain.cpp
    src/common/Version.rc
)

target_include_directories(ModernStartLoader PRIVATE src)
target_compile_definitions(ModernStartLoader PRIVATE
    NSM_FILE_DESCRIPTION="ModernStart Shell Loader"
    NSM_INTERNAL_NAME="ModernStartLoader"
    NSM_ORIGINAL_FILENAME="ModernStartLoader.exe"
    NSM_FILE_TYPE=VFT_APP
)

target_link_libraries(ModernStartLoader PRIVATE
    advapi32
    shell32
    user32
)

set_target_properties(ModernStartLoader PROPERTIES WIN32_EXECUTABLE TRUE)

add_executable(ModernStart
    src/app/ModernStartMain.cpp
    src/app/AppWindow.cpp
    src/app/DwmCornerManager.cpp
    src/app/ServiceManager.cpp
    src/common/Config.cpp
    src/shell/CompositionHost.cpp
    src/app/ModernStartApp.rc
)

target_include_directories(ModernStart PRIVATE src)

target_link_libraries(ModernStart PRIVATE
    d2d1
    dwrite
    d3d11
    dxgi
    dcomp
    dwmapi
    coremessaging
    runtimeobject
    windowscodecs
    ole32
    oleaut32
    shell32
    comdlg32
    advapi32
    user32
    gdi32
    winmm
    winhttp
    uuid
)

set_target_properties(ModernStart PROPERTIES WIN32_EXECUTABLE TRUE)

set(MODERNSTART_PAYLOAD_DIR "${CMAKE_BINARY_DIR}/Release")
configure_file(
    "${CMAKE_SOURCE_DIR}/src/installer/Payload.rc.in"
    "${CMAKE_BINARY_DIR}/Payload.rc"
    @ONLY
)

add_executable(ModernStartSetup
    src/installer/SetupMain.cpp
    src/app/ServiceManager.cpp
    src/common/Config.cpp
    src/shell/CompositionHost.cpp
    "${CMAKE_BINARY_DIR}/Payload.rc"
)

set_source_files_properties("${CMAKE_BINARY_DIR}/Payload.rc" PROPERTIES
    OBJECT_DEPENDS
    "$<TARGET_FILE:ModernStart>;$<TARGET_FILE:ModernStartShell>;$<TARGET_FILE:ModernStartTap>;$<TARGET_FILE:ModernStartDwm>;$<TARGET_FILE:ModernStartLoader>;${CMAKE_SOURCE_DIR}/assets/modernstart.ico;${CMAKE_SOURCE_DIR}/assets/logo.png"
)

add_dependencies(ModernStartSetup
    ModernStart
    ModernStartShell
    ModernStartTap
    ModernStartDwm
    ModernStartLoader
)

target_include_directories(ModernStartSetup PRIVATE
    src
    src/installer
)

target_link_libraries(ModernStartSetup PRIVATE
    d2d1
    dwrite
    d3d11
    dxgi
    dcomp
    dwmapi
    coremessaging
    runtimeobject
    windowscodecs
    ole32
    oleaut32
    shell32
    comdlg32
    advapi32
    user32
    gdi32
    winmm
    winhttp
    uuid
)

set_target_properties(ModernStartSetup PROPERTIES WIN32_EXECUTABLE TRUE)

add_executable(ModernStartTests
    src/tests/TestSearch.cpp
    src/common/Config.cpp
    src/shell/CompositionHost.cpp
    src/shell/AppIndexer.cpp
    src/shell/AudioController.cpp
    src/shell/MenuWindow.cpp
    src/shell/PowerActions.cpp
    src/shell/TaskbarManager.cpp
)

target_include_directories(ModernStartTests PRIVATE src)

target_link_libraries(ModernStartTests PRIVATE
    d2d1
    dwrite
    d3d11
    dxgi
    dcomp
    dwmapi
    coremessaging
    runtimeobject
    windowscodecs
    comctl32
    shell32
    ole32
    oleaut32
    shlwapi
    powrprof
    advapi32
    user32
    gdi32
    winmm
)
