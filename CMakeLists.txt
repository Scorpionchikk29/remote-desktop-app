cmake_minimum_required(VERSION 3.25)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(RemoteDesktopApp
    VERSION 0.1.0
    DESCRIPTION "Windows Remote Desktop & Control Application"
    LANGUAGES CXX
)

# РЎС‚Р°РЅРґР°СЂС‚ C++23 Р±РµР· РЅРµСЃС‚Р°РЅРґР°СЂС‚РЅС‹С… СЂР°СЃС€РёСЂРµРЅРёР№
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Р­РєСЃРїРѕСЂС‚ compile_commands.json РґР»СЏ IntelliSense / clangd РІ VS Code
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# РћР±СЏР·Р°С‚РµР»СЊРЅС‹Рµ РѕРїСЂРµРґРµР»РµРЅРёСЏ РґР»СЏ Windows API
add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00 # Windows 10 / 11 (РЅРµРѕР±С…РѕРґРёРјРѕ РґР»СЏ ConPTY Рё DXGI)
)

# РќР°СЃС‚СЂРѕР№РєРё РєРѕРјРїРёР»СЏС‚РѕСЂР° MSVC
if(MSVC)
    add_compile_options(
        /W4             # Р’С‹СЃРѕРєРёР№ СѓСЂРѕРІРµРЅСЊ РїСЂРµРґСѓРїСЂРµР¶РґРµРЅРёР№
        /permissive-    # РЎС‚СЂРѕРіРѕРµ СЃРѕРѕС‚РІРµС‚СЃС‚РІРёРµ СЃС‚Р°РЅРґР°СЂС‚Сѓ C++
        /utf-8          # РСЃС…РѕРґРЅРёРєРё Рё СЃС‚СЂРѕРєРё РІ UTF-8
        /MP             # РњРЅРѕРіРѕРїРѕС‚РѕС‡РЅР°СЏ РєРѕРјРїРёР»СЏС†РёСЏ
    )
endif()

