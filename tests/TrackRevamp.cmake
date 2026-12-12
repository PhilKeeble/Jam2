add_executable(jam2_track_revamp_tests EXCLUDE_FROM_ALL
    unit/gui/TrackRevampTests.cpp
    "${CMAKE_SOURCE_DIR}/app/gui/TrackTimelineWidget.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiPresentation.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/TrackSeekController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/TrackLoopController.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/TrackRecordingWorkflow.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GuiControlContract.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/PreparedMixRenderer.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlMessageValidation.cpp"
    "${CMAKE_SOURCE_DIR}/app/application/ControlProtocol.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/GenerationRecipe.cpp"
    "${CMAKE_SOURCE_DIR}/app/gui/ListeningToolsController.cpp")
jam2_configure_test_target(jam2_track_revamp_tests)
target_include_directories(jam2_track_revamp_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/app/gui" "${CMAKE_SOURCE_DIR}/app/application"
    "${CMAKE_SOURCE_DIR}/libs/third_party")
target_link_libraries(jam2_track_revamp_tests PRIVATE
    jam2_core jam2_looper_model jam2_control_wire jam2_jam_sync Qt6::Core Qt6::Widgets)
add_test(NAME jam2_track_revamp_units COMMAND $<TARGET_FILE:jam2_track_revamp_tests> "${CMAKE_BINARY_DIR}/test-artifacts/track-revamp")
add_test(NAME jam2_track_shortcut_labels_units COMMAND $<TARGET_FILE:jam2_track_revamp_tests> --shortcut-labels)
add_test(NAME jam2_trackpad_scroll_units COMMAND $<TARGET_FILE:jam2_track_revamp_tests> --trackpad-scroll)
add_test(NAME jam2_track_recording_controls_units COMMAND $<TARGET_FILE:jam2_track_revamp_tests> --recording-controls)
set_tests_properties(jam2_track_recording_controls_units PROPERTIES
    LABELS "unit;gui;track-revamp;recording" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
set_tests_properties(jam2_track_shortcut_labels_units jam2_trackpad_scroll_units PROPERTIES
    LABELS "unit;gui;track-revamp" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
add_test(NAME jam2_four_track_seek_integration COMMAND $<TARGET_FILE:jam2_track_revamp_tests> --four-peer-seek)
add_test(NAME jam2_four_track_edit_integration COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
    "${JAM2_TEST_PUBLIC_EXECUTABLE}" track-revamp)
set_tests_properties(jam2_four_track_edit_integration PROPERTIES
    LABELS "integration;gui;track-revamp;four-peer;fake-audio;shared-content;wav"
    TIMEOUT 120 PROCESSORS 4)
set_tests_properties(jam2_track_revamp_units PROPERTIES
    LABELS "unit;gui;track-revamp;recording;wav" TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
set_tests_properties(jam2_four_track_seek_integration PROPERTIES
    LABELS "integration;gui;track-revamp;four-peer;network-impairment;fake-audio;transport"
    TIMEOUT 30 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set_tests_properties(jam2_four_track_edit_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    set_tests_properties(jam2_track_revamp_units jam2_four_track_seek_integration
        jam2_track_shortcut_labels_units jam2_trackpad_scroll_units jam2_track_recording_controls_units PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
    set_tests_properties(jam2_track_revamp_units jam2_four_track_seek_integration
        jam2_track_shortcut_labels_units jam2_trackpad_scroll_units jam2_track_recording_controls_units PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Widgets>")
endif()
set_property(TEST jam2_transport_recovery_units jam2_four_transport_recovery_integration jam2_audio_device_processing_units jam2_core_boundary_units jam2_gui_loopback_recorder_units
    jam2_workspace_state_units jam2_four_performance_integration jam2_looper_project_units jam2_prepared_mix_renderer_units
    jam2_track_recording_workflow_units jam2_project_persistence_units
    jam2_track_workspace_support_units jam2_control_wire_units jam2_jam_sync_policy_units
    jam2_four_loopback_sync_auto_integration jam2_four_loopback_sync_manual_integration
    APPEND PROPERTY LABELS "track-revamp")
add_custom_target(jam2_tests_track_revamp DEPENDS jam2 jam2_track_revamp_tests jam2_transport_recovery_tests
    jam2_looper_project_tests jam2_prepared_mix_renderer_tests
    jam2_track_recording_workflow_tests jam2_project_persistence_tests
    jam2_track_workspace_support_tests jam2_control_wire_tests jam2_jam_sync_policy_tests jam2_four_gui_modal_integration
    jam2_workspace_state_tests jam2_four_performance_integration jam2_audio_device_processing_tests jam2_core_boundary_tests jam2_gui_loopback_recorder_tests)
add_dependencies(jam2_tests_gui jam2_track_revamp_tests)
add_dependencies(jam2_tests_unit jam2_track_revamp_tests)
add_dependencies(jam2_tests_all jam2_track_revamp_tests)

add_test(NAME jam2_four_empty_loop_start_integration COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
    "${JAM2_TEST_PUBLIC_EXECUTABLE}" empty-loop-start)
add_test(NAME jam2_four_empty_loop_bounds_integration COMMAND $<TARGET_FILE:jam2_four_gui_modal_integration>
    "${JAM2_TEST_PUBLIC_EXECUTABLE}" empty-loop-bounds)
set_tests_properties(jam2_four_empty_loop_start_integration jam2_four_empty_loop_bounds_integration PROPERTIES
    LABELS "integration;gui;track-revamp;four-peer;fake-audio;recording;transport;shared-content;wav"
    TIMEOUT 120 PROCESSORS 4)
if(WIN32)
    set_tests_properties(jam2_four_empty_loop_start_integration jam2_four_empty_loop_bounds_integration PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
