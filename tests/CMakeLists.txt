set(JAM2_TEST_BIN_DIR "${CMAKE_BINARY_DIR}/tests")

# Imported CMake targets are directory scoped unless promoted globally. Tests
# are a sibling of app/, so resolve the Qt components they link directly.
find_package(Qt6 REQUIRED COMPONENTS Core Network Widgets Multimedia)

if(WIN32)
    set(JAM2_TEST_PUBLIC_EXECUTABLE
        "${JAM2_RELEASE_DIR}/jam2${CMAKE_EXECUTABLE_SUFFIX}")
elseif(APPLE)
    set(JAM2_TEST_PUBLIC_EXECUTABLE
        "${JAM2_RELEASE_DIR}/Jam2.app/Contents/MacOS/jam2")
endif()

function(jam2_configure_test_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${JAM2_TEST_BIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${JAM2_TEST_BIN_DIR}"
    )
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# Focused ownership/recovery regressions; no physical device is opened.
add_executable(jam2_device_recovery_tests EXCLUDE_FROM_ALL unit/core/AudioDeviceRecoveryTests.cpp)
target_link_libraries(jam2_device_recovery_tests PRIVATE jam2_core)
jam2_configure_test_target(jam2_device_recovery_tests)
add_test(NAME jam2_device_recovery_healthy COMMAND $<TARGET_FILE:jam2_device_recovery_tests>)
add_test(NAME jam2_device_recovery_unplug COMMAND $<TARGET_FILE:jam2_device_recovery_tests> --unplug)
add_test(NAME jam2_device_recovery_long_unplug COMMAND $<TARGET_FILE:jam2_device_recovery_tests> --long-unplug)
add_test(NAME jam2_device_recovery_small_blocks COMMAND $<TARGET_FILE:jam2_device_recovery_tests> --small-blocks)
add_test(NAME jam2_device_recovery_slow_driver COMMAND $<TARGET_FILE:jam2_device_recovery_tests> --slow-driver)
set_tests_properties(jam2_device_recovery_healthy jam2_device_recovery_unplug PROPERTIES LABELS "unit;core;route-recovery;secondary-input" TIMEOUT 20)
set_tests_properties(jam2_device_recovery_long_unplug PROPERTIES LABELS "unit;core;route-recovery;secondary-input" TIMEOUT 45)
set_tests_properties(jam2_device_recovery_small_blocks PROPERTIES LABELS "unit;core;route-recovery;secondary-input" TIMEOUT 20)
set_tests_properties(jam2_device_recovery_slow_driver PROPERTIES LABELS "unit;core;route-recovery;secondary-input" TIMEOUT 20)
add_custom_target(jam2_tests_recovery DEPENDS jam2_device_recovery_tests)

add_executable(jam2_bootstrap_wire_tests EXCLUDE_FROM_ALL
    unit/application/BootstrapWireTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp")
jam2_configure_test_target(jam2_bootstrap_wire_tests)
target_include_directories(jam2_bootstrap_wire_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_bootstrap_wire_tests PRIVATE jam2_core jam2_control_wire Qt6::Core Qt6::Network)
add_test(NAME jam2_bootstrap_wire_units COMMAND $<TARGET_FILE:jam2_bootstrap_wire_tests> "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/rendezvous-v2.tsv")
set_tests_properties(jam2_bootstrap_wire_units PROPERTIES LABELS "unit;application;network;udp-multiplex;security" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_bootstrap_wire_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

set(JAM2_RENDEZVOUS_TEST_ENDPOINT "" CACHE STRING "Optional host:port of a running binary rendezvous server (including Docker)")
if(JAM2_RENDEZVOUS_TEST_ENDPOINT)
    if(NOT JAM2_RENDEZVOUS_TEST_ENDPOINT MATCHES "^[^:]+:[0-9]+$")
        message(FATAL_ERROR "JAM2_RENDEZVOUS_TEST_ENDPOINT must be IPv4:port")
    endif()
    string(REPLACE ":" ";" rendezvous_endpoint "${JAM2_RENDEZVOUS_TEST_ENDPOINT}")
    list(GET rendezvous_endpoint 0 rendezvous_host)
    list(GET rendezvous_endpoint 1 rendezvous_port)
    add_executable(jam2_rendezvous_server_wire_tests EXCLUDE_FROM_ALL
        integration/network/RendezvousServerWireTests.cpp
        "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
    jam2_configure_test_target(jam2_rendezvous_server_wire_tests)
    target_include_directories(jam2_rendezvous_server_wire_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
    target_link_libraries(jam2_rendezvous_server_wire_tests PRIVATE Qt6::Core Qt6::Network)
    add_test(NAME jam2_rendezvous_server_wire_integration COMMAND $<TARGET_FILE:jam2_rendezvous_server_wire_tests> "${rendezvous_host}" "${rendezvous_port}")
    set_tests_properties(jam2_rendezvous_server_wire_integration PROPERTIES LABELS "integration;application;network;four-peer;udp-multiplex;security" TIMEOUT 60 RUN_SERIAL TRUE)
    if(WIN32)
        set_tests_properties(jam2_rendezvous_server_wire_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()

add_executable(jam2_peer_name_tests EXCLUDE_FROM_ALL unit/application/PeerNameTests.cpp)
jam2_configure_test_target(jam2_peer_name_tests)
target_include_directories(jam2_peer_name_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_peer_name_tests PRIVATE Qt6::Core)
add_test(NAME jam2_peer_name_units COMMAND $<TARGET_FILE:jam2_peer_name_tests>)
set_tests_properties(jam2_peer_name_units PROPERTIES LABELS "unit;application;network;identity" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_peer_name_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_peer_bootstrap_tests EXCLUDE_FROM_ALL unit/application/PeerBootstrapTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_peer_bootstrap_tests)
target_include_directories(jam2_peer_bootstrap_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_peer_bootstrap_tests PRIVATE jam2_core Qt6::Core Qt6::Network)
add_test(NAME jam2_peer_bootstrap_units COMMAND $<TARGET_FILE:jam2_peer_bootstrap_tests>)
set_tests_properties(jam2_peer_bootstrap_units PROPERTIES LABELS "unit;application;network;four-peer;udp-multiplex" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_peer_bootstrap_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_udp_direct_four_peer_tests EXCLUDE_FROM_ALL integration/network/UdpDirectFourPeerTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/UdpMultiplexTransport.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_udp_direct_four_peer_tests)
target_include_directories(jam2_udp_direct_four_peer_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_udp_direct_four_peer_tests PRIVATE jam2_core jam2_control_wire Qt6::Core Qt6::Network)
add_test(NAME jam2_udp_direct_four_peer_integration COMMAND $<TARGET_FILE:jam2_udp_direct_four_peer_tests>)
add_test(NAME jam2_udp_stun_four_peer_integration COMMAND $<TARGET_FILE:jam2_udp_direct_four_peer_tests> --stun)
set_tests_properties(jam2_udp_direct_four_peer_integration jam2_udp_stun_four_peer_integration PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;identity;network-impairment" TIMEOUT 75 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_udp_direct_four_peer_integration jam2_udp_stun_four_peer_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_multiplex_session_lifecycle_tests EXCLUDE_FROM_ALL
    integration/application/MultiplexSessionLifecycleTests.cpp
    integration/application/NetworkIngressRuntimeTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/SharedSessionController.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlMessageValidation.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ApplicationRuntime.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/NetworkRuntime.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliStats.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliOptions.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliRecordingSupervisor.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/RuntimeHost.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpMultiplexTransport.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ListeningToolsController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp")
jam2_configure_test_target(jam2_multiplex_session_lifecycle_tests)
target_include_directories(jam2_multiplex_session_lifecycle_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_SOURCE_DIR}/app/gui" "${CMAKE_SOURCE_DIR}/app/cli")
target_link_libraries(jam2_multiplex_session_lifecycle_tests PRIVATE jam2_core jam2_jam_sync jam2_control_wire Qt6::Core Qt6::Network)
add_test(NAME jam2_multiplex_four_session_lifecycle_integration COMMAND $<TARGET_FILE:jam2_multiplex_session_lifecycle_tests>)
set_tests_properties(jam2_multiplex_four_session_lifecycle_integration PROPERTIES LABELS "integration;application;network;four-peer;udp-multiplex;identity" TIMEOUT 75 RUN_SERIAL TRUE)
if(JAM2_RENDEZVOUS_TEST_SERVER AND EXISTS "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_four_udp_paths_runtime COMMAND $<TARGET_FILE:jam2_multiplex_session_lifecycle_tests>
        --udp-paths-runtime "${JAM2_RENDEZVOUS_TEST_SERVER}" "${CMAKE_SOURCE_DIR}/artifacts/udp-paths-native")
    set_tests_properties(jam2_four_udp_paths_runtime PROPERTIES
        LABELS "integration;application;network;four-peer;udp-multiplex;delivery" TIMEOUT 150 RUN_SERIAL TRUE)
    add_test(NAME jam2_four_capture_wake_runtime COMMAND $<TARGET_FILE:jam2_multiplex_session_lifecycle_tests>
        --capture-wake-runtime "${JAM2_RENDEZVOUS_TEST_SERVER}" "${CMAKE_SOURCE_DIR}/artifacts/capture-wake-native")
    set_tests_properties(jam2_four_capture_wake_runtime PROPERTIES
        LABELS "integration;application;network;four-peer;udp-multiplex;delivery" TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(NAME jam2_four_ingress_runtime_investigation COMMAND $<TARGET_FILE:jam2_multiplex_session_lifecycle_tests>
        --ingress-runtime "${JAM2_RENDEZVOUS_TEST_SERVER}" "${CMAKE_SOURCE_DIR}/artifacts/network-ingress-native")
    set_tests_properties(jam2_four_ingress_runtime_investigation PROPERTIES
        LABELS "integration;application;network;four-peer;udp-multiplex;performance;delivery" TIMEOUT 480 RUN_SERIAL TRUE)
    if(WIN32)
        set_tests_properties(jam2_four_udp_paths_runtime PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        set_tests_properties(jam2_four_capture_wake_runtime PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        set_tests_properties(jam2_four_ingress_runtime_investigation PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()
if(WIN32)
    target_link_libraries(jam2_multiplex_session_lifecycle_tests PRIVATE Avrt Winmm)
    set_tests_properties(jam2_multiplex_four_session_lifecycle_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_application_update_tests EXCLUDE_FROM_ALL
    unit/gui/ApplicationUpdateTests.cpp "${CMAKE_SOURCE_DIR}/app/gui/UpdateDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/UpdateUi.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp")
jam2_configure_test_target(jam2_application_update_tests)
target_include_directories(jam2_application_update_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_application_update_tests PRIVATE jam2_update Qt6::Widgets)
add_test(NAME jam2_application_update_units COMMAND $<TARGET_FILE:jam2_application_update_tests>)
set_tests_properties(jam2_application_update_units PROPERTIES
    LABELS "unit;gui;updater" TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_application_update_units PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_updater_restart_tests EXCLUDE_FROM_ALL unit/updater/UpdaterRestartTests.cpp)
jam2_configure_test_target(jam2_updater_restart_tests)
target_link_libraries(jam2_updater_restart_tests PRIVATE jam2_update)
add_test(NAME jam2_updater_restart_units COMMAND $<TARGET_FILE:jam2_updater_restart_tests>
    "${CMAKE_BINARY_DIR}/test-artifacts")
set_tests_properties(jam2_updater_restart_units PROPERTIES LABELS "unit;updater" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_updater_restart_units PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_updater_tests EXCLUDE_FROM_ALL unit/updater/UpdaterTests.cpp)
jam2_configure_test_target(jam2_updater_tests)
target_link_libraries(jam2_updater_tests PRIVATE jam2_update jam2_miniz)
add_dependencies(jam2_updater_tests jam2)
add_test(NAME jam2_updater_units COMMAND $<TARGET_FILE:jam2_updater_tests>
    "${CMAKE_BINARY_DIR}/test-artifacts" "${JAM2_RELEASE_DIR}")
set_tests_properties(jam2_updater_units PROPERTIES LABELS "unit;updater;build;release" TIMEOUT 90)
if(WIN32)
    set_tests_properties(jam2_updater_units PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_application_paths_tests EXCLUDE_FROM_ALL unit/application/ApplicationPathsTests.cpp)
jam2_configure_test_target(jam2_application_paths_tests)
target_include_directories(jam2_application_paths_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_application_paths_tests PRIVATE Qt6::Core)
add_test(NAME jam2_application_paths_units COMMAND $<TARGET_FILE:jam2_application_paths_tests>)
set_tests_properties(jam2_application_paths_units PROPERTIES LABELS "unit;application;storage" TIMEOUT 15)
if(WIN32)
    set_tests_properties(jam2_application_paths_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_release_build_configuration_tests EXCLUDE_FROM_ALL
    unit/build/ReleaseBuildConfigurationTests.cpp)
jam2_configure_test_target(jam2_release_build_configuration_tests)
target_link_libraries(jam2_release_build_configuration_tests PRIVATE Qt6::Core)
if(APPLE)
    add_dependencies(jam2_release_build_configuration_tests jam2)
endif()
add_test(NAME jam2_release_build_configuration_units
    COMMAND $<TARGET_FILE:jam2_release_build_configuration_tests>
        "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}/CMakeCache.txt"
        "${PROJECT_SOURCE_DIR}" "${CMAKE_GENERATOR}"
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_release_build_configuration_units PROPERTIES
    LABELS "unit;build" TIMEOUT 60)
if(WIN32)
    set_tests_properties(jam2_release_build_configuration_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_release_packaging_tests EXCLUDE_FROM_ALL
    unit/build/ReleasePackagingTests.cpp)
jam2_configure_test_target(jam2_release_packaging_tests)
target_link_libraries(jam2_release_packaging_tests PRIVATE Qt6::Core)
if(APPLE)
    target_link_libraries(jam2_release_packaging_tests PRIVATE jam2_update)
endif()
add_dependencies(jam2_release_packaging_tests jam2)
add_test(NAME jam2_release_packaging_units
    COMMAND $<TARGET_FILE:jam2_release_packaging_tests>
        "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}/release-package.cmake"
        "${CMAKE_SOURCE_DIR}/tools/release/PackageRelease.cmake"
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${PROJECT_VERSION}")
set_tests_properties(jam2_release_packaging_units PROPERTIES LABELS "unit;build;release" TIMEOUT 180)
if(APPLE AND NOT ("arm64" IN_LIST CMAKE_OSX_ARCHITECTURES AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES))
    # Ordinary native Mac development builds do not satisfy the universal ZIP contract.
    set_tests_properties(jam2_release_packaging_units PROPERTIES DISABLED TRUE)
endif()
if(WIN32)
    set_tests_properties(jam2_release_packaging_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_mac_release_signing_tests EXCLUDE_FROM_ALL
    unit/build/MacReleaseSigningTests.cpp)
jam2_configure_test_target(jam2_mac_release_signing_tests)
target_link_libraries(jam2_mac_release_signing_tests PRIVATE Qt6::Core)
add_test(NAME jam2_mac_release_signing_units
    COMMAND $<TARGET_FILE:jam2_mac_release_signing_tests>
        "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/build-release.sh"
        "${CMAKE_SOURCE_DIR}/tools/release/PackageRelease.cmake"
        "${CMAKE_BINARY_DIR}/test-artifacts")
set_tests_properties(jam2_mac_release_signing_units PROPERTIES
    LABELS "unit;build;release" TIMEOUT 90)
if(WIN32)
    set_tests_properties(jam2_mac_release_signing_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

if(APPLE)
    add_executable(jam2_release_publication_tests EXCLUDE_FROM_ALL unit/build/ReleasePublicationTests.cpp)
    jam2_configure_test_target(jam2_release_publication_tests)
    target_link_libraries(jam2_release_publication_tests PRIVATE Qt6::Core)
    add_test(NAME jam2_release_publication_units COMMAND $<TARGET_FILE:jam2_release_publication_tests>
        "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/tools/release/PublishRelease.cmake" "${CMAKE_BINARY_DIR}/test-artifacts")
    set_tests_properties(jam2_release_publication_units PROPERTIES LABELS "unit;build;release" TIMEOUT 60)

    add_executable(jam2_mac_installer_package_tests EXCLUDE_FROM_ALL unit/updater/MacInstallerPackageTests.cpp)
    jam2_configure_test_target(jam2_mac_installer_package_tests)
    target_link_libraries(jam2_mac_installer_package_tests PRIVATE jam2_update)
    add_dependencies(jam2_mac_installer_package_tests jam2)
    add_test(NAME jam2_mac_installer_package_units COMMAND $<TARGET_FILE:jam2_mac_installer_package_tests>
        "${CMAKE_BINARY_DIR}/test-artifacts" "${JAM2_RELEASE_DIR}")
    set_tests_properties(jam2_mac_installer_package_units PROPERTIES LABELS "unit;updater;build" TIMEOUT 60)

    add_executable(jam2_mac_update_prerequisite_tests EXCLUDE_FROM_ALL
        unit/build/MacUpdatePrerequisiteTests.cpp)
    jam2_configure_test_target(jam2_mac_update_prerequisite_tests)
    target_link_libraries(jam2_mac_update_prerequisite_tests PRIVATE Qt6::Core)
    add_test(NAME jam2_mac_update_prerequisite_units
        COMMAND $<TARGET_FILE:jam2_mac_update_prerequisite_tests>
            "${CMAKE_SOURCE_DIR}/update.sh" "${CMAKE_BINARY_DIR}/test-artifacts")
    set_tests_properties(jam2_mac_update_prerequisite_units PROPERTIES
        LABELS "unit;build;updater" TIMEOUT 60)

    add_executable(jam2_mac_qt_tls_probe EXCLUDE_FROM_ALL
        "${CMAKE_SOURCE_DIR}/tools/macos/QtTlsProbe.cpp")
    jam2_configure_test_target(jam2_mac_qt_tls_probe)
    target_link_libraries(jam2_mac_qt_tls_probe PRIVATE Qt6::Core Qt6::Network)
    get_target_property(jam2_qmake Qt6::qmake IMPORTED_LOCATION)
    execute_process(COMMAND "${jam2_qmake}" -query QT_INSTALL_PLUGINS
        OUTPUT_VARIABLE jam2_qt_plugins OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    add_test(NAME jam2_mac_qt_tls_runtime_units
        COMMAND $<TARGET_FILE:jam2_mac_qt_tls_probe> "${jam2_qt_plugins}")
    add_test(NAME jam2_mac_qt_tls_missing_units
        COMMAND $<TARGET_FILE:jam2_mac_qt_tls_probe> "${CMAKE_CURRENT_BINARY_DIR}/missing-tls-plugins")
    set_tests_properties(jam2_mac_qt_tls_runtime_units jam2_mac_qt_tls_missing_units PROPERTIES
        LABELS "unit;build;updater" TIMEOUT 15)
    set_tests_properties(jam2_mac_qt_tls_missing_units PROPERTIES WILL_FAIL TRUE)

    add_executable(jam2_mac_release_architecture_tests EXCLUDE_FROM_ALL
        unit/build/MacReleaseArchitectureTests.cpp)
    jam2_configure_test_target(jam2_mac_release_architecture_tests)
    target_link_libraries(jam2_mac_release_architecture_tests PRIVATE Qt6::Core)
    add_test(NAME jam2_mac_release_architecture_units
        COMMAND $<TARGET_FILE:jam2_mac_release_architecture_tests>
            "${CMAKE_COMMAND}" "${CMAKE_C_COMPILER}"
            "${CMAKE_SOURCE_DIR}/tools/release/VerifyMacArchitectures.cmake"
            "${CMAKE_BINARY_DIR}/test-artifacts")
    set_tests_properties(jam2_mac_release_architecture_units PROPERTIES
        LABELS "unit;build;release" TIMEOUT 60)
endif()

add_executable(jam2_audio_flow_interaction_tests EXCLUDE_FROM_ALL
    integration/network/AudioFlowInteractionTests.cpp)
jam2_configure_test_target(jam2_audio_flow_interaction_tests)
target_link_libraries(jam2_audio_flow_interaction_tests PRIVATE jam2_core)
foreach(experiment capture interruption clock wasapi wasapi-fast coalescing gap-learning callback-phases callback-runway asio-cadence bounded-jitter startup-recovery repeated-recovery large-recovery ingress-timing)
    add_test(NAME jam2_audio_flow_${experiment}
        COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> ${experiment})
    set_tests_properties(jam2_audio_flow_${experiment} PROPERTIES
        LABELS "integration;core;audio;network;performance"
        TIMEOUT 120)
endforeach()
set_property(TEST jam2_audio_flow_ingress-timing APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment")
set_property(TEST jam2_audio_flow_wasapi APPEND PROPERTY LABELS "wasapi;four-peer;fake-audio;network-impairment")
set_property(TEST jam2_audio_flow_wasapi-fast APPEND PROPERTY LABELS "wasapi;four-peer;fake-audio;network-impairment;recovery")
set_property(TEST jam2_audio_flow_interruption jam2_audio_flow_clock
    APPEND PROPERTY LABELS "four-peer")
set_property(TEST jam2_audio_flow_coalescing APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_gap-learning APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_callback-phases APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_callback-runway APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_asio-cadence APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_bounded-jitter APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery")
set_property(TEST jam2_audio_flow_startup-recovery APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery;startup;recovery")
set_property(TEST jam2_audio_flow_repeated-recovery APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery;recovery")
set_property(TEST jam2_audio_flow_large-recovery APPEND PROPERTY LABELS "four-peer;fake-audio;network-impairment;delivery;recovery")

add_executable(jam2_core_input_tests EXCLUDE_FROM_ALL
    unit/core/CoreInputTests.cpp)
jam2_configure_test_target(jam2_core_input_tests)
target_link_libraries(jam2_core_input_tests PRIVATE jam2_core)
add_test(NAME jam2_core_input_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests>)
set_tests_properties(jam2_core_input_units PROPERTIES
    LABELS "unit;core;network;performance;four-peer"
    TIMEOUT 30)
add_test(NAME jam2_core_low_skew_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --low-skew)
set_tests_properties(jam2_core_low_skew_units PROPERTIES
    LABELS "unit;core;audio;network;performance;four-peer"
    TIMEOUT 120)
add_test(NAME jam2_core_callback_runway_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --callback-runway)
add_test(NAME jam2_core_startup_padding_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --startup-padding)
add_test(NAME jam2_core_short_startup_gap_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --short-startup-gaps)
set_tests_properties(jam2_core_short_startup_gap_units PROPERTIES
    LABELS "unit;core;audio;network;four-peer;startup;recovery;delivery" TIMEOUT 60)
set_tests_properties(jam2_core_startup_padding_units PROPERTIES
    LABELS "unit;core;audio;network;startup;recovery;delivery" TIMEOUT 30)
add_test(NAME jam2_core_playback_recovery_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --playback-recovery)
set_tests_properties(jam2_core_playback_recovery_units PROPERTIES
    LABELS "unit;core;audio;network;performance;four-peer"
    TIMEOUT 120)
set_tests_properties(jam2_core_callback_runway_units PROPERTIES
    LABELS "unit;core;audio;network;performance;four-peer"
    TIMEOUT 120)
add_test(NAME jam2_core_release_return_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --release-return)
set_tests_properties(jam2_core_release_return_units PROPERTIES
    LABELS "unit;core;audio;network;performance;four-peer"
    TIMEOUT 60)
add_test(NAME jam2_core_recovery_accounting_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --recovery-accounting)
set_tests_properties(jam2_core_recovery_accounting_units PROPERTIES
    LABELS "unit;core;audio;network;performance;four-peer;delivery;recovery"
    TIMEOUT 30)

foreach(profile fast64 standard safe)
    add_test(NAME jam2_profile_${profile}_timing
        COMMAND $<TARGET_FILE:jam2_core_input_tests> --profile-${profile})
    set_tests_properties(jam2_profile_${profile}_timing PROPERTIES
        LABELS "unit;core;audio;network;performance;four-peer"
        TIMEOUT 120)
endforeach()

# Explicit PCM16 experiments reuse the maintained timing/Wi-Fi/session fixtures.
add_test(NAME jam2_standard_recovery_delivery
    COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> gap-hold-timers)
add_test(NAME jam2_standard_clock_delivery
    COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> clock-alias-investigation)
add_test(NAME jam2_standard_gap_evidence_units
    COMMAND $<TARGET_FILE:jam2_core_input_tests> --gap-learning-order)
set_tests_properties(jam2_standard_recovery_delivery jam2_standard_clock_delivery
    jam2_standard_gap_evidence_units PROPERTIES
    LABELS "core;audio;network;four-peer;fake-audio;network-impairment;delivery;standard"
    TIMEOUT 900)
# These values never alter production presets or saved GUI defaults.
# Enable only for explicit comparison runs: set JAM2_PROFILE_COMPARISON=1 before compile.cmd.
if("$ENV{JAM2_PROFILE_COMPARISON}" STREQUAL "1")
    add_test(NAME jam2_profile_gap_hold_timers
        COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> gap-hold-timers)
    set_tests_properties(jam2_profile_gap_hold_timers PROPERTIES
        LABELS "experiment;core;audio;network;four-peer;fake-audio;network-impairment;recovery-hold"
        TIMEOUT 900)
    add_test(NAME jam2_profile_gap_trigger_thresholds
        COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> gap-trigger-thresholds)
    set_tests_properties(jam2_profile_gap_trigger_thresholds PROPERTIES
        LABELS "experiment;core;audio;network;four-peer;fake-audio;network-impairment;trigger-thresholds"
        TIMEOUT 900)
    add_test(NAME jam2_profile_gap_order_investigation
        COMMAND $<TARGET_FILE:jam2_core_input_tests> --gap-learning-order)
    add_test(NAME jam2_profile_gap_delivery_investigation
        COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> gap-delivery-investigation)
    add_test(NAME jam2_profile_clock_alias_investigation
        COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> clock-alias-investigation)
    set_tests_properties(jam2_profile_gap_order_investigation jam2_profile_gap_delivery_investigation
        jam2_profile_clock_alias_investigation PROPERTIES
        LABELS "experiment;core;audio;network;four-peer;fake-audio;network-impairment;gap-investigation"
        TIMEOUT 600)
    add_test(NAME jam2_profile_comparison_wifi_diagnostics
        COMMAND $<TARGET_FILE:jam2_core_input_tests> --compare-wifi-diagnostics)
    set_tests_properties(jam2_profile_comparison_wifi_diagnostics PROPERTIES
        LABELS "experiment;core;audio;network;four-peer;fake-audio;network-impairment;profile-comparison"
        TIMEOUT 120)
    foreach(profile fast moderate safe candidate fast128-control)
        add_test(NAME jam2_profile_comparison_${profile}
            COMMAND $<TARGET_FILE:jam2_core_input_tests> --compare-profile-${profile})
        add_test(NAME jam2_profile_comparison_${profile}_network
            COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> compare-profile-${profile})
        set_tests_properties(jam2_profile_comparison_${profile} jam2_profile_comparison_${profile}_network
            PROPERTIES LABELS "experiment;core;audio;network;four-peer;fake-audio;network-impairment;profile-comparison"
            TIMEOUT 600)
    endforeach()
endif()

add_executable(jam2_udp_control_transport_tests EXCLUDE_FROM_ALL
    unit/application/UdpControlTransportTests.cpp
    unit/application/UdpEfficiencyTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpMultiplexTransport.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_udp_control_transport_tests)
target_include_directories(jam2_udp_control_transport_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_udp_control_transport_tests PRIVATE jam2_asset_transfer jam2_core jam2_control_wire Qt6::Core Qt6::Network)
add_test(NAME jam2_udp_control_transport_units COMMAND $<TARGET_FILE:jam2_udp_control_transport_tests>)
add_executable(jam2_udp_handler_performance_tests EXCLUDE_FROM_ALL
    unit/application/UdpHandlerPerformance.cpp
    "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_udp_handler_performance_tests)
target_include_directories(jam2_udp_handler_performance_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_udp_handler_performance_tests PRIVATE jam2_core Qt6::Core Qt6::Network)
add_test(NAME jam2_udp_handler_performance COMMAND $<TARGET_FILE:jam2_udp_handler_performance_tests>)
set_tests_properties(jam2_udp_handler_performance PROPERTIES LABELS "performance;application;network;udp-multiplex" TIMEOUT 60)
if(WIN32)
    set_tests_properties(jam2_udp_handler_performance PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
set_tests_properties(jam2_udp_control_transport_units PROPERTIES
    LABELS "unit;application;network;udp-multiplex;shared-content" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_udp_control_transport_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_control_wire_tests EXCLUDE_FROM_ALL
    unit/application/ControlWireTests.cpp
    unit/application/ControlWireCoverageTests.cpp
    unit/application/ControlWireRefinements.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlMessageValidation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ListeningToolsController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/JamSyncDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp")
jam2_configure_test_target(jam2_control_wire_tests)
target_include_directories(jam2_control_wire_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_control_wire_tests PRIVATE jam2_control_wire jam2_core jam2_jam_sync Qt6::Widgets)
add_test(NAME jam2_control_wire_units COMMAND $<TARGET_FILE:jam2_control_wire_tests>)
add_test(NAME jam2_control_wire_performance COMMAND $<TARGET_FILE:jam2_control_wire_tests> --performance)
set_tests_properties(jam2_control_wire_units PROPERTIES LABELS "unit;application;network;udp-multiplex;shared-content" TIMEOUT 30)
set_tests_properties(jam2_control_wire_performance PROPERTIES LABELS "performance;network;udp-multiplex" TIMEOUT 60)
if(WIN32)
    set_tests_properties(jam2_control_wire_units jam2_control_wire_performance PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_udp_multiplex_tests EXCLUDE_FROM_ALL
    unit/core/UdpMultiplexTests.cpp)
jam2_configure_test_target(jam2_udp_multiplex_tests)
target_link_libraries(jam2_udp_multiplex_tests PRIVATE jam2_core)
add_test(NAME jam2_udp_multiplex_units COMMAND $<TARGET_FILE:jam2_udp_multiplex_tests>)
set_tests_properties(jam2_udp_multiplex_units PROPERTIES
    LABELS "unit;core;network;udp-multiplex"
    TIMEOUT 30)
add_test(NAME jam2_udp_receive_wait_performance COMMAND $<TARGET_FILE:jam2_udp_multiplex_tests> --wait-performance)
set_tests_properties(jam2_udp_receive_wait_performance PROPERTIES LABELS "performance;core;network;udp-multiplex" TIMEOUT 60)

add_executable(jam2_core_boundary_tests EXCLUDE_FROM_ALL
    unit/core/CoreBoundaryTests.cpp)
jam2_configure_test_target(jam2_core_boundary_tests)
target_link_libraries(jam2_core_boundary_tests PRIVATE jam2_core)
add_test(NAME jam2_core_boundary_units
    COMMAND $<TARGET_FILE:jam2_core_boundary_tests>)
add_executable(jam2_peer_drift_delay_step_tests EXCLUDE_FROM_ALL unit/core/PeerDriftDelayStepTests.cpp)
jam2_configure_test_target(jam2_peer_drift_delay_step_tests)
target_link_libraries(jam2_peer_drift_delay_step_tests PRIVATE jam2_core)
add_test(NAME jam2_peer_drift_delay_step_units COMMAND $<TARGET_FILE:jam2_peer_drift_delay_step_tests>)
add_executable(jam2_receive_budget_tests EXCLUDE_FROM_ALL unit/core/ReceiveBudgetTests.cpp)
jam2_configure_test_target(jam2_receive_budget_tests)
target_link_libraries(jam2_receive_budget_tests PRIVATE jam2_core)
add_test(NAME jam2_receive_budget_units COMMAND $<TARGET_FILE:jam2_receive_budget_tests>)
set_tests_properties(jam2_receive_budget_units PROPERTIES LABELS "unit;core;network;four-peer;delivery" TIMEOUT 15)
add_executable(jam2_udp_receive_timing_tests EXCLUDE_FROM_ALL unit/core/UdpReceiveTimingTests.cpp)
add_executable(jam2_udp_backend_tests EXCLUDE_FROM_ALL unit/core/UdpBackendTests.cpp)
if(APPLE)
    add_executable(jam2_macos_socket_wait_tests EXCLUDE_FROM_ALL unit/core/MacSocketWaitTests.cpp)
    jam2_configure_test_target(jam2_macos_socket_wait_tests)
    target_link_libraries(jam2_macos_socket_wait_tests PRIVATE jam2_core)
    add_test(NAME jam2_macos_socket_wait_units COMMAND $<TARGET_FILE:jam2_macos_socket_wait_tests>)
    add_test(NAME jam2_macos_socket_wait_timing COMMAND $<TARGET_FILE:jam2_macos_socket_wait_tests> --measure)
    set_tests_properties(jam2_macos_socket_wait_units jam2_macos_socket_wait_timing PROPERTIES
        LABELS "unit;core;network;macos;udp-multiplex;delivery" TIMEOUT 30 RUN_SERIAL TRUE)
endif()
jam2_configure_test_target(jam2_udp_backend_tests)
target_link_libraries(jam2_udp_backend_tests PRIVATE jam2_core)
add_test(NAME jam2_udp_backend_units COMMAND $<TARGET_FILE:jam2_udp_backend_tests>)
set_tests_properties(jam2_udp_backend_units PROPERTIES LABELS "unit;core;network;udp-multiplex;delivery" TIMEOUT 30)
jam2_configure_test_target(jam2_udp_receive_timing_tests)
target_link_libraries(jam2_udp_receive_timing_tests PRIVATE jam2_core)
add_test(NAME jam2_udp_receive_timing_units COMMAND $<TARGET_FILE:jam2_udp_receive_timing_tests>)
set_tests_properties(jam2_udp_receive_timing_units PROPERTIES LABELS "unit;core;network;udp-multiplex;delivery" TIMEOUT 15)
add_executable(jam2_receive_diagnostics_tests EXCLUDE_FROM_ALL unit/core/ReceiveDiagnosticsTests.cpp)
jam2_configure_test_target(jam2_receive_diagnostics_tests)
target_link_libraries(jam2_receive_diagnostics_tests PRIVATE jam2_core)
add_test(NAME jam2_receive_diagnostics_units COMMAND $<TARGET_FILE:jam2_receive_diagnostics_tests>)
set_tests_properties(jam2_receive_diagnostics_units PROPERTIES LABELS "unit;core;network;udp-multiplex;delivery" TIMEOUT 15)
set_tests_properties(jam2_peer_drift_delay_step_units PROPERTIES LABELS "unit;core;audio;network;drift;delivery" TIMEOUT 30)
add_executable(jam2_peer_mixer_larger_prefix_tests EXCLUDE_FROM_ALL unit/core/PeerMixerLargerPrefixTests.cpp)
jam2_configure_test_target(jam2_peer_mixer_larger_prefix_tests)
target_link_libraries(jam2_peer_mixer_larger_prefix_tests PRIVATE jam2_core)
add_test(NAME jam2_peer_mixer_larger_prefix_units COMMAND $<TARGET_FILE:jam2_peer_mixer_larger_prefix_tests>)
set_tests_properties(jam2_peer_mixer_larger_prefix_units PROPERTIES LABELS "unit;core;audio;four-peer;delivery" TIMEOUT 30)
set_tests_properties(jam2_core_boundary_units PROPERTIES
    LABELS "unit;core;network"
    TIMEOUT 30)

add_executable(jam2_pcm16_wav_tests EXCLUDE_FROM_ALL
    unit/core/Pcm16WavTests.cpp)
jam2_configure_test_target(jam2_pcm16_wav_tests)
target_link_libraries(jam2_pcm16_wav_tests PRIVATE jam2_core)
add_test(NAME jam2_pcm16_wav_units
    COMMAND $<TARGET_FILE:jam2_pcm16_wav_tests>)
set_tests_properties(jam2_pcm16_wav_units PROPERTIES
    LABELS "unit;core;shared-content"
    TIMEOUT 30)

add_executable(jam2_audio_device_processing_tests EXCLUDE_FROM_ALL
    unit/core/AudioDeviceProcessingTests.cpp)
jam2_configure_test_target(jam2_audio_device_processing_tests)
target_link_libraries(jam2_audio_device_processing_tests PRIVATE jam2_core)
add_test(NAME jam2_audio_device_processing_units
    COMMAND $<TARGET_FILE:jam2_audio_device_processing_tests>)
set_tests_properties(jam2_audio_device_processing_units PROPERTIES
    LABELS "unit;core;audio;performance;metronome"
    TIMEOUT 30)

add_executable(jam2_peer_mixer_recovery_padding_tests EXCLUDE_FROM_ALL unit/core/PeerMixerRecoveryPaddingTests.cpp)
jam2_configure_test_target(jam2_peer_mixer_recovery_padding_tests)
target_link_libraries(jam2_peer_mixer_recovery_padding_tests PRIVATE jam2_core)
add_test(NAME jam2_peer_mixer_recovery_padding_units COMMAND $<TARGET_FILE:jam2_peer_mixer_recovery_padding_tests>)
set_tests_properties(jam2_peer_mixer_recovery_padding_units PROPERTIES
    LABELS "unit;core;audio;wasapi;four-peer;fake-audio;delivery;recovery" TIMEOUT 30)

add_executable(jam2_wasapi_processing_tests EXCLUDE_FROM_ALL unit/core/WasapiProcessingTests.cpp)
jam2_configure_test_target(jam2_wasapi_processing_tests)
target_link_libraries(jam2_wasapi_processing_tests PRIVATE jam2_core)
add_test(NAME jam2_wasapi_processing_units COMMAND $<TARGET_FILE:jam2_wasapi_processing_tests>)
set_tests_properties(jam2_wasapi_processing_units PROPERTIES
    LABELS "unit;core;audio;wasapi;four-peer;fake-audio" TIMEOUT 60)

add_executable(jam2_wasapi_capture_buffer_tests EXCLUDE_FROM_ALL integration/core/WasapiCaptureBufferExperiments.cpp)
jam2_configure_test_target(jam2_wasapi_capture_buffer_tests)
target_link_libraries(jam2_wasapi_capture_buffer_tests PRIVATE jam2_core)
add_test(NAME jam2_wasapi_capture_buffer_integration COMMAND $<TARGET_FILE:jam2_wasapi_capture_buffer_tests>
    "$ENV{JAM2_CAPTURE_BUFFER_ARTIFACT_ROOT}")
set_tests_properties(jam2_wasapi_capture_buffer_integration PROPERTIES
    LABELS "integration;core;audio;wasapi;four-peer;fake-audio;diagnostics" TIMEOUT 90)

if(APPLE)
    add_executable(jam2_coreaudio_recording_timing_tests EXCLUDE_FROM_ALL
        unit/core/CoreAudioRecordingTimingTests.cpp)
    jam2_configure_test_target(jam2_coreaudio_recording_timing_tests)
    target_link_libraries(jam2_coreaudio_recording_timing_tests PRIVATE jam2_core)
    add_test(NAME jam2_coreaudio_recording_timing_units
        COMMAND $<TARGET_FILE:jam2_coreaudio_recording_timing_tests>)
    set_tests_properties(jam2_coreaudio_recording_timing_units PROPERTIES
        LABELS "unit;core;audio;recording;wav;fake-audio" TIMEOUT 30)
endif()

add_executable(jam2_transport_timing_tests EXCLUDE_FROM_ALL
    unit/core/TransportTimingTests.cpp)
jam2_configure_test_target(jam2_transport_timing_tests)
target_link_libraries(jam2_transport_timing_tests PRIVATE jam2_core)
add_test(NAME jam2_transport_timing_units
    COMMAND $<TARGET_FILE:jam2_transport_timing_tests>)
add_executable(jam2_server_grid_beacon_simulation EXCLUDE_FROM_ALL
    integration/network/ServerGridBeaconSimulation.cpp "${CMAKE_SOURCE_DIR}/app/application/RuntimeHost.cpp")
jam2_configure_test_target(jam2_server_grid_beacon_simulation)
target_include_directories(jam2_server_grid_beacon_simulation PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_server_grid_beacon_simulation PRIVATE jam2_core)
add_test(NAME jam2_server_grid_beacon_accelerated COMMAND $<TARGET_FILE:jam2_server_grid_beacon_simulation>)
add_executable(jam2_server_grid_assignment_simulation EXCLUDE_FROM_ALL integration/network/ServerGridAssignmentSimulation.cpp)
jam2_configure_test_target(jam2_server_grid_assignment_simulation)
target_link_libraries(jam2_server_grid_assignment_simulation PRIVATE jam2_core)
add_test(NAME jam2_server_grid_assignment_accelerated COMMAND $<TARGET_FILE:jam2_server_grid_assignment_simulation>)
add_executable(jam2_grid_assignment_delivery_tests EXCLUDE_FROM_ALL unit/core/GridAssignmentDeliveryTests.cpp)
jam2_configure_test_target(jam2_grid_assignment_delivery_tests)
target_link_libraries(jam2_grid_assignment_delivery_tests PRIVATE jam2_core)
add_test(NAME jam2_grid_assignment_delivery_units COMMAND $<TARGET_FILE:jam2_grid_assignment_delivery_tests>)
set_tests_properties(jam2_grid_assignment_delivery_units PROPERTIES LABELS "unit;core;network;four-peer;udp-multiplex;metronome" TIMEOUT 30)
set_tests_properties(jam2_server_grid_assignment_accelerated PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;metronome;simulation;performance" TIMEOUT 90)
set_tests_properties(jam2_server_grid_beacon_accelerated PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;metronome;simulation;performance" TIMEOUT 90)
set_tests_properties(jam2_transport_timing_units PROPERTIES
    LABELS "unit;core;performance;metronome;transport"
    TIMEOUT 30)

add_executable(jam2_cli_boundary_tests EXCLUDE_FROM_ALL
    unit/application/CliBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/cli/CliDispatch.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliOptions.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliRecordingSupervisor.cpp"
    "${CMAKE_SOURCE_DIR}/app/cli/CliStats.cpp")
jam2_configure_test_target(jam2_cli_boundary_tests)
target_include_directories(jam2_cli_boundary_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/cli"
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_cli_boundary_tests PRIVATE jam2_core Qt6::Core)
add_dependencies(jam2_cli_boundary_tests jam2)
add_test(NAME jam2_cli_boundary_units
    COMMAND $<TARGET_FILE:jam2_cli_boundary_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_cli_boundary_units PROPERTIES
    LABELS "unit;application;cli"
    TIMEOUT 45)
if(WIN32)
    set_tests_properties(jam2_cli_boundary_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_output_recorder_tests EXCLUDE_FROM_ALL
    unit/core/OutputRecorderTests.cpp)
jam2_configure_test_target(jam2_output_recorder_tests)
target_link_libraries(jam2_output_recorder_tests PRIVATE jam2_core Qt6::Core)
add_test(NAME jam2_output_recorder_units
    COMMAND $<TARGET_FILE:jam2_output_recorder_tests>)
set_tests_properties(jam2_output_recorder_units PROPERTIES
    LABELS "unit;core;audio;recording;wav"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_output_recorder_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_application_boundary_tests EXCLUDE_FROM_ALL
    unit/application/ApplicationBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ApplicationRuntime.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/AutomationChannel.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/RuntimeHost.cpp")
jam2_configure_test_target(jam2_application_boundary_tests)
target_include_directories(jam2_application_boundary_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_application_boundary_tests PRIVATE jam2_core Qt6::Core)
add_test(NAME jam2_application_boundary_units
    COMMAND $<TARGET_FILE:jam2_application_boundary_tests>)
set_tests_properties(jam2_application_boundary_units PROPERTIES
    LABELS "unit;application;automation;network"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_application_boundary_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_debug_diagnostic_tests EXCLUDE_FROM_ALL
    unit/application/DebugDiagnosticTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/AssetChunkProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_debug_diagnostic_tests)
target_include_directories(jam2_debug_diagnostic_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_debug_diagnostic_tests PRIVATE jam2_control_wire jam2_core Qt6::Core)
add_dependencies(jam2_debug_diagnostic_tests jam2)
add_test(NAME jam2_debug_help_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" help)
set_tests_properties(jam2_debug_help_units PROPERTIES
    LABELS "unit;application;debug;network"
    TIMEOUT 40)
add_test(NAME jam2_debug_fuzz_rejected_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" fuzz-rejected)
set_tests_properties(jam2_debug_fuzz_rejected_units PROPERTIES
    LABELS "unit;application;debug;fuzz;network"
    TIMEOUT 70)
add_test(NAME jam2_debug_fuzz_accepted_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" fuzz-accepted)
set_tests_properties(jam2_debug_fuzz_accepted_units PROPERTIES
    LABELS "unit;application;debug;fuzz;network"
    TIMEOUT 60)
add_test(NAME jam2_debug_lifecycle_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" lifecycle)
set_tests_properties(jam2_debug_lifecycle_units PROPERTIES
    LABELS "unit;application;debug;network;lifecycle"
    TIMEOUT 20)
add_test(NAME jam2_music_corpus_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" corpus)
set_tests_properties(jam2_music_corpus_units PROPERTIES
    LABELS "unit;application;debug;jamtaster;gui"
    TIMEOUT 120)
if(WIN32)
    set_tests_properties(
        jam2_debug_help_units jam2_debug_fuzz_rejected_units
        jam2_debug_fuzz_accepted_units jam2_debug_lifecycle_units
        jam2_music_corpus_units
        PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_automation_contract_tests EXCLUDE_FROM_ALL
    unit/application/AutomationContractTests.cpp)
jam2_configure_test_target(jam2_automation_contract_tests)
target_link_libraries(jam2_automation_contract_tests PRIVATE
    jam2_automation_contract Qt6::Core)
add_test(NAME jam2_automation_contract_units
    COMMAND $<TARGET_FILE:jam2_automation_contract_tests>)
set_tests_properties(jam2_automation_contract_units PROPERTIES
    LABELS "unit;application;automation"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_automation_contract_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_worker_entrypoint_tests EXCLUDE_FROM_ALL
    unit/application/WorkerEntrypointTests.cpp)
jam2_configure_test_target(jam2_worker_entrypoint_tests)
target_link_libraries(jam2_worker_entrypoint_tests PRIVATE
    Qt6::Core)
target_include_directories(jam2_worker_entrypoint_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
add_dependencies(jam2_worker_entrypoint_tests
    jamtaster_worker jam2_plugin_worker)
add_test(NAME jam2_worker_entrypoint_units
    COMMAND $<TARGET_FILE:jam2_worker_entrypoint_tests>
        $<TARGET_FILE:jamtaster_worker>
        $<TARGET_FILE:jam2_plugin_worker>)
set_tests_properties(jam2_worker_entrypoint_units PROPERTIES
    LABELS "unit;application;worker;plugin;jamtaster"
    TIMEOUT 45)
if(WIN32)
    set_tests_properties(jam2_worker_entrypoint_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:$<TARGET_FILE_DIR:jamtaster_onnxruntime>")
endif()

add_executable(jam2_jam_sync_policy_tests EXCLUDE_FROM_ALL
    unit/application/JamSyncPolicyTests.cpp)
jam2_configure_test_target(jam2_jam_sync_policy_tests)
target_link_libraries(jam2_jam_sync_policy_tests PRIVATE
    jam2_jam_sync Qt6::Core)
add_test(NAME jam2_jam_sync_policy_units
    COMMAND $<TARGET_FILE:jam2_jam_sync_policy_tests>)
set_tests_properties(jam2_jam_sync_policy_units PROPERTIES
    LABELS "unit;application;jam-sync"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_jam_sync_policy_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_midi_input_backend_tests EXCLUDE_FROM_ALL
    unit/application/MidiInputBackendTests.cpp)
jam2_configure_test_target(jam2_midi_input_backend_tests)
target_link_libraries(jam2_midi_input_backend_tests PRIVATE
    jam2_midi_input_backend)
add_test(NAME jam2_midi_input_backend_units
    COMMAND $<TARGET_FILE:jam2_midi_input_backend_tests>)
set_tests_properties(jam2_midi_input_backend_units PROPERTIES
    LABELS "unit;application;gui;midi"
    TIMEOUT 30)

add_executable(jam2_input_plugin_backend_tests EXCLUDE_FROM_ALL
    unit/application/InputPluginBackendTests.cpp)
jam2_configure_test_target(jam2_input_plugin_backend_tests)
target_link_libraries(jam2_input_plugin_backend_tests PRIVATE
    jam2_input_plugin_backend Qt6::Widgets)
add_test(NAME jam2_input_plugin_backend_units
    COMMAND $<TARGET_FILE:jam2_input_plugin_backend_tests>)
set_tests_properties(jam2_input_plugin_backend_units PROPERTIES
    LABELS "unit;application;gui;plugin"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_input_plugin_backend_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_looper_project_tests EXCLUDE_FROM_ALL
    unit/gui/LooperProjectTests.cpp)
jam2_configure_test_target(jam2_looper_project_tests)
target_link_libraries(jam2_looper_project_tests PRIVATE
    jam2_looper_model Qt6::Core)
add_test(NAME jam2_looper_project_units
    COMMAND $<TARGET_FILE:jam2_looper_project_tests>)
set_tests_properties(jam2_looper_project_units PROPERTIES
    LABELS "unit;gui;shared-content"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_looper_project_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_prepared_mix_lifecycle_tests EXCLUDE_FROM_ALL
    unit/gui/PreparedMixLifecycleTests.cpp)
jam2_configure_test_target(jam2_prepared_mix_lifecycle_tests)
target_link_libraries(jam2_prepared_mix_lifecycle_tests PRIVATE
    jam2_prepared_mix_lifecycle Qt6::Core)
add_test(NAME jam2_prepared_mix_lifecycle_units
    COMMAND $<TARGET_FILE:jam2_prepared_mix_lifecycle_tests>)
set_tests_properties(jam2_prepared_mix_lifecycle_units PROPERTIES
    LABELS "unit;gui;performance;shared-content;persistence"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_prepared_mix_lifecycle_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_prepared_mix_renderer_tests EXCLUDE_FROM_ALL
    unit/gui/PreparedMixRendererTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/PreparedMixRenderer.cpp")
jam2_configure_test_target(jam2_prepared_mix_renderer_tests)
target_include_directories(jam2_prepared_mix_renderer_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui"
    "${CMAKE_SOURCE_DIR}/libs/third_party")
target_link_libraries(jam2_prepared_mix_renderer_tests PRIVATE
    jam2_core jam2_looper_model Qt6::Core)
add_test(NAME jam2_prepared_mix_renderer_units
    COMMAND $<TARGET_FILE:jam2_prepared_mix_renderer_tests>)
set_tests_properties(jam2_prepared_mix_renderer_units PROPERTIES
    LABELS "unit;gui;audio;performance;shared-content;wav"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_prepared_mix_renderer_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_track_lane_removal_tests EXCLUDE_FROM_ALL
    unit/gui/TrackLaneRemovalTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/TrackLaneRemoval.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ProjectPersistenceCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp")
jam2_configure_test_target(jam2_track_lane_removal_tests)
target_link_libraries(jam2_track_lane_removal_tests PRIVATE jam2_looper_model Qt6::Widgets)
add_test(NAME jam2_track_lane_removal_units COMMAND $<TARGET_FILE:jam2_track_lane_removal_tests>)
set_tests_properties(jam2_track_lane_removal_units PROPERTIES LABELS "unit;gui;shared-content;wav" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_track_lane_removal_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_project_persistence_tests EXCLUDE_FROM_ALL
    unit/gui/ProjectPersistenceCoordinatorTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/ProjectPersistenceCoordinator.cpp")
jam2_configure_test_target(jam2_project_persistence_tests)
target_include_directories(jam2_project_persistence_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_project_persistence_tests PRIVATE Qt6::Core)
add_test(NAME jam2_project_persistence_units
    COMMAND $<TARGET_FILE:jam2_project_persistence_tests>)
set_tests_properties(jam2_project_persistence_units PROPERTIES
    LABELS "unit;gui;shared-content;persistence;wav"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_project_persistence_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_workspace_state_tests EXCLUDE_FROM_ALL
    unit/gui/WorkspaceStateTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/JamStorage.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/SharedTrackController.cpp")
jam2_configure_test_target(jam2_workspace_state_tests)
target_include_directories(jam2_workspace_state_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_workspace_state_tests PRIVATE
    jam2_looper_model Qt6::Core Qt6::Widgets)
add_test(NAME jam2_workspace_state_units
    COMMAND $<TARGET_FILE:jam2_workspace_state_tests>)
set_tests_properties(jam2_workspace_state_units PROPERTIES
    LABELS "unit;gui;shared-content;persistence;model"
    TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_workspace_state_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_gui_loopback_recorder_tests EXCLUDE_FROM_ALL
    unit/gui/GuiLoopbackRecorderTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/GuiLoopbackRecorder.cpp")
jam2_configure_test_target(jam2_gui_loopback_recorder_tests)
target_include_directories(jam2_gui_loopback_recorder_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_gui_loopback_recorder_tests PRIVATE
    jam2_core Qt6::Core)
if(WIN32)
    target_link_libraries(jam2_gui_loopback_recorder_tests PRIVATE ole32 propsys)
elseif(APPLE)
    target_link_libraries(jam2_gui_loopback_recorder_tests PRIVATE jam2_mac_loopback)
    target_sources(jam2_gui_loopback_recorder_tests PRIVATE unit/gui/MacLoopbackCaptureTests.cpp)
endif()
add_test(NAME jam2_gui_loopback_recorder_units
    COMMAND $<TARGET_FILE:jam2_gui_loopback_recorder_tests>)
set_tests_properties(jam2_gui_loopback_recorder_units PROPERTIES
    LABELS "unit;gui;audio;recording;performance;wav"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_gui_loopback_recorder_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_track_workspace_support_tests EXCLUDE_FROM_ALL
    unit/gui/TrackWorkspaceSupportTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/GuiLoopbackRecorder.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/LooperAssetMaterializer.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/TrackWorkspaceSupport.cpp")
jam2_configure_test_target(jam2_track_workspace_support_tests)
target_include_directories(jam2_track_workspace_support_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_track_workspace_support_tests PRIVATE
    jam2_core jam2_looper_model Qt6::Core)
if(WIN32)
    target_link_libraries(jam2_track_workspace_support_tests PRIVATE ole32 propsys)
elseif(APPLE)
    target_link_libraries(jam2_track_workspace_support_tests PRIVATE jam2_mac_loopback)
endif()
add_test(NAME jam2_track_workspace_support_units
    COMMAND $<TARGET_FILE:jam2_track_workspace_support_tests>)
set_tests_properties(jam2_track_workspace_support_units PROPERTIES
    LABELS "unit;gui;shared-content;wav;performance"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_track_workspace_support_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_track_recording_workflow_tests EXCLUDE_FROM_ALL
    unit/gui/TrackRecordingWorkflowTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/TrackRecordingWorkflow.cpp")
jam2_configure_test_target(jam2_track_recording_workflow_tests)
target_include_directories(jam2_track_recording_workflow_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_track_recording_workflow_tests PRIVATE
    jam2_core Qt6::Core)
add_test(NAME jam2_track_recording_workflow_units
    COMMAND $<TARGET_FILE:jam2_track_recording_workflow_tests>)
set_tests_properties(jam2_track_recording_workflow_units PROPERTIES
    LABELS "unit;gui;audio;recording;performance;transport"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_track_recording_workflow_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_metronome_transport_controller_tests EXCLUDE_FROM_ALL
    unit/gui/MetronomeTransportControllerTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/MetronomeTransportController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PlaybackGrid.cpp")
jam2_configure_test_target(jam2_metronome_transport_controller_tests)
target_include_directories(jam2_metronome_transport_controller_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_metronome_transport_controller_tests PRIVATE
    jam2_core Qt6::Core)
add_test(NAME jam2_metronome_transport_controller_units
    COMMAND $<TARGET_FILE:jam2_metronome_transport_controller_tests>)
set_tests_properties(jam2_metronome_transport_controller_units PROPERTIES
    LABELS "unit;gui;metronome;epoch;transport;performance"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_metronome_transport_controller_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_listening_tools_tests EXCLUDE_FROM_ALL
    unit/gui/ListeningToolsControllerTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ControlMessageValidation.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ListeningToolsController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/JamSyncDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp")
jam2_configure_test_target(jam2_listening_tools_tests)
target_include_directories(jam2_listening_tools_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui" "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_listening_tools_tests PRIVATE jam2_core jam2_jam_sync Qt6::Widgets)
add_test(NAME jam2_listening_tools_units COMMAND $<TARGET_FILE:jam2_listening_tools_tests>)
set_tests_properties(jam2_listening_tools_units PROPERTIES
    LABELS "unit;gui;listening-tools;metronome;transport;network;four-peer"
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_listening_tools_units PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_shared_bank_launch_tests EXCLUDE_FROM_ALL
    unit/gui/SharedBankLaunchCoordinatorTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/SharedBankLaunchCoordinator.cpp")
jam2_configure_test_target(jam2_shared_bank_launch_tests)
target_include_directories(jam2_shared_bank_launch_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_shared_bank_launch_tests PRIVATE
    jam2_core Qt6::Core)
add_test(NAME jam2_shared_bank_launch_units
    COMMAND $<TARGET_FILE:jam2_shared_bank_launch_tests>)
set_tests_properties(jam2_shared_bank_launch_units PROPERTIES
    LABELS "unit;gui;network;performance;metronome;epoch;transport"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_shared_bank_launch_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_gui_model_boundary_tests EXCLUDE_FROM_ALL
    unit/gui/GuiModelBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/BeatGridModel.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/MixerStatsViewModel.cpp")
jam2_configure_test_target(jam2_gui_model_boundary_tests)
target_include_directories(jam2_gui_model_boundary_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_gui_model_boundary_tests PRIVATE
    jam2_core Qt6::Core Qt6::Widgets)
add_test(NAME jam2_gui_model_boundary_units
    COMMAND $<TARGET_FILE:jam2_gui_model_boundary_tests>)
set_tests_properties(jam2_gui_model_boundary_units PROPERTIES
    LABELS "unit;gui;model"
    TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_gui_model_boundary_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_gui_widget_boundary_tests EXCLUDE_FROM_ALL
    unit/gui/GuiWidgetBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/SectionTimingDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ActionTileRow.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/IdeaHeaderRow.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/AudioDeviceUiSupport.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/BeatGridModel.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/BeatGridWidget.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ConnectionGuidance.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiInteractionPolicy.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/MusicTheory.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PerformanceWidgets.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/SessionStartupDialogs.cpp")
jam2_configure_test_target(jam2_gui_widget_boundary_tests)
target_include_directories(jam2_gui_widget_boundary_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_gui_widget_boundary_tests PRIVATE
    jam2_core Qt6::Core Qt6::Widgets)
qt_add_resources(jam2_gui_widget_boundary_tests "jam2_widget_performance_assets"
    PREFIX "/jam2/assets"
    BASE "${CMAKE_SOURCE_DIR}/assets"
    FILES "${CMAKE_SOURCE_DIR}/assets/performance-nebula-v1.png")
add_test(NAME jam2_gui_widget_boundary_units
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests>)
add_test(NAME jam2_local_engine_async_units
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --local-engine-async)
set_tests_properties(jam2_local_engine_async_units PROPERTIES
    LABELS "unit;gui;widget;audio;dialog;session-startup"
    TIMEOUT 15
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_local_engine_async_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
add_test(NAME jam2_looper_waveform_alignment_units
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --looper-waveform)
set_tests_properties(jam2_looper_waveform_alignment_units PROPERTIES
    LABELS "unit;gui;widget;audio"
    TIMEOUT 15
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
set_tests_properties(jam2_gui_widget_boundary_units PROPERTIES
    LABELS "unit;gui;widget;performance"
    TIMEOUT 45
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
add_test(NAME jam2_static_views_performance
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --static-views)
set_tests_properties(jam2_static_views_performance PROPERTIES
    LABELS "unit;gui;widget;performance" TIMEOUT 60 RUN_SERIAL TRUE)
add_test(NAME jam2_performance_background_units
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --performance-background)
add_test(NAME jam2_performance_background_hidpi_units
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --performance-background)
set_tests_properties(jam2_performance_background_units PROPERTIES
    LABELS "unit;gui;widget;performance" TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1")
set_tests_properties(jam2_performance_background_hidpi_units PROPERTIES
    LABELS "unit;gui;widget;performance" TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2")
add_test(NAME jam2_performance_rendering_performance
    COMMAND $<TARGET_FILE:jam2_gui_widget_boundary_tests> --performance-rendering)
set_tests_properties(jam2_performance_rendering_performance PROPERTIES
    LABELS "unit;gui;widget;performance" TIMEOUT 45 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_gui_widget_boundary_units jam2_looper_waveform_alignment_units
        jam2_static_views_performance jam2_performance_background_units
        jam2_performance_background_hidpi_units jam2_performance_rendering_performance PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_practice_idea_boundary_tests EXCLUDE_FROM_ALL
    unit/gui/PracticeIdeaBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/BeatGridModel.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/CuratedIdeaCatalog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/CuratedIdeaDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/MusicTheory.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PracticeIdeaController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PracticeIdeaDialogs.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PracticeIdeaGenerator.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PracticeReferenceRenderer.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ResearchDrumEngine.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ResearchDrumKit.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/StyleProfileCatalog.cpp"
    "${CMAKE_SOURCE_DIR}/app/Jam2Resources.qrc")
jam2_configure_test_target(jam2_practice_idea_boundary_tests)
set_target_properties(jam2_practice_idea_boundary_tests PROPERTIES AUTORCC ON)
file(GLOB JAM2_TEST_IDEA_PREVIEW_FILES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/app/gui/idea-previews/*.wav")
qt_add_resources(jam2_practice_idea_boundary_tests "jam2_test_idea_previews"
    PREFIX "/jam2/ideas/previews"
    BASE "${CMAKE_SOURCE_DIR}/app/gui/idea-previews"
    FILES ${JAM2_TEST_IDEA_PREVIEW_FILES})
target_include_directories(jam2_practice_idea_boundary_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_practice_idea_boundary_tests PRIVATE
    jam2_core jam2_daisysp_drums jam2_looper_model Qt6::Core Qt6::Widgets)
add_test(NAME jam2_practice_idea_boundary_units
    COMMAND $<TARGET_FILE:jam2_practice_idea_boundary_tests>)
add_test(NAME jam2_groove_library_meter_units
    COMMAND $<TARGET_FILE:jam2_practice_idea_boundary_tests> --meter-library)
set_tests_properties(jam2_groove_library_meter_units PROPERTIES
    LABELS "unit;gui;practice;audio;dialog;groove-library" TIMEOUT 120
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_groove_library_meter_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
set_tests_properties(jam2_practice_idea_boundary_units PROPERTIES
    LABELS "unit;gui;practice;audio;dialog"
    TIMEOUT 120
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_practice_idea_boundary_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_recording_calibration_tests EXCLUDE_FROM_ALL
    unit/gui/RecordingCalibrationTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/RecordingCalibrationController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/RecordingCalibrationDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/LaneRecordingDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/UserPreferences.cpp")
jam2_configure_test_target(jam2_recording_calibration_tests)
target_include_directories(jam2_recording_calibration_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_recording_calibration_tests PRIVATE jam2_core Qt6::Core Qt6::Widgets)
add_test(NAME jam2_recording_calibration_units COMMAND $<TARGET_FILE:jam2_recording_calibration_tests>)
set_tests_properties(jam2_recording_calibration_units PROPERTIES
    LABELS "unit;gui;audio;recording;persistence;plugin;dialog;fake-audio"
    TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_recording_calibration_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_user_preferences_tests EXCLUDE_FROM_ALL
    unit/gui/UserPreferencesTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/UserPreferences.cpp")
jam2_configure_test_target(jam2_user_preferences_tests)
target_include_directories(jam2_user_preferences_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_user_preferences_tests PRIVATE jam2_core Qt6::Core)
add_test(NAME jam2_user_preferences_units
    COMMAND $<TARGET_FILE:jam2_user_preferences_tests>)
set_tests_properties(jam2_user_preferences_units PROPERTIES
    LABELS "unit;gui;preferences;persistence"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_user_preferences_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_detail_section_edit_tests EXCLUDE_FROM_ALL
    unit/gui/DetailSectionEditTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/DetailSectionEdit.cpp")
jam2_configure_test_target(jam2_detail_section_edit_tests)
target_include_directories(jam2_detail_section_edit_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_detail_section_edit_tests PRIVATE Qt6::Widgets)
add_test(NAME jam2_detail_section_edit_units
    COMMAND $<TARGET_FILE:jam2_detail_section_edit_tests>)
set_tests_properties(jam2_detail_section_edit_units PROPERTIES
    LABELS "unit;gui;widget;editing"
    TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_detail_section_edit_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_asset_transfer_tests EXCLUDE_FROM_ALL
    unit/gui/AssetTransferTests.cpp)
jam2_configure_test_target(jam2_asset_transfer_tests)
target_link_libraries(jam2_asset_transfer_tests PRIVATE
    jam2_asset_transfer Qt6::Core)
add_test(NAME jam2_asset_transfer_units
    COMMAND $<TARGET_FILE:jam2_asset_transfer_tests>)
set_tests_properties(jam2_asset_transfer_units PROPERTIES
    LABELS "unit;gui;shared-content;asset"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_asset_transfer_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_plugin_bridge_tests EXCLUDE_FROM_ALL
    unit/plugin/PluginBridgeTests.cpp)
jam2_configure_test_target(jam2_plugin_bridge_tests)
target_link_libraries(jam2_plugin_bridge_tests PRIVATE
    jam2_plugin_client jam2_plugin_transport Qt6::Core)
add_test(NAME jam2_plugin_bridge_units
    COMMAND $<TARGET_FILE:jam2_plugin_bridge_tests>)
set_tests_properties(jam2_plugin_bridge_units PROPERTIES
    LABELS "unit;plugin"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_plugin_bridge_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_asset_channel_lifecycle_tests EXCLUDE_FROM_ALL
    integration/application/AssetChannelLifecycleTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp")
jam2_configure_test_target(jam2_asset_channel_lifecycle_tests)
target_include_directories(jam2_asset_channel_lifecycle_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_asset_channel_lifecycle_tests PRIVATE
    jam2_asset_transfer jam2_control_wire
    jam2_core Qt6::Core Qt6::Network)
add_test(NAME jam2_asset_channel_lifecycle_integration
    COMMAND $<TARGET_FILE:jam2_asset_channel_lifecycle_tests>)
set_tests_properties(jam2_asset_channel_lifecycle_integration PROPERTIES
    LABELS "integration;application;network;security;shared-content"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_asset_channel_lifecycle_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jamtaster_tests EXCLUDE_FROM_ALL
    unit/jamtaster/NativeTests.cpp)
jam2_configure_test_target(jamtaster_tests)
target_link_libraries(jamtaster_tests PRIVATE jamtaster_core)
target_include_directories(jamtaster_tests SYSTEM PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/third_party/eigen")
get_target_property(
    JAM2_TEST_ONNXRUNTIME_LIBRARY
    jamtaster_onnxruntime
    IMPORTED_LOCATION)
get_filename_component(
    JAM2_TEST_ONNXRUNTIME_DIR
    "${JAM2_TEST_ONNXRUNTIME_LIBRARY}"
    DIRECTORY)
if(APPLE)
    set(JAM2_TEST_JAMTASTER_MODELS_DIR
        "${JAM2_RELEASE_DIR}/components/jamtaster/models")
    set(JAM2_TEST_JAMTASTER_WORKER
        "${JAM2_RELEASE_DIR}/Jam2.app/Contents/Helpers/jamtaster-worker")
else()
    set(JAM2_TEST_JAMTASTER_MODELS_DIR
        "${JAM2_RELEASE_DIR}/components/jamtaster/models")
    set(JAM2_TEST_JAMTASTER_WORKER
        "${JAM2_RELEASE_DIR}/components/jamtaster/jamtaster-worker${CMAKE_EXECUTABLE_SUFFIX}")
endif()
if(APPLE)
    set_target_properties(jamtaster_tests PROPERTIES
        BUILD_RPATH "${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()
add_test(NAME jamtaster_native_units
    COMMAND $<TARGET_FILE:jamtaster_tests>)
set_tests_properties(jamtaster_native_units PROPERTIES
    LABELS "unit;jamtaster"
    TIMEOUT 120)
if(WIN32)
    set_tests_properties(jamtaster_native_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()

add_executable(jam2_jamtaster_accuracy EXCLUDE_FROM_ALL unit/jamtaster/AccuracyTests.cpp)
jam2_configure_test_target(jam2_jamtaster_accuracy)
target_link_libraries(jam2_jamtaster_accuracy PRIVATE jamtaster_core Qt6::Core)
add_test(NAME jamtaster_accuracy_metrics COMMAND jam2_jamtaster_accuracy)
add_test(NAME jamtaster_accuracy_corpus COMMAND jam2_jamtaster_accuracy
    "${JAM2_TEST_JAMTASTER_MODELS_DIR}")
set_tests_properties(jamtaster_accuracy_metrics PROPERTIES LABELS "unit;jamtaster" TIMEOUT 30)
set_tests_properties(jamtaster_accuracy_corpus PROPERTIES
    LABELS "integration;jamtaster;benchmark" SKIP_RETURN_CODE 77 TIMEOUT 600)
if(WIN32)
    set_tests_properties(jamtaster_accuracy_metrics jamtaster_accuracy_corpus PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()

add_executable(jam2_jamtaster_model_tests EXCLUDE_FROM_ALL
    unit/jamtaster/ModelBoundaryTests.cpp)
jam2_configure_test_target(jam2_jamtaster_model_tests)
target_link_libraries(jam2_jamtaster_model_tests PRIVATE jamtaster_core)
target_include_directories(jam2_jamtaster_model_tests SYSTEM PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/third_party/eigen")
if(WIN32)
    # Windows searches System32 before PATH for a DLL that is not beside the
    # executable. Keep the test bound to the imported JamTaster runtime rather
    # than an unrelated system-wide ONNX Runtime with an older API.
    add_custom_command(TARGET jam2_jamtaster_model_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:jamtaster_onnxruntime>"
            "$<TARGET_FILE_DIR:jam2_jamtaster_model_tests>"
        VERBATIM)
endif()
add_test(NAME jam2_jamtaster_model_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_model_tests>
        "${JAM2_TEST_JAMTASTER_MODELS_DIR}")
set_tests_properties(jam2_jamtaster_model_units PROPERTIES
    LABELS "unit;jamtaster;model"
    TIMEOUT 120)
if(WIN32)
    set_tests_properties(jam2_jamtaster_model_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()

add_executable(jam2_jamtaster_demucs_tests EXCLUDE_FROM_ALL
    unit/jamtaster/DemucsBoundaryTests.cpp)
jam2_configure_test_target(jam2_jamtaster_demucs_tests)
target_link_libraries(jam2_jamtaster_demucs_tests PRIVATE jamtaster_core)
target_include_directories(jam2_jamtaster_demucs_tests SYSTEM PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/third_party/eigen")
if(WIN32)
    add_custom_command(TARGET jam2_jamtaster_demucs_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:jamtaster_onnxruntime>"
            "$<TARGET_FILE_DIR:jam2_jamtaster_demucs_tests>"
        VERBATIM)
endif()
add_test(NAME jam2_jamtaster_demucs_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_demucs_tests>
        "${JAM2_TEST_JAMTASTER_MODELS_DIR}")
set_tests_properties(jam2_jamtaster_demucs_units PROPERTIES
    LABELS "unit;jamtaster;model;separation"
    TIMEOUT 300)
if(WIN32)
    set_tests_properties(jam2_jamtaster_demucs_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()

add_executable(jam2_jamtaster_pipeline_tests EXCLUDE_FROM_ALL
    unit/jamtaster/PipelineBoundaryTests.cpp)
jam2_configure_test_target(jam2_jamtaster_pipeline_tests)
target_link_libraries(jam2_jamtaster_pipeline_tests PRIVATE jamtaster_core)
target_include_directories(jam2_jamtaster_pipeline_tests SYSTEM PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/third_party/eigen")
if(WIN32)
    add_custom_command(TARGET jam2_jamtaster_pipeline_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:jamtaster_onnxruntime>"
            "$<TARGET_FILE_DIR:jam2_jamtaster_pipeline_tests>"
        VERBATIM)
endif()
add_test(NAME jam2_jamtaster_pipeline_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_pipeline_tests>
        "${JAM2_TEST_JAMTASTER_MODELS_DIR}")
set_tests_properties(jam2_jamtaster_pipeline_units PROPERTIES
    LABELS "unit;jamtaster;model;pipeline"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_jamtaster_pipeline_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${JAM2_TEST_ONNXRUNTIME_DIR}")
endif()

add_executable(jam2_jamtaster_worker_protocol_tests EXCLUDE_FROM_ALL
    unit/jamtaster/WorkerProtocolBoundaryTests.cpp)
jam2_configure_test_target(jam2_jamtaster_worker_protocol_tests)
target_include_directories(jam2_jamtaster_worker_protocol_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_jamtaster_worker_protocol_tests PRIVATE
    jamtaster_core Qt6::Core)
target_include_directories(jam2_jamtaster_worker_protocol_tests SYSTEM PRIVATE
    "${CMAKE_SOURCE_DIR}/libs/third_party/eigen")
add_dependencies(jam2_jamtaster_worker_protocol_tests jamtaster_worker)
add_test(NAME jam2_jamtaster_worker_protocol_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_worker_protocol_tests>
        "${JAM2_TEST_JAMTASTER_WORKER}"
        "${JAM2_TEST_JAMTASTER_MODELS_DIR}")
set_tests_properties(jam2_jamtaster_worker_protocol_units PROPERTIES
    LABELS "unit;jamtaster;worker;model;pipeline"
    TIMEOUT 120)
if(WIN32)
    set_tests_properties(jam2_jamtaster_worker_protocol_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_jamtaster_service_worker EXCLUDE_FROM_ALL
    support/JamtasterServiceWorker.cpp)
jam2_configure_test_target(jam2_jamtaster_service_worker)
target_link_libraries(jam2_jamtaster_service_worker PRIVATE Qt6::Core)

add_executable(jam2_jamtaster_service_tests EXCLUDE_FROM_ALL
    unit/jamtaster/ServiceBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/jamtaster/JamTasterService.cpp")
jam2_configure_test_target(jam2_jamtaster_service_tests)
target_include_directories(jam2_jamtaster_service_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support"
    "${CMAKE_SOURCE_DIR}/app/jamtaster")
target_link_libraries(jam2_jamtaster_service_tests PRIVATE Qt6::Core)
add_dependencies(jam2_jamtaster_service_tests jam2_jamtaster_service_worker)
add_test(NAME jam2_jamtaster_service_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_service_tests>
        $<TARGET_FILE:jam2_jamtaster_service_worker>)
set_tests_properties(jam2_jamtaster_service_units PROPERTIES
    LABELS "unit;jamtaster;service;worker"
    TIMEOUT 60)
if(WIN32)
    set_tests_properties(jam2_jamtaster_service_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_jamtaster_dialog_tests EXCLUDE_FROM_ALL
    unit/gui/JamTasterDialogBoundaryTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/JamTasterDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/jamtaster/ModelDownloadService.cpp"
    "${CMAKE_SOURCE_DIR}/app/jamtaster/JamTasterService.cpp")
jam2_configure_test_target(jam2_jamtaster_dialog_tests)
target_include_directories(jam2_jamtaster_dialog_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support"
    "${CMAKE_SOURCE_DIR}/app/gui"
    "${CMAKE_SOURCE_DIR}/app/jamtaster")
target_link_libraries(jam2_jamtaster_dialog_tests PRIVATE Qt6::Core Qt6::Widgets Qt6::Network)
add_dependencies(jam2_jamtaster_dialog_tests jam2_jamtaster_service_worker)
add_test(NAME jam2_jamtaster_dialog_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_dialog_tests>
        $<TARGET_FILE:jam2_jamtaster_service_worker>)
set_tests_properties(jam2_jamtaster_dialog_units PROPERTIES
    LABELS "unit;gui;jamtaster;dialog;worker"
    TIMEOUT 60
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_jamtaster_dialog_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_jamtaster_model_download_tests EXCLUDE_FROM_ALL
    unit/jamtaster/ModelDownloadTests.cpp
    "${CMAKE_SOURCE_DIR}/app/jamtaster/ModelDownloadService.cpp"
    "${CMAKE_SOURCE_DIR}/app/jamtaster/JamTasterService.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/JamTasterDialog.cpp")
jam2_configure_test_target(jam2_jamtaster_model_download_tests)
target_include_directories(jam2_jamtaster_model_download_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/jamtaster" "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_jamtaster_model_download_tests PRIVATE Qt6::Core Qt6::Widgets Qt6::Network)
add_test(NAME jam2_jamtaster_model_download_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_model_download_tests>
        "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}/test-artifacts")
set_tests_properties(jam2_jamtaster_model_download_units PROPERTIES
    LABELS "unit;gui;jamtaster;model;download" TIMEOUT 90
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_jamtaster_model_download_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()

add_executable(jam2_jamtaster_project_support_tests EXCLUDE_FROM_ALL
    unit/gui/JamTasterProjectSupportTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/BeatGridModel.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/JamTasterProjectSupport.cpp")
jam2_configure_test_target(jam2_jamtaster_project_support_tests)
target_include_directories(jam2_jamtaster_project_support_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_jamtaster_project_support_tests PRIVATE
    jam2_core Qt6::Core)
add_test(NAME jam2_jamtaster_project_support_units
    COMMAND $<TARGET_FILE:jam2_jamtaster_project_support_tests>)
set_tests_properties(jam2_jamtaster_project_support_units PROPERTIES
    LABELS "unit;gui;jamtaster;model;project"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_jamtaster_project_support_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_plugin_worker_tests EXCLUDE_FROM_ALL
    integration/plugin/PluginWorkerTests.cpp)
jam2_configure_test_target(jam2_plugin_worker_tests)
target_link_libraries(jam2_plugin_worker_tests PRIVATE
    jam2_plugin_client Qt6::Core)
add_dependencies(jam2_plugin_worker_tests jam2_plugin_worker)

add_executable(jam2_plugin_device_tests EXCLUDE_FROM_ALL
    hardware/plugin/PluginDeviceTests.cpp)
jam2_configure_test_target(jam2_plugin_device_tests)
target_link_libraries(jam2_plugin_device_tests PRIVATE
    jam2_input_plugin_backend Qt6::Widgets)
add_dependencies(jam2_plugin_device_tests jam2_plugin_worker)

add_executable(jam2_midi_instrument_device_tests EXCLUDE_FROM_ALL
    hardware/plugin/MidiInstrumentDeviceTests.cpp)
jam2_configure_test_target(jam2_midi_instrument_device_tests)
target_link_libraries(jam2_midi_instrument_device_tests PRIVATE
    jam2_input_plugin_backend Qt6::Widgets)
add_dependencies(jam2_midi_instrument_device_tests jam2_plugin_worker)
if(WIN32)
    add_custom_target(jam2_hardware_plugin_worker_stage
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            $<TARGET_FILE_DIR:jam2_plugin_device_tests>
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            $<TARGET_FILE:jam2_plugin_worker>
            $<TARGET_FILE_DIR:jam2_midi_instrument_device_tests>
        DEPENDS jam2_plugin_worker
        VERBATIM)
elseif(APPLE)
    add_custom_target(jam2_hardware_plugin_worker_stage
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "$<TARGET_FILE_DIR:jam2_midi_instrument_device_tests>/../Helpers"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            $<TARGET_FILE:jam2_plugin_worker>
            "$<TARGET_FILE_DIR:jam2_midi_instrument_device_tests>/../Helpers/jam2-plugin-worker"
        DEPENDS jam2_plugin_worker
        VERBATIM)
endif()
if(TARGET jam2_hardware_plugin_worker_stage)
    add_dependencies(
        jam2_plugin_device_tests jam2_hardware_plugin_worker_stage)
    add_dependencies(
        jam2_midi_instrument_device_tests jam2_hardware_plugin_worker_stage)
endif()

if(JAM2_HARDWARE_PROFILE)
    if(NOT EXISTS "${JAM2_HARDWARE_PROFILE}")
        message(FATAL_ERROR
            "JAM2_HARDWARE_PROFILE does not exist: ${JAM2_HARDWARE_PROFILE}")
    endif()
    file(READ "${JAM2_HARDWARE_PROFILE}" JAM2_HARDWARE_PROFILE_JSON)

    function(jam2_hardware_profile_field output key)
        string(JSON field_value ERROR_VARIABLE field_error
            GET "${JAM2_HARDWARE_PROFILE_JSON}" "${key}")
        if(NOT field_error STREQUAL "NOTFOUND")
            message(FATAL_ERROR
                "Invalid Jam2 hardware profile field '${key}': ${field_error}")
        endif()
        set(${output} "${field_value}" PARENT_SCOPE)
    endfunction()

    jam2_hardware_profile_field(JAM2_HARDWARE_SCHEMA schema)
    jam2_hardware_profile_field(JAM2_HARDWARE_PLUGIN_PATH plugin_path)
    jam2_hardware_profile_field(JAM2_HARDWARE_DEVICE_ID audio_device_id)
    jam2_hardware_profile_field(JAM2_HARDWARE_INPUT_CHANNEL input_channel)
    jam2_hardware_profile_field(JAM2_HARDWARE_BUFFER_FRAMES buffer_frames)

    if(NOT JAM2_HARDWARE_SCHEMA STREQUAL "jam2-hardware-profile-v1" AND
            NOT JAM2_HARDWARE_SCHEMA STREQUAL "jam2-hardware-profile-v2")
        message(FATAL_ERROR
            "Hardware profile schema must be 'jam2-hardware-profile-v1' or "
            "'jam2-hardware-profile-v2'.")
    endif()
    set(JAM2_HARDWARE_SECOND_INPUT_CHANNEL 0)
    set(JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES 0)
    set(JAM2_HARDWARE_INSTRUMENT_PLUGIN_PATH "")
    set(JAM2_HARDWARE_MIDI_DEVICE_NAME "")
    if(JAM2_HARDWARE_SCHEMA STREQUAL "jam2-hardware-profile-v2")
        jam2_hardware_profile_field(
            JAM2_HARDWARE_SECOND_INPUT_CHANNEL second_input_channel)
        jam2_hardware_profile_field(
            JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES unsupported_buffer_frames)
        jam2_hardware_profile_field(
            JAM2_HARDWARE_INSTRUMENT_PLUGIN_PATH instrument_plugin_path)
        jam2_hardware_profile_field(
            JAM2_HARDWARE_MIDI_DEVICE_NAME midi_device_name)
    endif()
    if(NOT EXISTS "${JAM2_HARDWARE_PLUGIN_PATH}")
        message(FATAL_ERROR
            "Hardware profile plugin_path does not exist: ${JAM2_HARDWARE_PLUGIN_PATH}")
    endif()
    foreach(numeric_field IN ITEMS
            JAM2_HARDWARE_DEVICE_ID
            JAM2_HARDWARE_INPUT_CHANNEL
            JAM2_HARDWARE_BUFFER_FRAMES
            JAM2_HARDWARE_SECOND_INPUT_CHANNEL
            JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES)
        if(NOT ${numeric_field} MATCHES "^[0-9]+$")
            message(FATAL_ERROR
                "Hardware profile ${numeric_field} must be a non-negative integer.")
        endif()
    endforeach()
    if(JAM2_HARDWARE_INPUT_CHANNEL LESS 1)
        message(FATAL_ERROR "Hardware profile input_channel must be at least 1.")
    endif()
    if(JAM2_HARDWARE_SCHEMA STREQUAL "jam2-hardware-profile-v2")
        if(JAM2_HARDWARE_SECOND_INPUT_CHANNEL LESS 1 OR
                JAM2_HARDWARE_SECOND_INPUT_CHANNEL EQUAL JAM2_HARDWARE_INPUT_CHANNEL)
            message(FATAL_ERROR
                "Hardware profile second_input_channel must be a different positive channel.")
        endif()
        if(JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES LESS 1 OR
                JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES GREATER 4096)
            message(FATAL_ERROR
                "Hardware profile unsupported_buffer_frames must be between 1 and 4096.")
        endif()
        if(NOT EXISTS "${JAM2_HARDWARE_INSTRUMENT_PLUGIN_PATH}")
            message(FATAL_ERROR
                "Hardware profile instrument_plugin_path does not exist: "
                "${JAM2_HARDWARE_INSTRUMENT_PLUGIN_PATH}")
        endif()
        if(JAM2_HARDWARE_MIDI_DEVICE_NAME STREQUAL "")
            message(FATAL_ERROR
                "Hardware profile midi_device_name must not be empty.")
        endif()
    endif()
    if(JAM2_HARDWARE_BUFFER_FRAMES LESS 1 OR
            JAM2_HARDWARE_BUFFER_FRAMES GREATER 4096)
        message(FATAL_ERROR
            "Hardware profile buffer_frames must be between 1 and 4096.")
    endif()

    add_test(NAME jam2_hardware_plugin_device
        COMMAND $<TARGET_FILE:jam2_plugin_device_tests>
            "${JAM2_HARDWARE_PLUGIN_PATH}"
            "${JAM2_HARDWARE_DEVICE_ID}"
            "${JAM2_HARDWARE_INPUT_CHANNEL}"
            "${JAM2_HARDWARE_BUFFER_FRAMES}"
            "${JAM2_HARDWARE_SECOND_INPUT_CHANNEL}"
            "${JAM2_HARDWARE_UNSUPPORTED_BUFFER_FRAMES}")
    set_tests_properties(jam2_hardware_plugin_device PROPERTIES
        LABELS "hardware;plugin;audio-device;interactive"
        RUN_SERIAL TRUE
        TIMEOUT 600
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        set_tests_properties(jam2_hardware_plugin_device PROPERTIES
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
    endif()

    if(JAM2_HARDWARE_SCHEMA STREQUAL "jam2-hardware-profile-v2")
        add_test(NAME jam2_hardware_midi_instrument_device
            COMMAND $<TARGET_FILE:jam2_midi_instrument_device_tests>
                "${JAM2_HARDWARE_INSTRUMENT_PLUGIN_PATH}"
                "${JAM2_HARDWARE_DEVICE_ID}"
                "${JAM2_HARDWARE_INPUT_CHANNEL}"
                "${JAM2_HARDWARE_BUFFER_FRAMES}"
                "${JAM2_HARDWARE_MIDI_DEVICE_NAME}")
        set_tests_properties(jam2_hardware_midi_instrument_device PROPERTIES
            LABELS "hardware;plugin;audio-device;midi;instrument;interactive"
            RUN_SERIAL TRUE
            TIMEOUT 600
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        if(WIN32)
            set_tests_properties(jam2_hardware_midi_instrument_device PROPERTIES
                ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
        endif()
    endif()

    if(WIN32)
        set(JAM2_HARDWARE_PUBLIC_EXECUTABLE "${JAM2_RELEASE_DIR}/jam2.exe")
    elseif(APPLE)
        set(JAM2_HARDWARE_PUBLIC_EXECUTABLE
            "${JAM2_RELEASE_DIR}/Jam2.app/Contents/MacOS/jam2")
    endif()
    add_test(NAME jam2_hardware_audio_device_capabilities
        COMMAND "${JAM2_HARDWARE_PUBLIC_EXECUTABLE}" test-device
            "${JAM2_HARDWARE_DEVICE_ID}")
    set_tests_properties(jam2_hardware_audio_device_capabilities PROPERTIES
        LABELS "hardware;audio-device;capabilities"
        RUN_SERIAL TRUE
        TIMEOUT 30)
    if(APPLE)
        add_executable(jam2_mac_loopback_hardware_integration EXCLUDE_FROM_ALL
            integration/gui/MacLoopbackHardwareIntegration.cpp)
        jam2_configure_test_target(jam2_mac_loopback_hardware_integration)
        target_link_libraries(jam2_mac_loopback_hardware_integration PRIVATE jam2_core Qt6::Core)
        add_dependencies(jam2_mac_loopback_hardware_integration jam2)
        add_test(NAME jam2_mac_loopback_hardware_integration
            COMMAND $<TARGET_FILE:jam2_mac_loopback_hardware_integration>
                "${JAM2_TEST_PUBLIC_EXECUTABLE}")
        set_tests_properties(jam2_mac_loopback_hardware_integration PROPERTIES
            LABELS "integration;hardware;gui;audio;recording;loopback;interactive"
            RUN_SERIAL TRUE TIMEOUT 45)
    endif()
endif()

add_library(jam2_test_process_support STATIC EXCLUDE_FROM_ALL
    support/AutomationProcess.cpp
    support/AutomationProcess.hpp
    support/FourPeerCoordinator.cpp
    support/FourPeerCoordinator.hpp
    support/LoopbackPortReservations.cpp
    support/LoopbackPortReservations.hpp
    support/TestTiming.hpp)
target_compile_features(jam2_test_process_support PUBLIC cxx_std_20)
target_include_directories(jam2_test_process_support PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_test_process_support PUBLIC Qt6::Core Qt6::Network)
if(MSVC)
    target_compile_options(jam2_test_process_support PRIVATE /W4 /permissive- /EHsc)
else()
    target_compile_options(jam2_test_process_support PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(jam2_four_peer_coordinator_tests EXCLUDE_FROM_ALL
    unit/support/FourPeerCoordinatorTests.cpp)
jam2_configure_test_target(jam2_four_peer_coordinator_tests)
target_link_libraries(jam2_four_peer_coordinator_tests PRIVATE
    jam2_test_process_support Qt6::Core)
add_test(NAME jam2_four_peer_coordinator_units
    COMMAND $<TARGET_FILE:jam2_four_peer_coordinator_tests>)
set_tests_properties(jam2_four_peer_coordinator_units PROPERTIES
    LABELS "unit;support;four-peer;artifacts"
    TIMEOUT 30)
if(WIN32)
    set_tests_properties(jam2_four_peer_coordinator_units PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_library(jam2_test_network_support STATIC EXCLUDE_FROM_ALL
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    support/ArtifactReader.cpp
    support/ArtifactReader.hpp
    support/UdpImpairmentProxy.cpp
    support/UdpImpairmentProxy.hpp
    support/UdpSecurityFixtures.cpp
    support/UdpSecurityFixtures.hpp)
target_compile_features(jam2_test_network_support PUBLIC cxx_std_20)
target_include_directories(jam2_test_network_support PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_test_network_support PUBLIC jam2_core Qt6::Core Qt6::Network)
if(MSVC)
    target_compile_options(jam2_test_network_support PRIVATE /W4 /permissive- /EHsc)
else()
    target_compile_options(jam2_test_network_support PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(jam2_udp_candidate_network_tests EXCLUDE_FROM_ALL unit/support/UdpCandidateNetworkTests.cpp)
jam2_configure_test_target(jam2_udp_candidate_network_tests)
target_link_libraries(jam2_udp_candidate_network_tests PRIVATE jam2_test_network_support)
add_test(NAME jam2_udp_candidate_network_units COMMAND $<TARGET_FILE:jam2_udp_candidate_network_tests>)
set_tests_properties(jam2_udp_candidate_network_units PROPERTIES LABELS "unit;support;network;udp-multiplex" TIMEOUT 15)
if(WIN32)
    set_tests_properties(jam2_udp_candidate_network_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_gui_agent_smoke EXCLUDE_FROM_ALL
    integration/gui/FourGuiAgentSmoke.cpp)
jam2_configure_test_target(jam2_four_gui_agent_smoke)
target_link_libraries(jam2_four_gui_agent_smoke PRIVATE
    jam2_test_process_support Qt6::Core)
add_executable(jam2_four_gui_modal_integration EXCLUDE_FROM_ALL
    integration/gui/FourGuiModalIntegration.cpp)
jam2_configure_test_target(jam2_four_gui_modal_integration)
target_include_directories(jam2_four_gui_modal_integration PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_four_gui_modal_integration PRIVATE
    jam2_test_process_support jam2_core Qt6::Core)
add_executable(jam2_four_jam_sync_integration EXCLUDE_FROM_ALL
    integration/gui/FourJamSyncIntegration.cpp)
jam2_configure_test_target(jam2_four_jam_sync_integration)
target_link_libraries(jam2_four_jam_sync_integration PRIVATE
    jam2_test_process_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_jam_sync_integration
    COMMAND $<TARGET_FILE:jam2_four_jam_sync_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_jam_sync_integration PROPERTIES
    LABELS "integration;gui;four-peer;jam-sync"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_jam_sync_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_listening_tools_integration EXCLUDE_FROM_ALL
    integration/gui/FourListeningToolsIntegration.cpp)
jam2_configure_test_target(jam2_four_listening_tools_integration)
target_link_libraries(jam2_four_listening_tools_integration PRIVATE
    jam2_test_process_support jam2_test_network_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_listening_tools_integration
    COMMAND $<TARGET_FILE:jam2_four_listening_tools_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_listening_tools_integration PROPERTIES
    LABELS "integration;gui;four-peer;jam-sync;listening-tools;metronome;fake-audio"
    TIMEOUT 240)
if(WIN32)
    set_tests_properties(jam2_four_listening_tools_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_shared_content_integration EXCLUDE_FROM_ALL
    integration/gui/FourSharedContentIntegration.cpp)
jam2_configure_test_target(jam2_four_shared_content_integration)
target_link_libraries(jam2_four_shared_content_integration PRIVATE
    jam2_test_process_support jam2_test_network_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_shared_content_integration
    COMMAND $<TARGET_FILE:jam2_four_shared_content_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
add_test(NAME jam2_four_jamtaster_sharing_integration
    COMMAND $<TARGET_FILE:jam2_four_shared_content_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" jamtaster)
set_tests_properties(jam2_four_jamtaster_sharing_integration PROPERTIES
    LABELS "integration;gui;four-peer;shared-content;jamtaster;fake-audio"
    TIMEOUT 240)
if(WIN32)
    set_tests_properties(jam2_four_jamtaster_sharing_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
set_tests_properties(jam2_four_shared_content_integration PROPERTIES
    LABELS "integration;gui;four-peer;shared-content"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_shared_content_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_wav_interruption_integration EXCLUDE_FROM_ALL
    integration/gui/FourWavInterruptionIntegration.cpp)
jam2_configure_test_target(jam2_four_wav_interruption_integration)
target_link_libraries(jam2_four_wav_interruption_integration PRIVATE
    jam2_test_process_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_wav_interruption_integration
    COMMAND $<TARGET_FILE:jam2_four_wav_interruption_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_wav_interruption_integration PROPERTIES
    LABELS "integration;gui;four-peer;shared-content;interruption"
    TIMEOUT 300)
if(WIN32)
    set_tests_properties(jam2_four_wav_interruption_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_performance_integration EXCLUDE_FROM_ALL
    integration/gui/FourPerformanceIntegration.cpp)
jam2_configure_test_target(jam2_four_performance_integration)
target_link_libraries(jam2_four_performance_integration PRIVATE
    jam2_test_process_support Qt6::Core Qt6::Network)
add_executable(jam2_performance_visibility_integration EXCLUDE_FROM_ALL
    integration/gui/PerformanceVisibilityIntegration.cpp)
jam2_configure_test_target(jam2_performance_visibility_integration)
target_link_libraries(jam2_performance_visibility_integration PRIVATE jam2_test_process_support Qt6::Core)
add_test(NAME jam2_performance_visibility_integration
    COMMAND $<TARGET_FILE:jam2_performance_visibility_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_performance_visibility_integration PROPERTIES
    LABELS "integration;gui;widget;performance" TIMEOUT 45 RUN_SERIAL TRUE)
add_test(NAME jam2_performance_resource_measurement
    COMMAND $<TARGET_FILE:jam2_performance_visibility_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" --measure-only)
set_tests_properties(jam2_performance_resource_measurement PROPERTIES
    LABELS "integration;gui;widget;performance" TIMEOUT 60 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_performance_visibility_integration jam2_performance_resource_measurement PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_test(NAME jam2_four_performance_integration
    COMMAND $<TARGET_FILE:jam2_four_performance_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
add_test(NAME jam2_four_transport_recovery_integration
    COMMAND $<TARGET_FILE:jam2_four_performance_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" --transport-recovery-only)
set_tests_properties(jam2_four_transport_recovery_integration PROPERTIES
    LABELS "integration;gui;network;four-peer;transport;fake-audio" TIMEOUT 240)
set_tests_properties(jam2_four_performance_integration PROPERTIES
    LABELS "integration;gui;four-peer;performance;fake-audio"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_performance_integration jam2_four_transport_recovery_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_test(NAME jam2_four_gui_agent_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_agent_smoke>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_gui_agent_integration PROPERTIES
    LABELS "integration;gui;four-peer;automation"
    TIMEOUT 120)
if(WIN32)
    set_tests_properties(jam2_four_gui_agent_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_test(NAME jam2_four_gui_modal_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
add_test(NAME jam2_four_groove_library_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" grooves-only)
set_tests_properties(jam2_four_groove_library_integration PROPERTIES
    LABELS "integration;gui;four-peer;fake-audio;groove-library" TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_groove_library_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_test(NAME jam2_four_loopback_recording_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" loopback-only)
add_test(NAME jam2_four_loopback_sync_auto_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" loopback-sync-auto)
add_test(NAME jam2_four_loopback_sync_manual_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" loopback-sync-manual)
set_tests_properties(jam2_four_loopback_recording_integration
    jam2_four_loopback_sync_auto_integration jam2_four_loopback_sync_manual_integration PROPERTIES
    LABELS "integration;gui;four-peer;audio;recording;loopback;wav;fake-audio"
    TIMEOUT 120)
set_property(TEST jam2_four_loopback_sync_auto_integration
    jam2_four_loopback_sync_manual_integration APPEND PROPERTY LABELS "shared-content")
if(WIN32)
    set_tests_properties(jam2_four_loopback_recording_integration
        jam2_four_loopback_sync_auto_integration jam2_four_loopback_sync_manual_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
set_tests_properties(jam2_four_gui_modal_integration PROPERTIES
    LABELS "integration;gui;four-peer;automation;modal"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_gui_modal_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_test(NAME jam2_four_session_dialog_integration
    COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" startup-only)
set_tests_properties(jam2_four_session_dialog_integration PROPERTIES
    LABELS "integration;gui;four-peer;automation;modal;session-startup"
    TIMEOUT 180)
if(WIN32)
    set_tests_properties(jam2_four_session_dialog_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_metronome_impairment EXCLUDE_FROM_ALL
    integration/network/FourMetronomeImpairmentIntegration.cpp)
jam2_configure_test_target(jam2_four_metronome_impairment)
target_link_libraries(jam2_four_metronome_impairment PRIVATE
    jam2_test_network_support jam2_test_process_support Qt6::Core Qt6::Network)

add_executable(jam2_delivery_delay_envelope_tests EXCLUDE_FROM_ALL unit/support/DeliveryDelayEnvelopeTests.cpp)
jam2_configure_test_target(jam2_delivery_delay_envelope_tests)
target_link_libraries(jam2_delivery_delay_envelope_tests PRIVATE jam2_test_network_support)
add_test(NAME jam2_delivery_delay_envelope_units COMMAND $<TARGET_FILE:jam2_delivery_delay_envelope_tests>)
set_tests_properties(jam2_delivery_delay_envelope_units PROPERTIES LABELS "unit;support;network;network-impairment" TIMEOUT 15)

add_executable(jam2_asio_delivery_tests EXCLUDE_FROM_ALL integration/network/AsioDeliveryImpairmentIntegration.cpp)
jam2_configure_test_target(jam2_asio_delivery_tests)
target_link_libraries(jam2_asio_delivery_tests PRIVATE jam2_test_network_support jam2_test_process_support)
add_dependencies(jam2_asio_delivery_tests jam2)
if(APPLE AND JAM2_RENDEZVOUS_TEST_SERVER AND EXISTS "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_two_udp_backend_latency COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" --fake-profile "${CMAKE_CURRENT_SOURCE_DIR}/profiles/udp-backend-local-simulated.json")
    set_tests_properties(jam2_two_udp_backend_latency PROPERTIES
        LABELS "integration;network;two-peer;fake-audio;udp-multiplex;delivery;performance"
        ENVIRONMENT "JAM2_RENDEZVOUS_TEST_SERVER=${JAM2_RENDEZVOUS_TEST_SERVER}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 400 RUN_SERIAL TRUE)
    add_test(NAME jam2_two_macos_wait_latency COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" --fake-profile "${CMAKE_CURRENT_SOURCE_DIR}/profiles/macos-udp-wait-local-simulated.json")
    set_tests_properties(jam2_two_macos_wait_latency PROPERTIES
        LABELS "integration;network;two-peer;fake-audio;udp-multiplex;delivery;performance;macos"
        ENVIRONMENT "JAM2_RENDEZVOUS_TEST_SERVER=${JAM2_RENDEZVOUS_TEST_SERVER}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 300 RUN_SERIAL TRUE)
endif()
add_test(NAME jam2_oct30_four_peer_delivery_integration COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
    "${JAM2_TEST_PUBLIC_EXECUTABLE}" --fake-four)
set_tests_properties(jam2_oct30_four_peer_delivery_integration PROPERTIES
    LABELS "integration;network;four-peer;audio;fake-audio;udp-multiplex;network-impairment"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 180 RUN_SERIAL TRUE)
set(JAM2_ASIO_DELIVERY_PROFILE "" CACHE FILEPATH "Explicit two-device ASIO network impairment profile")
if(DEFINED ENV{JAM2_ASIO_DELIVERY_PROFILE})
    set(JAM2_ASIO_DELIVERY_PROFILE "$ENV{JAM2_ASIO_DELIVERY_PROFILE}" CACHE FILEPATH "Explicit two-device ASIO network impairment profile" FORCE)
endif()
if(WIN32)
    add_test(NAME jam2_asio_oct30_delivery_hardware COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_ASIO_DELIVERY_PROFILE}")
    set_tests_properties(jam2_asio_oct30_delivery_hardware PROPERTIES
        LABELS "integration;hardware;audio;asio;network-impairment" WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 800 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    set_tests_properties(jam2_asio_oct30_delivery_hardware jam2_oct30_four_peer_delivery_integration jam2_delivery_delay_envelope_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_four_session_command_integration EXCLUDE_FROM_ALL
    integration/network/FourSessionCommandIntegration.cpp)
jam2_configure_test_target(jam2_four_session_command_integration)
target_link_libraries(jam2_four_session_command_integration PRIVATE
    jam2_core jam2_test_network_support jam2_test_process_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_session_command_integration
    COMMAND $<TARGET_FILE:jam2_four_session_command_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_session_command_integration PROPERTIES
    LABELS "integration;four-peer;network;automation;performance;metronome;epoch;transport;fake-audio"
    TIMEOUT 45)
if(WIN32)
    set_tests_properties(jam2_four_session_command_integration PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_native_validation_integration EXCLUDE_FROM_ALL
    integration/network/NativeValidationIntegration.cpp)
jam2_configure_test_target(jam2_native_validation_integration)
target_link_libraries(jam2_native_validation_integration PRIVATE Qt6::Core)
target_include_directories(jam2_native_validation_integration PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/support")
add_test(NAME jam2_native_boundaries_validation
    COMMAND $<TARGET_FILE:jam2_native_validation_integration>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "validate.boundaries")
set_tests_properties(jam2_native_boundaries_validation PROPERTIES
    LABELS "integration;network;security;validation;capacity-heavy" TIMEOUT 150)
if(WIN32)
    set_tests_properties(jam2_native_boundaries_validation PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

set(JAM2_METRONOME_TEST_MODES
    shared-grid
    leader-audio
    listener-compensated)
set(JAM2_METRONOME_TEST_CONDITIONS
    clean
    delay
    jitter
    loss
    duplication
    reordering
    burst-loss)
foreach(mode IN LISTS JAM2_METRONOME_TEST_MODES)
    foreach(condition IN LISTS JAM2_METRONOME_TEST_CONDITIONS)
        string(REPLACE "-" "_" mode_id "${mode}")
        string(REPLACE "-" "_" condition_id "${condition}")
        set(test_name "jam2_metronome_${mode_id}_${condition_id}")
        add_test(NAME "${test_name}"
            COMMAND $<TARGET_FILE:jam2_four_metronome_impairment>
                "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${mode}" "${condition}")
        set_tests_properties("${test_name}" PROPERTIES
            LABELS "integration;four-peer;performance;metronome;epoch;network-impairment"
            TIMEOUT 150)
        if(WIN32)
            set_tests_properties("${test_name}" PROPERTIES
                ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    endforeach()
endforeach()

foreach(security_condition IN ITEMS security sequence-security)
    string(REPLACE "-" "_" security_id "${security_condition}")
    set(test_name "jam2_four_udp_${security_id}")
    add_test(NAME "${test_name}"
        COMMAND $<TARGET_FILE:jam2_four_metronome_impairment>
            "${JAM2_TEST_PUBLIC_EXECUTABLE}" "shared-grid" "${security_condition}")
    set_tests_properties("${test_name}" PROPERTIES
        LABELS "integration;four-peer;network;security;udp"
        TIMEOUT 150)
    if(WIN32)
        set_tests_properties("${test_name}" PROPERTIES
            ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endforeach()

add_custom_target(jam2_tests_unit
    DEPENDS
        jam2_release_build_configuration_tests
        jam2_application_paths_tests
        jam2_release_packaging_tests
        jam2_mac_release_signing_tests
        jam2_updater_tests
        jam2_updater_restart_tests
        jam2_application_update_tests
        jam2
        jam2_automation_contract_tests
        jam2_jam_sync_policy_tests
        jam2_midi_input_backend_tests
        jam2_input_plugin_backend_tests
        jam2_four_peer_coordinator_tests
        jam2_worker_entrypoint_tests
        jam2_looper_project_tests
        jam2_prepared_mix_lifecycle_tests
        jam2_prepared_mix_renderer_tests
        jam2_project_persistence_tests
        jam2_workspace_state_tests
        jam2_gui_loopback_recorder_tests
        jam2_track_workspace_support_tests
        jam2_track_recording_workflow_tests
        jam2_metronome_transport_controller_tests
        jam2_listening_tools_tests
        jam2_shared_bank_launch_tests
        jam2_asset_transfer_tests
        jam2_core_input_tests
        jam2_core_boundary_tests
        jam2_pcm16_wav_tests
        jam2_output_recorder_tests
        jam2_audio_device_processing_tests
        jam2_transport_timing_tests
        jam2_cli_boundary_tests
        jam2_application_boundary_tests
        jam2_debug_diagnostic_tests
        jam2_gui_model_boundary_tests
        jam2_gui_widget_boundary_tests
        jam2_practice_idea_boundary_tests
        jam2_user_preferences_tests
        jam2_recording_calibration_tests
        jam2_detail_section_edit_tests
        jam2_plugin_bridge_tests
        jamtaster_tests
        jam2_jamtaster_accuracy
        jam2_jamtaster_model_tests
        jam2_jamtaster_demucs_tests
        jam2_jamtaster_pipeline_tests
        jam2_jamtaster_worker_protocol_tests
        jam2_jamtaster_service_tests
        jam2_jamtaster_dialog_tests
        jam2_jamtaster_model_download_tests
        jam2_jamtaster_project_support_tests)

if(APPLE)
    add_dependencies(jam2_tests_unit jam2_coreaudio_recording_timing_tests
        jam2_mac_release_architecture_tests
        jam2_mac_update_prerequisite_tests jam2_mac_qt_tls_probe jam2_mac_installer_package_tests jam2_release_publication_tests)
endif()

add_custom_target(jam2_tests_plugin
    DEPENDS
        jam2
        jam2_input_plugin_backend_tests
        jam2_plugin_bridge_tests
        jam2_worker_entrypoint_tests)

add_custom_target(jam2_tests_hardware
    DEPENDS
        jam2
        jam2_plugin_device_tests
        jam2_midi_instrument_device_tests)

add_custom_target(jam2_tests_gui
    DEPENDS
        jam2_application_update_tests
        jam2
        jam2_midi_input_backend_tests
        jam2_input_plugin_backend_tests
        jam2_looper_project_tests
        jam2_prepared_mix_lifecycle_tests
        jam2_prepared_mix_renderer_tests
        jam2_project_persistence_tests
        jam2_workspace_state_tests
        jam2_gui_loopback_recorder_tests
        jam2_track_workspace_support_tests
        jam2_track_recording_workflow_tests
        jam2_metronome_transport_controller_tests
        jam2_listening_tools_tests
        jam2_shared_bank_launch_tests
        jam2_asset_transfer_tests
        jam2_debug_diagnostic_tests
        jam2_gui_model_boundary_tests
        jam2_gui_widget_boundary_tests
        jam2_practice_idea_boundary_tests
        jam2_user_preferences_tests
        jam2_recording_calibration_tests
        jam2_detail_section_edit_tests
        jam2_jamtaster_dialog_tests
        jam2_jamtaster_model_download_tests
        jam2_jamtaster_project_support_tests
        jam2_four_gui_agent_smoke
        jam2_four_gui_modal_integration
        jam2_four_jam_sync_integration
        jam2_four_listening_tools_integration
        jam2_four_shared_content_integration
        jam2_four_wav_interruption_integration
        jam2_four_performance_integration)

add_custom_target(jam2_tests_performance
    DEPENDS
        jam2
        jam2_audio_flow_interaction_tests
        jam2_core_input_tests
        jam2_audio_device_processing_tests
        jam2_transport_timing_tests
        jam2_gui_widget_boundary_tests
        jam2_gui_loopback_recorder_tests
        jam2_track_workspace_support_tests
        jam2_track_recording_workflow_tests
        jam2_metronome_transport_controller_tests
        jam2_prepared_mix_lifecycle_tests
        jam2_shared_bank_launch_tests
        jam2_prepared_mix_renderer_tests
        jam2_four_performance_integration
        jam2_four_listening_tools_integration
        jam2_four_session_command_integration
        jam2_four_metronome_impairment)

add_custom_target(jam2_tests_grooves DEPENDS
    jam2 jam2_practice_idea_boundary_tests jam2_four_gui_modal_integration jam2_debug_diagnostic_tests)
add_test(NAME jam2_groove_library_authoring_units
    COMMAND $<TARGET_FILE:jam2_debug_diagnostic_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}" meter-corpus)
set_tests_properties(jam2_groove_library_authoring_units PROPERTIES
    LABELS "unit;application;audio;groove-library" TIMEOUT 120)
if(WIN32)
    set_tests_properties(jam2_groove_library_authoring_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_custom_target(jam2_tests_jam_sync
    DEPENDS
        jam2
        jam2_jam_sync_policy_tests
        jam2_listening_tools_tests
        jam2_four_listening_tools_integration
        jam2_four_jam_sync_integration)

add_custom_target(jam2_tests_shared_content
    DEPENDS
        jam2
        jam2_asset_channel_lifecycle_tests
        jam2_looper_project_tests
        jam2_prepared_mix_lifecycle_tests
        jam2_prepared_mix_renderer_tests
        jam2_project_persistence_tests
        jam2_workspace_state_tests
        jam2_track_workspace_support_tests
        jam2_asset_transfer_tests
        jam2_four_gui_modal_integration
        jam2_four_shared_content_integration
        jam2_four_wav_interruption_integration)

add_custom_target(jam2_tests_network
    DEPENDS
        jam2
        jam2_audio_flow_interaction_tests
        jam2_asset_channel_lifecycle_tests
        jam2_core_boundary_tests
        jam2_application_boundary_tests
        jam2_debug_diagnostic_tests
        jam2_shared_bank_launch_tests
        jam2_four_session_command_integration
        jam2_four_metronome_impairment
        jam2_native_validation_integration)

add_custom_target(jam2_tests_all
    DEPENDS
        jam2_tests_unit
        jam2_tests_gui
        jam2_tests_performance
        jam2_tests_network)
if(JAM2_HARDWARE_PROFILE)
    add_dependencies(jam2_tests_all jam2_tests_hardware)
    if(APPLE)
        add_dependencies(jam2_tests_hardware jam2_mac_loopback_hardware_integration)
    endif()
endif()

# Keep every automated test's temporary state inside a private directory below
# the build tree. Per-test namespaces prevent parallel CTests from colliding on
# fixed temporary names while still letting a test's Jam2 children share their
# coordinator-owned workspace. Individual fixtures remove successful data; the
# build scripts remove the complete root after the requested gate succeeds and
# retain it after failure.
add_dependencies(jam2_tests_unit jam2_bootstrap_wire_tests jam2_udp_multiplex_tests jam2_udp_control_transport_tests)
add_dependencies(jam2_tests_unit jam2_control_wire_tests)
add_dependencies(jam2_tests_network jam2_control_wire_tests)
add_dependencies(jam2_tests_performance jam2_control_wire_tests)
add_dependencies(jam2_tests_performance jam2_udp_multiplex_tests)
add_dependencies(jam2_tests_all jam2_control_wire_tests)
add_dependencies(jam2_tests_network jam2_bootstrap_wire_tests jam2_udp_multiplex_tests jam2_udp_control_transport_tests)
add_dependencies(jam2_tests_network jam2_udp_handler_performance_tests)
add_dependencies(jam2_tests_network jam2_server_grid_beacon_simulation)
add_dependencies(jam2_tests_network jam2_server_grid_assignment_simulation)
add_dependencies(jam2_tests_network jam2_grid_assignment_delivery_tests)
add_dependencies(jam2_tests_network jam2_peer_name_tests)
add_dependencies(jam2_tests_network jam2_peer_bootstrap_tests)
add_dependencies(jam2_tests_network jam2_udp_direct_four_peer_tests jam2_multiplex_session_lifecycle_tests)
add_dependencies(jam2_tests_unit jam2_peer_name_tests)
add_dependencies(jam2_tests_unit jam2_peer_bootstrap_tests)
add_dependencies(jam2_tests_all jam2_peer_name_tests)
add_dependencies(jam2_tests_all jam2_peer_bootstrap_tests)
add_dependencies(jam2_tests_all jam2_udp_direct_four_peer_tests jam2_multiplex_session_lifecycle_tests)
add_dependencies(jam2_tests_unit jam2_grid_assignment_delivery_tests)
add_dependencies(jam2_tests_all jam2_grid_assignment_delivery_tests)
add_dependencies(jam2_tests_performance jam2_server_grid_assignment_simulation)
add_dependencies(jam2_tests_all jam2_server_grid_assignment_simulation)
add_dependencies(jam2_tests_performance jam2_server_grid_beacon_simulation)
add_dependencies(jam2_tests_all jam2_server_grid_beacon_simulation)
add_dependencies(jam2_tests_performance jam2_udp_handler_performance_tests)
add_dependencies(jam2_tests_all jam2_udp_handler_performance_tests)
add_dependencies(jam2_tests_all jam2_bootstrap_wire_tests jam2_udp_multiplex_tests jam2_udp_control_transport_tests)


set(JAM2_RENDEZVOUS_TEST_SERVER "" CACHE FILEPATH "Real Go rendezvous server for UDP integration tests")
if(DEFINED ENV{JAM2_RENDEZVOUS_TEST_SERVER})
    set(JAM2_RENDEZVOUS_TEST_SERVER "$ENV{JAM2_RENDEZVOUS_TEST_SERVER}" CACHE FILEPATH "Real Go rendezvous server for UDP integration tests" FORCE)
endif()
if(NOT JAM2_RENDEZVOUS_TEST_SERVER AND WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/../Jam2-Server/logs/jam2-rendezvous-native-test.exe")
    set(JAM2_RENDEZVOUS_TEST_SERVER "${CMAKE_SOURCE_DIR}/../Jam2-Server/logs/jam2-rendezvous-native-test.exe")
endif()
if(JAM2_RENDEZVOUS_TEST_SERVER)
    add_executable(jam2_server_grid_beacon_tests EXCLUDE_FROM_ALL integration/network/ServerGridBeaconIntegration.cpp)
    jam2_configure_test_target(jam2_server_grid_beacon_tests)
    target_link_libraries(jam2_server_grid_beacon_tests PRIVATE
        jam2_test_process_support jam2_test_network_support Qt6::Core Qt6::Network)
    add_test(NAME jam2_udp_four_grid_beacon_integration COMMAND $<TARGET_FILE:jam2_server_grid_beacon_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_udp_four_grid_assignment_integration COMMAND $<TARGET_FILE:jam2_server_grid_beacon_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" assignments)
    set_tests_properties(jam2_udp_four_grid_assignment_integration PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;metronome;fake-audio;performance" TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME jam2_udp_four_grid_beacon_1s_integration COMMAND $<TARGET_FILE:jam2_server_grid_beacon_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" 1000)
    add_test(NAME jam2_udp_four_grid_beacon_60s_integration COMMAND $<TARGET_FILE:jam2_server_grid_beacon_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" 60000)
    set_tests_properties(jam2_udp_four_grid_beacon_1s_integration jam2_udp_four_grid_beacon_60s_integration
        PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;metronome;fake-audio;performance" TIMEOUT 240 RUN_SERIAL TRUE)
    set_tests_properties(jam2_udp_four_grid_beacon_integration PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;metronome;fake-audio" TIMEOUT 150)
    if(WIN32)
        set_tests_properties(jam2_udp_four_grid_assignment_integration jam2_udp_four_grid_beacon_integration jam2_udp_four_grid_beacon_1s_integration jam2_udp_four_grid_beacon_60s_integration
            PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_server_grid_beacon_tests)
    add_dependencies(jam2_tests_all jam2_server_grid_beacon_tests)
    add_executable(jam2_mode_audio_latency_tests EXCLUDE_FROM_ALL integration/network/ModeAudioLatencyIntegration.cpp)
    jam2_configure_test_target(jam2_mode_audio_latency_tests)
    target_link_libraries(jam2_mode_audio_latency_tests PRIVATE jam2_test_process_support Qt6::Core Qt6::Network)
    add_test(NAME jam2_four_mode_audio_latency_integration
        COMMAND $<TARGET_FILE:jam2_mode_audio_latency_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_udp_four_receive_models_performance
        COMMAND $<TARGET_FILE:jam2_mode_audio_latency_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" --receive-models)
    set_tests_properties(jam2_udp_four_receive_models_performance PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;audio;fake-audio;performance;latency" TIMEOUT 240)
    if(WIN32)
        set_tests_properties(jam2_udp_four_receive_models_performance PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    set_tests_properties(jam2_four_mode_audio_latency_integration PROPERTIES
        LABELS "integration;network;four-peer;udp-multiplex;audio;fake-audio;performance;latency" TIMEOUT 180)
    if(WIN32)
        set_tests_properties(jam2_four_mode_audio_latency_integration PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_mode_audio_latency_tests)
    add_dependencies(jam2_tests_performance jam2_mode_audio_latency_tests)
    add_dependencies(jam2_tests_all jam2_mode_audio_latency_tests)
    add_test(NAME jam2_udp_four_listening_tools_integration
        COMMAND $<TARGET_FILE:jam2_four_listening_tools_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    set_tests_properties(jam2_udp_four_listening_tools_integration PROPERTIES
        LABELS "integration;gui;network;four-peer;udp-multiplex;listening-tools;fake-audio" TIMEOUT 300)
    if(WIN32)
        set_tests_properties(jam2_udp_four_listening_tools_integration PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_four_listening_tools_integration)
    add_test(NAME jam2_udp_four_shared_content_integration
        COMMAND $<TARGET_FILE:jam2_four_shared_content_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    set_tests_properties(jam2_udp_four_shared_content_integration PROPERTIES LABELS "integration;gui;network;four-peer;shared-content;udp-multiplex" TIMEOUT 240)
    if(WIN32)
        set_tests_properties(jam2_udp_four_shared_content_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_four_recovery_integration
        COMMAND $<TARGET_FILE:jam2_four_shared_content_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" recovery)
    set_tests_properties(jam2_udp_four_recovery_integration PROPERTIES LABELS "integration;gui;network;four-peer;udp-multiplex;recovery" TIMEOUT 120)
    if(WIN32)
        set_tests_properties(jam2_udp_four_recovery_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_four_sharing_races_integration
        COMMAND $<TARGET_FILE:jam2_four_shared_content_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" sharing)
    set_tests_properties(jam2_udp_four_sharing_races_integration PROPERTIES LABELS "integration;gui;network;four-peer;shared-content;udp-multiplex" TIMEOUT 180)
    if(WIN32)
        set_tests_properties(jam2_udp_four_sharing_races_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_four_unthrottled_wav_integration
        COMMAND $<TARGET_FILE:jam2_four_shared_content_integration> "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" unthrottled)
    set_tests_properties(jam2_udp_four_unthrottled_wav_integration PROPERTIES LABELS "integration;gui;network;four-peer;shared-content;udp-multiplex" TIMEOUT 180)
    if(WIN32)
        set_tests_properties(jam2_udp_four_unthrottled_wav_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_four_shared_content_integration)
    add_executable(jam2_udp_application_tests EXCLUDE_FROM_ALL integration/network/UdpApplicationTests.cpp)
    jam2_configure_test_target(jam2_udp_application_tests)
    target_link_libraries(jam2_udp_application_tests PRIVATE Qt6::Core Qt6::Network)
    add_test(NAME jam2_udp_four_application_integration COMMAND $<TARGET_FILE:jam2_udp_application_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_udp_four_application_local_integration COMMAND $<TARGET_FILE:jam2_udp_application_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}" local)
    set_tests_properties(jam2_udp_four_application_integration jam2_udp_four_application_local_integration PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;audio" TIMEOUT 45)
    if(WIN32)
        set_tests_properties(jam2_udp_four_application_integration jam2_udp_four_application_local_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_udp_application_tests)
    add_dependencies(jam2_tests_all jam2_udp_application_tests)
    add_executable(jam2_udp_four_peer_tests EXCLUDE_FROM_ALL
        integration/network/UdpFourPeerTests.cpp
        "${CMAKE_SOURCE_DIR}/app/application/UdpMultiplexTransport.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp"
        "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
    jam2_configure_test_target(jam2_udp_four_peer_tests)
    target_include_directories(jam2_udp_four_peer_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
    target_link_libraries(jam2_udp_four_peer_tests PRIVATE jam2_core jam2_control_wire jam2_asset_transfer Qt6::Core Qt6::Network)
    add_test(NAME jam2_udp_four_peer_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}")
    add_test(NAME jam2_udp_four_receive_pressure_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" receive-pressure)
    add_test(NAME jam2_udp_four_wire_reference_performance
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" receive-pressure-wire-reference)
    set_tests_properties(jam2_udp_four_wire_reference_performance PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;performance" TIMEOUT 60)
    if(WIN32)
        set_tests_properties(jam2_udp_four_wire_reference_performance PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    set_tests_properties(jam2_udp_four_receive_pressure_integration PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;shared-content;performance" TIMEOUT 60)
    if(WIN32)
        set_tests_properties(jam2_udp_four_receive_pressure_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_four_fresh_worker_buffers_performance
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" receive-pressure-fresh-buffers)
    set_tests_properties(jam2_udp_four_fresh_worker_buffers_performance PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;performance" TIMEOUT 60)
    if(WIN32)
        set_tests_properties(jam2_udp_four_fresh_worker_buffers_performance PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_four_unpacked_fragments_performance
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" receive-pressure-unpacked)
    set_tests_properties(jam2_udp_four_unpacked_fragments_performance PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;performance" TIMEOUT 60)
    if(WIN32)
        set_tests_properties(jam2_udp_four_unpacked_fragments_performance PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_test(NAME jam2_udp_reused_invitation_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" restart)
    add_test(NAME jam2_udp_four_peer_local_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" local)
    add_test(NAME jam2_udp_four_peer_local_fallback_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" local-fallback)
    add_test(NAME jam2_udp_four_peer_rotation_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" impaired)
    add_test(NAME jam2_udp_four_peer_partial_integration
        COMMAND $<TARGET_FILE:jam2_udp_four_peer_tests> "${JAM2_RENDEZVOUS_TEST_SERVER}" partial)
    set_tests_properties(jam2_udp_four_peer_integration jam2_udp_four_peer_rotation_integration jam2_udp_four_peer_partial_integration jam2_udp_reused_invitation_integration jam2_udp_four_peer_local_integration jam2_udp_four_peer_local_fallback_integration PROPERTIES
        LABELS "integration;network;udp-multiplex;four-peer;shared-content" TIMEOUT 60)
    if(WIN32)
        set_tests_properties(jam2_udp_four_peer_integration jam2_udp_four_peer_rotation_integration jam2_udp_four_peer_partial_integration jam2_udp_reused_invitation_integration jam2_udp_four_peer_local_integration jam2_udp_four_peer_local_fallback_integration PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    add_dependencies(jam2_tests_network jam2_udp_four_peer_tests)
    add_dependencies(jam2_tests_all jam2_udp_four_peer_tests)
endif()

set(JAM2_TEST_ARTIFACT_ROOT "${CMAKE_BINARY_DIR}/test-artifacts")
file(MAKE_DIRECTORY "${JAM2_TEST_ARTIFACT_ROOT}")
get_property(JAM2_ALL_TESTS DIRECTORY PROPERTY TESTS)
set(JAM2_RESET_TEST_ARTIFACT_SCRIPT
    "file(REMOVE_RECURSE [==[${JAM2_TEST_ARTIFACT_ROOT}]==])\n")
set(JAM2_TEST_ARTIFACT_INDEX
    "# CTest name to private artifact directory\n")
foreach(test_name IN LISTS JAM2_ALL_TESTS)
    # Keep the private namespace short. JamTaster's maintained output layout
    # includes a source hash and converted-song assets; repeating a descriptive
    # CTest name here can exceed Win32's legacy path limit even though the test
    # and product paths are otherwise valid. The index retains the readable
    # mapping needed to inspect a failed parallel run.
    string(MD5 test_artifact_hash "${test_name}")
    string(SUBSTRING "${test_artifact_hash}" 0 8 test_artifact_key)
    set(test_artifact_root "${JAM2_TEST_ARTIFACT_ROOT}/t-${test_artifact_key}")
    file(MAKE_DIRECTORY "${test_artifact_root}")
    string(APPEND JAM2_TEST_ARTIFACT_INDEX
        "${test_name}=t-${test_artifact_key}\n")
    string(APPEND JAM2_RESET_TEST_ARTIFACT_SCRIPT
        "file(MAKE_DIRECTORY [==[${test_artifact_root}]==])\n")
    set_property(TEST "${test_name}" APPEND PROPERTY
        ENVIRONMENT_MODIFICATION
            "JAM2_TEST_ARTIFACT_ROOT=set:${test_artifact_root}"
            "TEMP=set:${test_artifact_root}"
            "TMP=set:${test_artifact_root}"
            "TMPDIR=set:${test_artifact_root}")
endforeach()
file(GENERATE
    OUTPUT "${JAM2_TEST_ARTIFACT_ROOT}/index.txt"
    CONTENT "${JAM2_TEST_ARTIFACT_INDEX}")
set(JAM2_RESET_TEST_ARTIFACT_SCRIPT_PATH
    "${CMAKE_BINARY_DIR}/ResetTestArtifactWorkspace.cmake")
file(GENERATE
    OUTPUT "${JAM2_RESET_TEST_ARTIFACT_SCRIPT_PATH}"
    CONTENT "${JAM2_RESET_TEST_ARTIFACT_SCRIPT}")

# CTest TIMEOUT is only a final deadman for a wedged process. Product behavior
# is judged by events, state, frames and artifacts inside each test, never by
# finishing before this ceiling. Use one platform-neutral minimum per workload
# class so a contended or older host is not a product failure.
cmake_host_system_information(RESULT JAM2_TEST_LOGICAL_CORES
    QUERY NUMBER_OF_LOGICAL_CORES)
if(NOT JAM2_TEST_LOGICAL_CORES MATCHES "^[1-9][0-9]*$")
    set(JAM2_TEST_LOGICAL_CORES 1)
endif()
if(JAM2_TEST_LOGICAL_CORES LESS_EQUAL 2)
    set(JAM2_HEAVY_TEST_PROCESSORS 1)
elseif(JAM2_TEST_LOGICAL_CORES GREATER 5)
    set(JAM2_HEAVY_TEST_PROCESSORS 4)
else()
    math(EXPR JAM2_HEAVY_TEST_PROCESSORS "${JAM2_TEST_LOGICAL_CORES} - 1")
endif()

foreach(test_name IN LISTS JAM2_ALL_TESTS)
    get_property(test_labels TEST "${test_name}" PROPERTY LABELS)
    list(FIND test_labels "four-peer" four_peer_label)
    list(FIND test_labels "jamtaster" jamtaster_label)
    list(FIND test_labels "capacity-heavy" capacity_heavy_label)
    get_property(base_timeout TEST "${test_name}" PROPERTY TIMEOUT)
    if(four_peer_label GREATER -1)
        set_tests_properties("${test_name}" PROPERTIES
            PROCESSORS "${JAM2_HEAVY_TEST_PROCESSORS}")
        if(NOT base_timeout OR base_timeout LESS 900)
            set_tests_properties("${test_name}" PROPERTIES TIMEOUT 900)
        endif()
    elseif(jamtaster_label GREATER -1)
        # ONNX/model and helper-process cases can consume several cores and
        # substantial memory. Account for them as one heavy workload instead
        # of scheduling every JamTaster case at once on a small host.
        set_tests_properties("${test_name}" PROPERTIES
            PROCESSORS "${JAM2_HEAVY_TEST_PROCESSORS}")
        if(NOT base_timeout OR base_timeout LESS 600)
            set_tests_properties("${test_name}" PROPERTIES TIMEOUT 600)
        endif()
    elseif(capacity_heavy_label GREATER -1)
        set_tests_properties("${test_name}" PROPERTIES
            PROCESSORS "${JAM2_HEAVY_TEST_PROCESSORS}")
        if(NOT base_timeout OR base_timeout LESS 300)
            set_tests_properties("${test_name}" PROPERTIES TIMEOUT 300)
        endif()
    elseif(NOT base_timeout OR base_timeout LESS 300)
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 300)
    endif()
endforeach()

if(TARGET jam2_rendezvous_server_wire_tests)
    add_dependencies(jam2_tests_network jam2_rendezvous_server_wire_tests)
    add_dependencies(jam2_tests_all jam2_rendezvous_server_wire_tests)
endif()

add_dependencies(jam2_tests_unit jam2_wasapi_processing_tests)
add_dependencies(jam2_tests_all jam2_wasapi_processing_tests)
add_dependencies(jam2_tests_unit jam2_wasapi_capture_buffer_tests)
add_dependencies(jam2_tests_all jam2_wasapi_capture_buffer_tests)

function(jam2_add_audio_device_gui_test backend source)
    add_executable(jam2_${backend}_gui_tests EXCLUDE_FROM_ALL ${source}
        "${CMAKE_SOURCE_DIR}/app/gui/AudioDeviceUiSupport.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/SessionStartupDialogs.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/SettingsDialog.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/UserPreferences.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/MusicTheory.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/BeatGridModel.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/PracticeIdeaGenerator.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/StyleProfileCatalog.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/ResearchDrumEngine.cpp"
        "${CMAKE_SOURCE_DIR}/app/gui/ResearchDrumKit.cpp")
    jam2_configure_test_target(jam2_${backend}_gui_tests)
    target_include_directories(jam2_${backend}_gui_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui" "${CMAKE_SOURCE_DIR}/app/application")
    target_link_libraries(jam2_${backend}_gui_tests PRIVATE jam2_core jam2_daisysp_drums jam2_looper_model Qt6::Core Qt6::Widgets)
    add_test(NAME jam2_${backend}_gui_units COMMAND $<TARGET_FILE:jam2_${backend}_gui_tests>)
    set_tests_properties(jam2_${backend}_gui_units PROPERTIES LABELS "unit;gui;audio;${backend};dialog;persistence"
        TIMEOUT 45 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        set_tests_properties(jam2_${backend}_gui_units PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
    endif()
    add_dependencies(jam2_tests_unit jam2_${backend}_gui_tests)
    add_dependencies(jam2_tests_gui jam2_${backend}_gui_tests)
    add_dependencies(jam2_tests_all jam2_${backend}_gui_tests)
endfunction()

if(WIN32)
    jam2_add_audio_device_gui_test(wasapi unit/gui/WasapiGuiTests.cpp)
    add_test(NAME jam2_settings_window_units COMMAND $<TARGET_FILE:jam2_wasapi_gui_tests> --settings-window)
    set_tests_properties(jam2_settings_window_units PROPERTIES
        LABELS "unit;gui;audio;dialog;settings" TIMEOUT 45
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
    add_test(NAME jam2_local_audio_width_units COMMAND $<TARGET_FILE:jam2_wasapi_gui_tests> --local-audio-width)
    set_tests_properties(jam2_local_audio_width_units PROPERTIES
        LABELS "unit;gui;audio;dialog;session-startup" TIMEOUT 45
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
jam2_add_audio_device_gui_test(coreaudio unit/gui/CoreAudioGuiTests.cpp)

add_executable(jam2_input_source_dialog_tests EXCLUDE_FROM_ALL unit/gui/InputSourceDialogTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/InputSourceDialogs.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp")
jam2_configure_test_target(jam2_input_source_dialog_tests)
target_include_directories(jam2_input_source_dialog_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_input_source_dialog_tests PRIVATE jam2_core Qt6::Core Qt6::Widgets)
add_test(NAME jam2_input_source_dialog_units COMMAND $<TARGET_FILE:jam2_input_source_dialog_tests>)
set_tests_properties(jam2_input_source_dialog_units PROPERTIES
    LABELS "unit;gui;audio;dialog;input-routing;secondary-input" TIMEOUT 45 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_input_source_dialog_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
add_dependencies(jam2_tests_unit jam2_input_source_dialog_tests)
add_dependencies(jam2_tests_gui jam2_input_source_dialog_tests)
add_dependencies(jam2_tests_all jam2_input_source_dialog_tests)

add_executable(jam2_secondary_input_tests EXCLUDE_FROM_ALL unit/core/SecondaryInputTests.cpp)
jam2_configure_test_target(jam2_secondary_input_tests)
target_link_libraries(jam2_secondary_input_tests PRIVATE jam2_core)
add_test(NAME jam2_secondary_input_units COMMAND $<TARGET_FILE:jam2_secondary_input_tests>)
set_tests_properties(jam2_secondary_input_units PROPERTIES LABELS "unit;core;audio;secondary-input" TIMEOUT 30)
add_test(NAME jam2_secondary_input_four_peer COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> secondary-input)
set_tests_properties(jam2_secondary_input_four_peer PROPERTIES
    LABELS "integration;network;audio;four-peer;fake-audio;network-impairment;secondary-input" TIMEOUT 120)
set_property(TEST jam2_wasapi_processing_units jam2_audio_device_processing_units jam2_audio_flow_wasapi jam2_cli_boundary_units
    APPEND PROPERTY LABELS secondary-input)
add_custom_target(jam2_tests_secondary_input DEPENDS jam2 jam2_secondary_input_tests
    jam2_wasapi_processing_tests jam2_audio_device_processing_tests jam2_audio_flow_interaction_tests jam2_cli_boundary_tests
    jam2_input_source_dialog_tests)
if(WIN32)
    add_dependencies(jam2_tests_secondary_input jam2_wasapi_gui_tests)
    set_property(TEST jam2_wasapi_gui_units APPEND PROPERTY LABELS secondary-input)
endif()
add_dependencies(jam2_tests_unit jam2_secondary_input_tests)
add_dependencies(jam2_tests_all jam2_secondary_input_tests)
add_dependencies(jam2_tests_network jam2_secondary_input_tests)

if(WIN32)
    set(JAM2_WASAPI_HARDWARE_PROFILE "" CACHE FILEPATH "Explicit WASAPI/ASIO endpoint hardware-test profile")
    if(DEFINED ENV{JAM2_WASAPI_HARDWARE_PROFILE})
        set(JAM2_WASAPI_HARDWARE_PROFILE "$ENV{JAM2_WASAPI_HARDWARE_PROFILE}" CACHE FILEPATH "Explicit WASAPI/ASIO endpoint hardware-test profile" FORCE)
    endif()
    add_executable(jam2_wasapi_hardware_tests EXCLUDE_FROM_ALL integration/core/WasapiHardwareIntegration.cpp)
    jam2_configure_test_target(jam2_wasapi_hardware_tests)
    target_link_libraries(jam2_wasapi_hardware_tests PRIVATE jam2_core Qt6::Core)
    add_dependencies(jam2_wasapi_hardware_tests jam2)
    add_test(NAME jam2_wasapi_hardware_integration COMMAND $<TARGET_FILE:jam2_wasapi_hardware_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_WASAPI_HARDWARE_PROFILE}")
    set_tests_properties(jam2_wasapi_hardware_integration PROPERTIES LABELS "integration;hardware;audio;wasapi"
        TIMEOUT 90 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_dependencies(jam2_tests_hardware jam2_wasapi_hardware_tests)
    add_dependencies(jam2_tests_all jam2_wasapi_hardware_tests)
endif()

if(WIN32)
    add_custom_target(jam2_tests_wasapi DEPENDS jam2 jam2_wasapi_processing_tests jam2_wasapi_gui_tests
        jam2_wasapi_hardware_tests jam2_audio_device_processing_tests jam2_gui_widget_boundary_tests
        jam2_recording_calibration_tests jam2_user_preferences_tests jam2_cli_boundary_tests
        jam2_audio_flow_interaction_tests jam2_peer_mixer_recovery_padding_tests)
endif()

add_executable(jam2_coreaudio_device_setup_tests EXCLUDE_FROM_ALL unit/core/CoreAudioDeviceSetupTests.cpp)
jam2_configure_test_target(jam2_coreaudio_device_setup_tests)
target_link_libraries(jam2_coreaudio_device_setup_tests PRIVATE jam2_core)
add_test(NAME jam2_coreaudio_device_setup_units COMMAND $<TARGET_FILE:jam2_coreaudio_device_setup_tests>)
set_tests_properties(jam2_coreaudio_device_setup_units PROPERTIES LABELS "unit;core;audio;coreaudio" TIMEOUT 30)
add_dependencies(jam2_tests_unit jam2_coreaudio_device_setup_tests)
add_dependencies(jam2_tests_all jam2_coreaudio_device_setup_tests)
add_custom_target(jam2_tests_coreaudio DEPENDS jam2 jam2_coreaudio_device_setup_tests jam2_coreaudio_gui_tests
    jam2_gui_widget_boundary_tests jam2_recording_calibration_tests jam2_user_preferences_tests jam2_cli_boundary_tests
    jam2_multiplex_session_lifecycle_tests)
add_dependencies(jam2_tests_secondary_input jam2_coreaudio_device_setup_tests jam2_coreaudio_gui_tests)
set_property(TEST jam2_coreaudio_device_setup_units jam2_coreaudio_gui_units APPEND PROPERTY LABELS secondary-input)
set_property(TEST jam2_multiplex_four_session_lifecycle_integration APPEND PROPERTY LABELS coreaudio)
if(APPLE)
    add_test(NAME jam2_coreaudio_aggregate_four_peer COMMAND $<TARGET_FILE:jam2_audio_flow_interaction_tests> coreaudio-aggregate)
    set_tests_properties(jam2_coreaudio_aggregate_four_peer PROPERTIES
        LABELS "integration;network;audio;four-peer;fake-audio;network-impairment;coreaudio;secondary-input" TIMEOUT 120)
    add_dependencies(jam2_tests_coreaudio jam2_audio_flow_interaction_tests)
    target_sources(jam2_multiplex_session_lifecycle_tests PRIVATE integration/application/CoreAudioSessionReuseIntegration.cpp)
    add_executable(jam2_coreaudio_hardware_gui_tests EXCLUDE_FROM_ALL integration/gui/CoreAudioHardwareGuiIntegration.cpp)
    jam2_configure_test_target(jam2_coreaudio_hardware_gui_tests)
    target_link_libraries(jam2_coreaudio_hardware_gui_tests PRIVATE jam2_test_process_support jam2_core Qt6::Core Qt6::Network)
    add_dependencies(jam2_coreaudio_hardware_gui_tests jam2)
    add_test(NAME jam2_coreaudio_real_gui_hardware COMMAND $<TARGET_FILE:jam2_coreaudio_hardware_gui_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_RENDEZVOUS_TEST_SERVER}")
    set_tests_properties(jam2_coreaudio_real_gui_hardware PROPERTIES
        LABELS "integration;hardware;audio;coreaudio;gui;network" TIMEOUT 500
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    add_dependencies(jam2_tests_coreaudio jam2_coreaudio_hardware_gui_tests)
    add_test(NAME jam2_coreaudio_session_reuse_hardware COMMAND $<TARGET_FILE:jam2_multiplex_session_lifecycle_tests>
        --coreaudio-reuse "${JAM2_RENDEZVOUS_TEST_SERVER}")
    set_tests_properties(jam2_coreaudio_session_reuse_hardware PROPERTIES
        LABELS "integration;hardware;audio;coreaudio;network;lifecycle" TIMEOUT 400
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    set(JAM2_COREAUDIO_DELIVERY_PROFILE "" CACHE FILEPATH "Explicit two-instance CoreAudio delivery profile")
    if(DEFINED ENV{JAM2_COREAUDIO_DELIVERY_PROFILE})
        set(JAM2_COREAUDIO_DELIVERY_PROFILE "$ENV{JAM2_COREAUDIO_DELIVERY_PROFILE}" CACHE FILEPATH "Explicit two-instance CoreAudio delivery profile" FORCE)
    endif()
    add_test(NAME jam2_coreaudio_mode_delivery_hardware COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${JAM2_COREAUDIO_DELIVERY_PROFILE}")
    set_tests_properties(jam2_coreaudio_mode_delivery_hardware PROPERTIES
        LABELS "integration;hardware;audio;coreaudio;network;network-impairment"
        ENVIRONMENT "JAM2_RENDEZVOUS_TEST_SERVER=${JAM2_RENDEZVOUS_TEST_SERVER}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 1200 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    foreach(kind IN ITEMS larger recovery drift experiment)
        string(TOUPPER "${kind}" kind_upper)
        set(profile_var "JAM2_COREAUDIO_${kind_upper}_PROFILE")
        set(${profile_var} "" CACHE FILEPATH "Explicit CoreAudio ${kind} delivery profile")
        if(DEFINED ENV{${profile_var}})
            set(${profile_var} "$ENV{${profile_var}}" CACHE FILEPATH "Explicit CoreAudio ${kind} delivery profile" FORCE)
        endif()
        add_test(NAME jam2_coreaudio_${kind}_delivery_hardware COMMAND $<TARGET_FILE:jam2_asio_delivery_tests>
            "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${${profile_var}}")
        set_tests_properties(jam2_coreaudio_${kind}_delivery_hardware PROPERTIES
            LABELS "integration;hardware;audio;coreaudio;network;network-impairment"
            ENVIRONMENT "JAM2_RENDEZVOUS_TEST_SERVER=${JAM2_RENDEZVOUS_TEST_SERVER}"
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 1200 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    endforeach()
    add_dependencies(jam2_tests_coreaudio jam2_asio_delivery_tests jam2_peer_drift_delay_step_tests jam2_peer_mixer_larger_prefix_tests)
    add_executable(jam2_coreaudio_aggregate_tests EXCLUDE_FROM_ALL integration/core/CoreAudioAggregateIntegration.cpp)
    jam2_configure_test_target(jam2_coreaudio_aggregate_tests)
    target_link_libraries(jam2_coreaudio_aggregate_tests PRIVATE jam2_core)
    add_test(NAME jam2_coreaudio_aggregate_integration COMMAND $<TARGET_FILE:jam2_coreaudio_aggregate_tests>)
    add_test(NAME jam2_coreaudio_secondary_aggregate_hardware COMMAND $<TARGET_FILE:jam2_coreaudio_aggregate_tests> --secondary-input)
    set_tests_properties(jam2_coreaudio_aggregate_integration PROPERTIES
        LABELS "integration;hardware;audio;coreaudio" TIMEOUT 45 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    set_tests_properties(jam2_coreaudio_secondary_aggregate_hardware PROPERTIES
        LABELS "integration;hardware;audio;coreaudio;secondary-input" TIMEOUT 45 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    add_dependencies(jam2_tests_coreaudio jam2_coreaudio_aggregate_tests jam2_coreaudio_recording_timing_tests jam2_audio_device_processing_tests)
    add_dependencies(jam2_tests_secondary_input jam2_coreaudio_aggregate_tests)
    add_dependencies(jam2_tests_hardware jam2_coreaudio_aggregate_tests)
    add_dependencies(jam2_tests_all jam2_coreaudio_aggregate_tests)
    set_property(TEST jam2_coreaudio_recording_timing_units APPEND PROPERTY LABELS coreaudio)
    set_property(TEST jam2_audio_device_processing_units APPEND PROPERTY LABELS coreaudio)
endif()

add_dependencies(jam2_tests_unit jam2_udp_candidate_network_tests)
add_dependencies(jam2_tests_network jam2_udp_candidate_network_tests)
add_dependencies(jam2_tests_all jam2_udp_candidate_network_tests)

add_executable(jam2_transport_recovery_tests EXCLUDE_FROM_ALL unit/application/TransportRecoveryTests.cpp)
jam2_configure_test_target(jam2_transport_recovery_tests)
target_include_directories(jam2_transport_recovery_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/cli")
target_link_libraries(jam2_transport_recovery_tests PRIVATE jam2_core)
add_test(NAME jam2_transport_recovery_units COMMAND $<TARGET_FILE:jam2_transport_recovery_tests>)
set_tests_properties(jam2_transport_recovery_units PROPERTIES LABELS "unit;application;transport;network" TIMEOUT 15)
add_dependencies(jam2_tests_unit jam2_transport_recovery_tests)
add_dependencies(jam2_tests_network jam2_transport_recovery_tests)
add_dependencies(jam2_tests_all jam2_transport_recovery_tests)

add_dependencies(jam2_tests_unit jam2_track_lane_removal_tests)
add_dependencies(jam2_tests_gui jam2_track_lane_removal_tests)
add_dependencies(jam2_tests_all jam2_track_lane_removal_tests)

add_executable(jam2_signaler_failure_tests EXCLUDE_FROM_ALL integration/gui/SignalerFailureIntegration.cpp)
jam2_configure_test_target(jam2_signaler_failure_tests)
target_include_directories(jam2_signaler_failure_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_signaler_failure_tests PRIVATE jam2_test_process_support Qt6::Core Qt6::Network)
add_test(NAME jam2_signaler_failure_integration COMMAND $<TARGET_FILE:jam2_signaler_failure_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_signaler_failure_integration PROPERTIES LABELS "integration;gui;network;udp-multiplex;fake-audio" TIMEOUT 60)
if(WIN32)
    set_tests_properties(jam2_signaler_failure_integration PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_dependencies(jam2_tests_gui jam2_signaler_failure_tests)
add_dependencies(jam2_tests_network jam2_signaler_failure_tests)
add_dependencies(jam2_tests_all jam2_signaler_failure_tests)

add_executable(jam2_session_notification_tests EXCLUDE_FROM_ALL
    unit/gui/SessionNotificationsTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/SessionNotifications.cpp")
jam2_configure_test_target(jam2_session_notification_tests)
target_include_directories(jam2_session_notification_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui" "${CMAKE_SOURCE_DIR}/app/application")
target_link_libraries(jam2_session_notification_tests PRIVATE jam2_core Qt6::Widgets Qt6::Network)
add_test(NAME jam2_session_notification_units COMMAND $<TARGET_FILE:jam2_session_notification_tests>)
set_tests_properties(jam2_session_notification_units PROPERTIES LABELS "unit;gui;session" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(jam2_four_peer_departure_tests EXCLUDE_FROM_ALL integration/gui/FourPeerDepartureIntegration.cpp)
jam2_configure_test_target(jam2_four_peer_departure_tests)
target_link_libraries(jam2_four_peer_departure_tests PRIVATE jam2_test_process_support Qt6::Core Qt6::Network)
add_test(NAME jam2_four_peer_departure_integration COMMAND $<TARGET_FILE:jam2_four_peer_departure_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_peer_departure_integration PROPERTIES LABELS "integration;gui;network;four-peer;udp-multiplex;fake-audio" TIMEOUT 90)
if(WIN32)
    set_tests_properties(jam2_session_notification_units jam2_four_peer_departure_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
add_dependencies(jam2_tests_unit jam2_session_notification_tests)
add_dependencies(jam2_tests_gui jam2_session_notification_tests jam2_four_peer_departure_tests)
add_dependencies(jam2_tests_network jam2_four_peer_departure_tests)
add_dependencies(jam2_tests_all jam2_session_notification_tests jam2_four_peer_departure_tests)

add_dependencies(jam2_tests_gui jam2_performance_visibility_integration)
add_dependencies(jam2_tests_performance jam2_performance_visibility_integration)
add_dependencies(jam2_tests_all jam2_performance_visibility_integration)

add_dependencies(jam2_tests_unit jam2_delivery_delay_envelope_tests)
add_dependencies(jam2_tests_network jam2_delivery_delay_envelope_tests jam2_asio_delivery_tests)
add_dependencies(jam2_tests_hardware jam2_asio_delivery_tests)
add_dependencies(jam2_tests_all jam2_delivery_delay_envelope_tests jam2_asio_delivery_tests)
add_custom_target(jam2_tests_delivery DEPENDS jam2 jam2_delivery_delay_envelope_tests
    jam2_asio_delivery_tests jam2_udp_candidate_network_tests jam2_four_metronome_impairment jam2_audio_flow_interaction_tests
    jam2_udp_transport_comparison_tests jam2_receive_budget_tests)
add_dependencies(jam2_tests_unit jam2_peer_mixer_recovery_padding_tests)
add_dependencies(jam2_tests_all jam2_peer_mixer_recovery_padding_tests)
add_dependencies(jam2_tests_delivery jam2_peer_mixer_recovery_padding_tests)
add_dependencies(jam2_tests_unit jam2_peer_drift_delay_step_tests)
add_dependencies(jam2_tests_unit jam2_peer_mixer_larger_prefix_tests)
add_dependencies(jam2_tests_network jam2_peer_drift_delay_step_tests)
add_dependencies(jam2_tests_all jam2_peer_drift_delay_step_tests)
add_dependencies(jam2_tests_all jam2_peer_mixer_larger_prefix_tests)
if(APPLE)
    add_dependencies(jam2_tests_unit jam2_macos_socket_wait_tests)
    add_dependencies(jam2_tests_all jam2_macos_socket_wait_tests)
endif()
add_dependencies(jam2_tests_delivery jam2_peer_drift_delay_step_tests)
add_executable(jam2_audio_baseline_analysis_tests EXCLUDE_FROM_ALL unit/support/AudioBaselineAnalysisTests.cpp)
jam2_configure_test_target(jam2_audio_baseline_analysis_tests)
add_test(NAME jam2_audio_baseline_analysis_units COMMAND $<TARGET_FILE:jam2_audio_baseline_analysis_tests>)
set_tests_properties(jam2_audio_baseline_analysis_units PROPERTIES LABELS "unit;support;audio;delivery" TIMEOUT 15)
add_dependencies(jam2_tests_delivery jam2_audio_baseline_analysis_tests)
add_dependencies(jam2_tests_delivery jam2_cli_boundary_tests)
set_property(TEST jam2_cli_boundary_units APPEND PROPERTY LABELS delivery)
add_dependencies(jam2_tests_unit jam2_audio_baseline_analysis_tests)
add_dependencies(jam2_tests_all jam2_audio_baseline_analysis_tests)
add_executable(jam2_authority_phase_tracker_tests EXCLUDE_FROM_ALL unit/core/AuthorityPhaseTrackerTests.cpp)
jam2_configure_test_target(jam2_authority_phase_tracker_tests)
target_link_libraries(jam2_authority_phase_tracker_tests PRIVATE jam2_core)
add_test(NAME jam2_authority_phase_tracker_units COMMAND $<TARGET_FILE:jam2_authority_phase_tracker_tests>)
add_test(NAME jam2_grid_beacon_delayed_control COMMAND $<TARGET_FILE:jam2_server_grid_beacon_simulation> --delayed-control)
set_tests_properties(jam2_grid_beacon_delayed_control PROPERTIES WILL_FAIL TRUE LABELS "integration;core;network;metronome;four-peer;delivery" TIMEOUT 90)
set_tests_properties(jam2_authority_phase_tracker_units PROPERTIES LABELS "unit;core;network;metronome;four-peer;delivery" TIMEOUT 15)
add_dependencies(jam2_tests_delivery jam2_authority_phase_tracker_tests jam2_core_boundary_tests jam2_core_input_tests jam2_audio_device_processing_tests
    jam2_server_grid_beacon_simulation jam2_server_grid_assignment_simulation)
add_dependencies(jam2_tests_unit jam2_authority_phase_tracker_tests)
add_dependencies(jam2_tests_network jam2_authority_phase_tracker_tests jam2_server_grid_beacon_simulation)
add_dependencies(jam2_tests_all jam2_authority_phase_tracker_tests)
set_property(TEST jam2_delivery_delay_envelope_units jam2_oct30_four_peer_delivery_integration APPEND PROPERTY LABELS delivery)
if(WIN32)
    set_property(TEST jam2_asio_oct30_delivery_hardware APPEND PROPERTY LABELS delivery)
endif()

add_executable(jam2_udp_transport_comparison_tests EXCLUDE_FROM_ALL integration/network/UdpTransportComparisonTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/UdpMultiplexTransport.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/UdpStreamConnection.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerBootstrap.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/PeerIntroductionCoordinator.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlClient.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlServer.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_udp_transport_comparison_tests)
target_include_directories(jam2_udp_transport_comparison_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/application" "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_udp_transport_comparison_tests PRIVATE jam2_core jam2_control_wire Qt6::Core Qt6::Network)
add_test(NAME jam2_udp_transport_comparison COMMAND $<TARGET_FILE:jam2_udp_transport_comparison_tests>)
add_test(NAME jam2_udp_four_ingress_boundary COMMAND $<TARGET_FILE:jam2_udp_transport_comparison_tests> --ingress-boundary)
add_test(NAME jam2_udp_four_ingress_mixed_budget COMMAND $<TARGET_FILE:jam2_udp_transport_comparison_tests> --ingress-mixed)
add_test(NAME jam2_udp_four_ingress_performance COMMAND $<TARGET_FILE:jam2_udp_transport_comparison_tests> --ingress-performance)
set_tests_properties(jam2_udp_four_ingress_performance PROPERTIES
    LABELS "integration;network;four-peer;udp-multiplex;performance;delivery" TIMEOUT 120 RUN_SERIAL TRUE)
set_tests_properties(jam2_udp_four_ingress_boundary jam2_udp_four_ingress_mixed_budget PROPERTIES
    LABELS "integration;network;four-peer;udp-multiplex;delivery" TIMEOUT 45 RUN_SERIAL TRUE)
set_tests_properties(jam2_udp_transport_comparison PROPERTIES LABELS "integration;network;four-peer;udp-multiplex;network-impairment;delivery" TIMEOUT 180 RUN_SERIAL TRUE)
if(WIN32)
    target_link_libraries(jam2_udp_transport_comparison_tests PRIVATE Winmm)
    set_tests_properties(jam2_udp_transport_comparison jam2_udp_four_ingress_boundary jam2_udp_four_ingress_mixed_budget jam2_udp_four_ingress_performance
        PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_dependencies(jam2_tests_network jam2_udp_transport_comparison_tests)
add_dependencies(jam2_tests_all jam2_udp_transport_comparison_tests)
add_dependencies(jam2_tests_unit jam2_receive_budget_tests)
if(WIN32)
    add_executable(jam2_windows_runtime_tests EXCLUDE_FROM_ALL unit/build/WindowsRuntimeTests.cpp)
    jam2_configure_test_target(jam2_windows_runtime_tests)
    target_link_libraries(jam2_windows_runtime_tests PRIVATE Qt6::Core)
    add_dependencies(jam2_windows_runtime_tests jam2)
    get_target_property(compiler_runtime_dir jam2 JAM2_COMPILER_RUNTIME_DIRECTORY)
    add_test(NAME jam2_windows_runtime_units COMMAND $<TARGET_FILE:jam2_windows_runtime_tests>
        "${CMAKE_SOURCE_DIR}/tools/release/SelectWindowsRuntime.ps1"
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" "${compiler_runtime_dir}")
    set_tests_properties(jam2_windows_runtime_units PROPERTIES
        LABELS "unit;build;release;asio" TIMEOUT 90
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_dependencies(jam2_tests_unit jam2_windows_runtime_tests)
    add_dependencies(jam2_tests_all jam2_windows_runtime_tests)
endif()
add_dependencies(jam2_tests_unit jam2_udp_receive_timing_tests)
add_dependencies(jam2_tests_unit jam2_udp_backend_tests)
add_dependencies(jam2_tests_network jam2_udp_backend_tests)
add_dependencies(jam2_tests_all jam2_udp_backend_tests)
add_dependencies(jam2_tests_unit jam2_receive_diagnostics_tests)
add_dependencies(jam2_tests_network jam2_receive_diagnostics_tests)
add_dependencies(jam2_tests_all jam2_receive_diagnostics_tests)
add_dependencies(jam2_tests_network jam2_udp_receive_timing_tests)
add_dependencies(jam2_tests_all jam2_udp_receive_timing_tests)
add_dependencies(jam2_tests_network jam2_receive_budget_tests)
add_dependencies(jam2_tests_network jam2_cli_boundary_tests)
add_executable(jam2_send_pacing_tests EXCLUDE_FROM_ALL integration/network/SendPacingIntegration.cpp support/ArtifactReader.cpp)
jam2_configure_test_target(jam2_send_pacing_tests)
target_include_directories(jam2_send_pacing_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(jam2_send_pacing_tests PRIVATE jam2_core Qt6::Core Qt6::Network)
add_dependencies(jam2_send_pacing_tests jam2)
add_test(NAME jam2_four_send_pacing_integration COMMAND $<TARGET_FILE:jam2_send_pacing_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_four_send_pacing_integration PROPERTIES
    LABELS "integration;network;four-peer;fake-audio;delivery;diagnostics" TIMEOUT 120 RUN_SERIAL TRUE)
if(WIN32)
    add_test(NAME jam2_send_pacing_hardware_integration COMMAND $<TARGET_FILE:jam2_send_pacing_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}" --hardware)
    set_tests_properties(jam2_send_pacing_hardware_integration PROPERTIES
        LABELS "integration;hardware;wasapi;asio;delivery;diagnostics" TIMEOUT 300 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    set_tests_properties(jam2_four_send_pacing_integration jam2_send_pacing_hardware_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_dependencies(jam2_tests_wasapi jam2_send_pacing_tests)
    add_dependencies(jam2_tests_hardware jam2_send_pacing_tests)
    add_dependencies(jam2_tests_wasapi jam2_wasapi_capture_buffer_tests)
    add_test(NAME jam2_wasapi_capture_buffer_hardware_integration COMMAND $<TARGET_FILE:jam2_send_pacing_tests>
        "${JAM2_TEST_PUBLIC_EXECUTABLE}" --capture-buffer-hardware)
    set_tests_properties(jam2_wasapi_capture_buffer_hardware_integration PROPERTIES
        LABELS "integration;hardware;wasapi;delivery;diagnostics" TIMEOUT 480 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_dependencies(jam2_tests_network jam2_send_pacing_tests)

add_executable(jam2_arrangement_editor_dialog_tests EXCLUDE_FROM_ALL
    unit/gui/ArrangementEditorDialogTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/ArrangementEditorDialog.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp")
jam2_configure_test_target(jam2_arrangement_editor_dialog_tests)
target_include_directories(jam2_arrangement_editor_dialog_tests PRIVATE "${CMAKE_SOURCE_DIR}/app/gui")
target_link_libraries(jam2_arrangement_editor_dialog_tests PRIVATE Qt6::Widgets)
add_test(NAME jam2_arrangement_editor_dialog_units COMMAND $<TARGET_FILE:jam2_arrangement_editor_dialog_tests>)
set_tests_properties(jam2_arrangement_editor_dialog_units PROPERTIES LABELS "unit;gui;route-recovery" TIMEOUT 15 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_arrangement_editor_dialog_units PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
add_dependencies(jam2_tests_recovery jam2_arrangement_editor_dialog_tests)
add_dependencies(jam2_tests_recovery jam2_udp_direct_four_peer_tests jam2_audio_device_processing_tests jam2_secondary_input_tests)
set_property(TEST jam2_udp_direct_four_peer_integration jam2_udp_stun_four_peer_integration
    jam2_audio_device_processing_units jam2_secondary_input_units APPEND PROPERTY LABELS route-recovery)
add_dependencies(jam2_tests_recovery jam2_audio_flow_interaction_tests)
add_dependencies(jam2_tests_recovery jam2_udp_backend_tests)
set_property(TEST jam2_udp_backend_units APPEND PROPERTY LABELS route-recovery)
add_dependencies(jam2_tests_recovery jam2_cli_boundary_tests)
set_property(TEST jam2_cli_boundary_units APPEND PROPERTY LABELS route-recovery)
set_property(TEST jam2_secondary_input_four_peer APPEND PROPERTY LABELS route-recovery)
if(WIN32)
    add_executable(jam2_asio_driver_lease_tests EXCLUDE_FROM_ALL unit/core/AsioDriverLeaseTests.cpp)
    jam2_configure_test_target(jam2_asio_driver_lease_tests)
    target_link_libraries(jam2_asio_driver_lease_tests PRIVATE jam2_core Qt6::Core)
    add_test(NAME jam2_asio_driver_lease_units COMMAND $<TARGET_FILE:jam2_asio_driver_lease_tests>)
    set_tests_properties(jam2_asio_driver_lease_units PROPERTIES LABELS "unit;core;route-recovery" TIMEOUT 15
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    add_dependencies(jam2_tests_recovery jam2_asio_driver_lease_tests)
    add_dependencies(jam2_tests_unit jam2_asio_driver_lease_tests)
endif()
add_dependencies(jam2_tests_unit jam2_device_recovery_tests jam2_arrangement_editor_dialog_tests)
add_dependencies(jam2_tests_gui jam2_arrangement_editor_dialog_tests)
add_dependencies(jam2_tests_all jam2_send_pacing_tests)
add_dependencies(jam2_tests_all jam2_receive_budget_tests)
add_test(NAME jam2_csv_serialization_performance COMMAND $<TARGET_FILE:jam2_cli_boundary_tests> --csv-performance)
include("${CMAKE_CURRENT_SOURCE_DIR}/TrackRevamp.cmake")
set_tests_properties(jam2_csv_serialization_performance PROPERTIES LABELS "unit;application;network;performance;delivery" TIMEOUT 30 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_csv_serialization_performance PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

# Startup dialogs share the same camera controls as the live jam.
target_link_libraries(jam2_gui_widget_boundary_tests PRIVATE jam2_webcam)
foreach(backend IN ITEMS wasapi coreaudio)
    if(TARGET jam2_${backend}_gui_tests)
        target_link_libraries(jam2_${backend}_gui_tests PRIVATE jam2_webcam)
    endif()
endforeach()

add_executable(jam2_webcam_tests EXCLUDE_FROM_ALL unit/application/LiveVideoTests.cpp
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp")
jam2_configure_test_target(jam2_webcam_tests)
target_link_libraries(jam2_webcam_tests PRIVATE jam2_webcam jam2_control_wire)
add_test(NAME jam2_webcam_units COMMAND $<TARGET_FILE:jam2_webcam_tests>)
add_test(NAME jam2_webcam_single_participant COMMAND $<TARGET_FILE:jam2_webcam_tests> --participant)
add_test(NAME jam2_webcam_full_range_participant COMMAND $<TARGET_FILE:jam2_webcam_tests> --participant --full-range)
add_test(NAME jam2_webcam_software_participant COMMAND $<TARGET_FILE:jam2_webcam_tests> --participant --software)
set_tests_properties(jam2_webcam_single_participant jam2_webcam_full_range_participant jam2_webcam_software_participant PROPERTIES LABELS "integration;webcam;native-codec;performance" TIMEOUT 30 RUN_SERIAL TRUE)
set_tests_properties(jam2_webcam_units PROPERTIES LABELS "unit;application;webcam;network;four-peer;fake-audio" TIMEOUT 45)

add_executable(jam2_webcam_widget_tests EXCLUDE_FROM_ALL unit/gui/WebcamWidgetTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/SessionStartupDialogs.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/AudioDeviceUiSupport.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp")
jam2_configure_test_target(jam2_webcam_widget_tests)
target_link_libraries(jam2_webcam_widget_tests PRIVATE jam2_webcam)
add_test(NAME jam2_webcam_widget_units COMMAND $<TARGET_FILE:jam2_webcam_widget_tests>)
set_tests_properties(jam2_webcam_widget_units PROPERTIES LABELS "unit;gui;webcam;dialog;four-peer" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

if(WIN32 OR APPLE)
    add_test(NAME jam2_webcam_window_surface COMMAND $<TARGET_FILE:jam2_webcam_widget_tests> --surface)
    set_tests_properties(jam2_webcam_window_surface PROPERTIES LABELS "unit;gui;webcam" TIMEOUT 30)
endif()

add_test(NAME jam2_webcam_four_peer_runtime COMMAND $<TARGET_FILE:jam2_udp_direct_four_peer_tests> --webcam)
add_test(NAME jam2_webcam_four_peer_queued COMMAND $<TARGET_FILE:jam2_udp_direct_four_peer_tests> --webcam --queued)
set_tests_properties(jam2_webcam_four_peer_runtime jam2_webcam_four_peer_queued PROPERTIES
    LABELS "integration;network;webcam;four-peer;fake-audio;network-impairment;udp-multiplex" TIMEOUT 90 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_webcam_units jam2_webcam_single_participant jam2_webcam_full_range_participant jam2_webcam_software_participant jam2_webcam_widget_units jam2_webcam_window_surface jam2_webcam_four_peer_runtime jam2_webcam_four_peer_queued
        PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_custom_target(jam2_tests_webcam DEPENDS jam2_webcam_tests jam2_webcam_widget_tests jam2_udp_direct_four_peer_tests)
add_dependencies(jam2_tests_unit jam2_webcam_tests jam2_webcam_widget_tests)
add_dependencies(jam2_tests_gui jam2_webcam_widget_tests)
add_dependencies(jam2_tests_network jam2_webcam_tests jam2_webcam_widget_tests)
add_dependencies(jam2_tests_all jam2_webcam_tests jam2_webcam_widget_tests)

target_sources(jam2_udp_direct_four_peer_tests PRIVATE integration/network/WebcamCodecMesh.cpp)
target_link_libraries(jam2_udp_direct_four_peer_tests PRIVATE jam2_webcam)
add_test(NAME jam2_webcam_four_peer_native_codec COMMAND $<TARGET_FILE:jam2_udp_direct_four_peer_tests> --webcam-codec)
set_tests_properties(jam2_webcam_four_peer_native_codec PROPERTIES
    LABELS "integration;network;webcam;four-peer;fake-audio;native-codec;udp-multiplex" TIMEOUT 90 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_webcam_four_peer_native_codec PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

add_executable(jam2_webcam_public_gui_tests EXCLUDE_FROM_ALL integration/gui/WebcamPublicGuiIntegration.cpp)
jam2_configure_test_target(jam2_webcam_public_gui_tests)
target_link_libraries(jam2_webcam_public_gui_tests PRIVATE jam2_test_process_support Qt6::Core)
add_dependencies(jam2_webcam_public_gui_tests jam2)
add_test(NAME jam2_webcam_public_gui COMMAND $<TARGET_FILE:jam2_webcam_public_gui_tests> "${JAM2_TEST_PUBLIC_EXECUTABLE}")
set_tests_properties(jam2_webcam_public_gui PROPERTIES LABELS "integration;gui;webcam;dialog;public-executable" TIMEOUT 60 RUN_SERIAL TRUE)
if(WIN32)
    set_tests_properties(jam2_webcam_public_gui PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
add_dependencies(jam2_tests_webcam jam2_webcam_public_gui_tests jam2_user_preferences_tests)
set_property(TEST jam2_user_preferences_units APPEND PROPERTY LABELS "webcam")
add_dependencies(jam2_tests_gui jam2_webcam_public_gui_tests)
add_dependencies(jam2_tests_all jam2_webcam_public_gui_tests)

add_dependencies(jam2_tests_webcam jam2_gui_widget_boundary_tests)
set_property(TEST jam2_gui_widget_boundary_units APPEND PROPERTY LABELS "webcam")

add_dependencies(jam2_tests_webcam jam2_release_packaging_tests)
set_property(TEST jam2_release_packaging_units APPEND PROPERTY LABELS "webcam")
add_dependencies(jam2_tests_webcam jam2_release_build_configuration_tests)
set_property(TEST jam2_release_build_configuration_units APPEND PROPERTY LABELS "webcam")

add_dependencies(jam2_tests_webcam jam2_four_peer_departure_tests)