# РџРѕРёСЃРє Р·Р°РІРёСЃРёРјРѕСЃС‚РµР№ РёР· vcpkg
find_package(OpenSSL REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

# Р’СЃРїРѕРјРѕРіР°С‚РµР»СЊРЅР°СЏ С„СѓРЅРєС†РёСЏ РґР»СЏ СЂРµРіРёСЃС‚СЂР°С†РёРё РјРѕРґСѓР»СЏ РєР°Рє СЃС‚Р°С‚РёС‡РµСЃРєРѕР№ Р±РёР±Р»РёРѕС‚РµРєРё
function(add_rdp_module MODULE_NAME)
    set(options "")
    set(oneValueArgs "")
    set(multiValueArgs HEADERS SOURCES DEPS SYS_LIBS)
    cmake_parse_arguments(MOD "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    add_library(${MODULE_NAME} STATIC ${MOD_HEADERS} ${MOD_SOURCES})
    target_include_directories(${MODULE_NAME} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

    if(MOD_DEPS)
        target_link_libraries(${MODULE_NAME} PUBLIC ${MOD_DEPS})
    endif()

    if(MOD_SYS_LIBS)
        target_link_libraries(${MODULE_NAME} PUBLIC ${MOD_SYS_LIBS})
    endif()
endfunction()

# 1. РњРѕРґСѓР»СЊ common (РљРѕРЅС„РёРіСѓСЂР°С†РёСЏ Рё Р°СЂРіСѓРјРµРЅС‚С‹)
add_rdp_module(rdp_common
    HEADERS
        include/rmt/common/app_context.hpp
        include/rmt/common/cli_parser.hpp
    SOURCES
        src/common/app_context.cpp
        src/common/cli_parser.cpp
    DEPS nlohmann_json::nlohmann_json
    SYS_LIBS shell32 ole32
)

# 2. РњРѕРґСѓР»СЊ crypto (РЁРёС„СЂРѕРІР°РЅРёРµ Рё Р°СѓС‚РµРЅС‚РёС„РёРєР°С†РёСЏ)
add_rdp_module(rdp_crypto
    HEADERS
        include/rmt/crypto/crypto_session.hpp
    SOURCES
        src/crypto/crypto_session.cpp
    DEPS rdp_common OpenSSL::Crypto
)

# 3. РњРѕРґСѓР»СЊ network (РЎРµС‚СЊ, РѕР±РЅР°СЂСѓР¶РµРЅРёРµ Рё РјСѓР»СЊС‚РёРїР»РµРєСЃРёСЂРѕРІР°РЅРёРµ)
add_rdp_module(rdp_network
    HEADERS
        include/rmt/network/tcp_transport.hpp
        include/rmt/network/lan_discovery.hpp
        include/rmt/network/heartbeat.hpp
        include/rmt/network/multiplexer.hpp
    SOURCES
        src/network/tcp_transport.cpp
        src/network/lan_discovery.cpp
        src/network/heartbeat.cpp
        src/network/multiplexer.cpp
    DEPS rdp_common rdp_crypto
    SYS_LIBS ws2_32 iphlpapi
)

# 4. РњРѕРґСѓР»СЊ video (Р—Р°С…РІР°С‚, РєРѕРґРёСЂРѕРІР°РЅРёРµ Рё СЂРµРЅРґРµСЂРёРЅРі СЌРєСЂР°РЅР°)
add_rdp_module(rdp_video
    HEADERS
        include/rmt/video/dxgi_capturer.hpp
        include/rmt/video/tile_encoder.hpp
        include/rmt/video/gpu_renderer.hpp
        include/rmt/video/rate_controller.hpp
    SOURCES
        src/video/dxgi_capturer.cpp
        src/video/tile_encoder.cpp
        src/video/gpu_renderer.cpp
        src/video/rate_controller.cpp
    DEPS rdp_common zstd::libzstd_static
    SYS_LIBS d3d11 dxgi d3dcompiler
)

# 5. РњРѕРґСѓР»СЊ audio (РџРµСЂРµРґР°С‡Р° Р·РІСѓРєР°)
add_rdp_module(rdp_audio
    HEADERS
        include/rmt/audio/wasapi_capturer.hpp
        include/rmt/audio/wasapi_player.hpp
    SOURCES
        src/audio/wasapi_capturer.cpp
        src/audio/wasapi_player.cpp
    DEPS rdp_common Opus::opus
    SYS_LIBS ole32 mmdevapi avrt
)

# 6. РњРѕРґСѓР»СЊ input (РЈРїСЂР°РІР»РµРЅРёРµ РІРІРѕРґРѕРј Рё Р±СѓС„РµСЂ РѕР±РјРµРЅР°)
add_rdp_module(rdp_input
    HEADERS
        include/rmt/input/master_capture.hpp
        include/rmt/input/sys_key_hook.hpp
        include/rmt/input/host_injector.hpp
        include/rmt/input/clipboard_sync.hpp
    SOURCES
        src/input/master_capture.cpp
        src/input/sys_key_hook.cpp
        src/input/host_injector.cpp
        src/input/clipboard_sync.cpp
    DEPS rdp_common
    SYS_LIBS user32 shell32
)

# 7. РњРѕРґСѓР»СЊ shell (РЈРґР°Р»С‘РЅРЅС‹Р№ С‚РµСЂРјРёРЅР°Р»)
add_rdp_module(rdp_shell
    HEADERS
        include/rmt/shell/conpty_session.hpp
        include/rmt/shell/stream_worker.hpp
        include/rmt/shell/ansi_parser.hpp
    SOURCES
        src/shell/conpty_session.cpp
        src/shell/stream_worker.cpp
        src/shell/ansi_parser.cpp
    DEPS rdp_common
    SYS_LIBS kernel32
)

# 8. РњРѕРґСѓР»СЊ fs (Р¤Р°Р№Р»РѕРІС‹Р№ РјРµРЅРµРґР¶РµСЂ Рё РїРµСЂРµРґР°С‡Р° С„Р°Р№Р»РѕРІ)
add_rdp_module(rdp_fs
    HEADERS
        include/rmt/fs/host_fs_provider.hpp
        include/rmt/fs/transfer_engine.hpp
        include/rmt/fs/integrity_verifier.hpp
    SOURCES
        src/fs/host_fs_provider.cpp
        src/fs/transfer_engine.cpp
        src/fs/integrity_verifier.cpp
    DEPS rdp_common OpenSSL::Crypto
    SYS_LIBS kernel32 shell32
)

# 9. РњРѕРґСѓР»СЊ app (РћСЂРєРµСЃС‚СЂР°С†РёСЏ Рё РіСЂР°С„РёС‡РµСЃРєРёР№ РёРЅС‚РµСЂС„РµР№СЃ)
add_executable(${PROJECT_NAME} WIN32
    include/rmt/app/orchestrator.hpp
    include/rmt/app/startup_menu.hpp
    include/rmt/app/main_window.hpp
    include/rmt/app/console_window.hpp
    include/rmt/app/file_manager_window.hpp
    include/rmt/app/settings_window.hpp
    src/app/orchestrator.cpp
    src/app/startup_menu.cpp
    src/app/main_window.cpp
    src/app/console_window.cpp
    src/app/file_manager_window.cpp
    src/app/settings_window.cpp
    src/app/main.cpp
)

target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(${PROJECT_NAME} PRIVATE
    rdp_common
    rdp_crypto
    rdp_network
    rdp_video
    rdp_audio
    rdp_input
    rdp_shell
    rdp_fs
    imgui::imgui
    user32
    gdi32
    dwmapi
    comctl32
    shell32
    ole32
)

if(MSVC)
    target_link_options(${PROJECT_NAME} PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()

install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)
set(CPACK_PACKAGE_NAME "RemoteDesktopApp")
set(CPACK_PACKAGE_VENDOR "RemoteControlCpp")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "RemoteDesktopApp")
set(CPACK_NSIS_DISPLAY_NAME "Remote Desktop & Control App")
set(CPACK_NSIS_PACKAGE_NAME "RemoteDesktopApp")
set(CPACK_PACKAGE_EXECUTABLES "RemoteDesktopApp" "Remote Desktop & Control App")
include(CPack)


