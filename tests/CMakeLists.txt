add_executable(rdp_tests
    test_runner.cpp
)

target_include_directories(rdp_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
)

target_link_libraries(rdp_tests PRIVATE
    rdp_common
    rdp_crypto
    rdp_network
    rdp_video
    rdp_audio
    rdp_input
    rdp_shell
    rdp_fs
)

add_test(
    NAME RemoteDesktopAppUnitTests
    COMMAND rdp_tests "${CMAKE_BINARY_DIR}/test_reports"
)