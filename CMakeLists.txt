cmake_minimum_required(VERSION 3.25)
project(xkeys VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_AUTOMOC ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR "xkeys supports GCC and Clang on Linux.")
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Werror -fstack-protector-strong)
add_compile_definitions($<$<NOT:$<CONFIG:Debug>>:_FORTIFY_SOURCE=3>)
add_link_options(-Wl,-z,relro,-z,now)

option(XKEYS_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(XKEYS_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                        -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core DBus Gui Network Qml Quick QuickControls2 Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUDEV REQUIRED IMPORTED_TARGET libudev)
pkg_check_modules(LIBEVDEV REQUIRED IMPORTED_TARGET libevdev)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
qt_standard_project_setup(REQUIRES 6.12)

enable_testing()
add_executable(xkeys_build_smoke tests/build_smoke.cpp)
target_link_libraries(xkeys_build_smoke PRIVATE Qt6::Core Qt6::Test)
add_test(NAME build_smoke COMMAND xkeys_build_smoke)

add_library(xkeys_core STATIC
    src/core/device_spec.cpp
    src/core/profile_store.cpp
    src/core/remapper.cpp
    src/ipc/endpoint.cpp
    src/ipc/protocol.cpp)
target_include_directories(xkeys_core PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(xkeys_core PUBLIC Qt6::Core Qt6::Network)

add_executable(xkeys_profile_test tests/core/profile_test.cpp)
target_link_libraries(xkeys_profile_test PRIVATE xkeys_core Qt6::Test)
add_test(NAME profiles COMMAND xkeys_profile_test)
set_tests_properties(profiles PROPERTIES LABELS profiles TIMEOUT 30)

add_executable(xkeys_remapper_test tests/core/remapper_test.cpp)
target_link_libraries(xkeys_remapper_test PRIVATE xkeys_core Qt6::Test)
add_test(NAME remapper COMMAND xkeys_remapper_test)
set_tests_properties(remapper PROPERTIES LABELS remapper TIMEOUT 30)

add_library(xkeys_recorder STATIC src/service/shortcut_recorder.cpp)
target_include_directories(xkeys_recorder PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(xkeys_recorder PUBLIC Qt6::Core)

add_library(xkeys_linux_input STATIC src/linux/evdev_group.cpp)
target_include_directories(xkeys_linux_input PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(xkeys_linux_input PUBLIC Qt6::Core
    PRIVATE PkgConfig::LIBEVDEV PkgConfig::LIBUDEV)

add_library(xkeys_keyboard_inventory STATIC src/linux/keyboard_inventory.cpp)
target_link_libraries(xkeys_keyboard_inventory PUBLIC xkeys_recorder xkeys_linux_input
    PRIVATE PkgConfig::LIBEVDEV PkgConfig::LIBUDEV)

add_library(xkeys_keyboard_capture STATIC src/linux/keyboard_capture.cpp)
target_link_libraries(xkeys_keyboard_capture PUBLIC xkeys_keyboard_inventory
    PRIVATE PkgConfig::LIBEVDEV)

add_library(xkeys_tartarus_device STATIC src/linux/tartarus_device.cpp)
target_link_libraries(xkeys_tartarus_device PUBLIC xkeys_linux_input PRIVATE PkgConfig::LIBUDEV)

add_library(xkeys_pad_capture STATIC
    src/linux/device_discovery.h src/linux/device_discovery.cpp
    src/linux/sleep_monitor.h src/linux/sleep_monitor.cpp
    src/linux/tartarus_port.h src/linux/tartarus_port.cpp
    src/linux/uinput_output.h src/linux/uinput_output.cpp
    src/linux/pad_capture_cli.h src/linux/pad_capture_cli.cpp
    src/linux/pad_observation.cpp)
target_link_libraries(xkeys_pad_capture PUBLIC xkeys_tartarus_device
    PRIVATE Qt6::DBus PkgConfig::LIBEVDEV PkgConfig::LIBUDEV)

add_library(xkeys_session STATIC src/service/session.h src/service/session.cpp)
target_link_libraries(xkeys_session PUBLIC xkeys_core xkeys_pad_capture)

add_executable(xkeysd src/service/main.cpp)
target_link_libraries(xkeysd PRIVATE xkeys_session)
target_compile_definitions(xkeysd PRIVATE XKEYS_VERSION="${PROJECT_VERSION}")

add_executable(xkeys_pad_capture_test tests/service/pad_capture_test.cpp)
target_link_libraries(xkeys_pad_capture_test PRIVATE xkeys_pad_capture Qt6::Test)
add_dependencies(xkeys_pad_capture_test xkeysd)
add_test(NAME pad_capture COMMAND xkeys_pad_capture_test)
set_tests_properties(pad_capture PROPERTIES LABELS "session;device-identity" TIMEOUT 30)

add_executable(xkeys_session_test tests/service/session_test.cpp)
target_link_libraries(xkeys_session_test PRIVATE xkeys_session Qt6::Test)
add_test(NAME session_test COMMAND xkeys_session_test)
set_tests_properties(session_test PROPERTIES LABELS session TIMEOUT 30)

add_executable(xkeys_profile_activation_test tests/service/profile_activation_test.cpp)
target_link_libraries(xkeys_profile_activation_test PRIVATE xkeys_session Qt6::Test)
add_test(NAME profile_activation COMMAND xkeys_profile_activation_test)
set_tests_properties(profile_activation PROPERTIES LABELS "activation;output" TIMEOUT 30)

add_executable(xkeys-device-report tools/xkeys-device-report.cpp)
target_link_libraries(xkeys-device-report PRIVATE xkeys_tartarus_device)

add_executable(xkeys-output-observer tools/xkeys-output-observer.cpp)
target_link_libraries(xkeys-output-observer PRIVATE xkeys_pad_capture PkgConfig::LIBUDEV PkgConfig::LIBEVDEV)

add_executable(xkeys_output_test tests/integration/output_test.cpp)
target_link_libraries(xkeys_output_test PRIVATE xkeys_core xkeys_pad_capture Qt6::Test)
add_test(NAME output COMMAND xkeys_output_test)
set_tests_properties(output PROPERTIES LABELS output TIMEOUT 30)

add_executable(xkeys_device_identity_test tests/integration/device_identity_test.cpp)
target_link_libraries(xkeys_device_identity_test PRIVATE xkeys_tartarus_device Qt6::Test)
add_test(NAME device_identity COMMAND xkeys_device_identity_test)
set_tests_properties(device_identity PROPERTIES LABELS device-identity TIMEOUT 30)

add_executable(xkeys_device_discovery_test tests/integration/device_discovery_test.cpp)
target_link_libraries(xkeys_device_discovery_test PRIVATE xkeys_session Qt6::Test)
add_test(NAME device_discovery COMMAND xkeys_device_discovery_test)
set_tests_properties(device_discovery PROPERTIES LABELS discovery TIMEOUT 30)

add_executable(xkeys-record src/service/capture_main.cpp)
target_link_libraries(xkeys-record PRIVATE xkeys_keyboard_capture)

add_library(xkeys_record_ui STATIC
    src/ui/capture_backend.h src/ui/capture_backend.cpp
    src/ui/hyprland_context.h src/ui/hyprland_context.cpp)
target_link_libraries(xkeys_record_ui PUBLIC xkeys_keyboard_inventory
    PRIVATE Qt6::Gui PkgConfig::XKBCOMMON)

add_executable(xkeys_recorder_test tests/core/recorder_test.cpp)
target_link_libraries(xkeys_recorder_test PRIVATE xkeys_recorder Qt6::Test)
add_test(NAME recorder COMMAND xkeys_recorder_test)
set_tests_properties(recorder PROPERTIES LABELS recording TIMEOUT 30)

add_executable(xkeys_capture_test tests/integration/capture_test.cpp)
target_link_libraries(xkeys_capture_test PRIVATE xkeys_keyboard_capture Qt6::Test)
add_test(NAME capture COMMAND xkeys_capture_test)
set_tests_properties(capture PROPERTIES LABELS recording TIMEOUT 30)

add_executable(xkeys_capture_backend_test tests/service/capture_backend_test.cpp)
target_link_libraries(xkeys_capture_backend_test PRIVATE xkeys_record_ui Qt6::Test)
add_test(NAME capture_backend COMMAND xkeys_capture_backend_test)
set_tests_properties(capture_backend PROPERTIES LABELS recording TIMEOUT 30)

add_executable(xkeys_hyprland_context_test tests/core/hyprland_context_test.cpp)
target_link_libraries(xkeys_hyprland_context_test PRIVATE xkeys_record_ui Qt6::Test)
add_test(NAME hyprland_context COMMAND xkeys_hyprland_context_test)
set_tests_properties(hyprland_context PROPERTIES LABELS recording TIMEOUT 30)

set_tests_properties(capture_backend hyprland_context PROPERTIES
    ENVIRONMENT_MODIFICATION "__GLX_VENDOR_LIBRARY_NAME=unset:")

set(demo_qml_files
    qml/Main.qml
    qml/TitleScreen.qml
    qml/ThemedButton.qml
    qml/ThemedDialog.qml
    qml/StatusBadge.qml
    qml/DevicesView.qml
    qml/DeviceProfilesView.qml
    qml/ProfilesView.qml
    qml/NewProfileDialog.qml
    qml/ManageDevicesDialog.qml
    qml/GenericControlList.qml
    qml/Keypad.qml
    qml/TestPopup.qml
    qml/BindingEditor.qml)
foreach(qml_file IN LISTS demo_qml_files)
    get_filename_component(qml_name "${qml_file}" NAME)
    set_source_files_properties("${qml_file}" PROPERTIES QT_RESOURCE_ALIAS "${qml_name}")
endforeach()

qt_add_qml_module(xkeys_ui STATIC
    URI XKeys
    OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/XKeys"
    SOURCES
        src/ui/controller.h src/ui/controller.cpp
        src/ui/recording_session.h src/ui/recording_session.cpp
        src/ui/service_client.h src/ui/service_client.cpp
        src/ui/theme.h src/ui/theme.cpp
    QML_FILES ${demo_qml_files})
target_include_directories(xkeys_ui PRIVATE "${PROJECT_SOURCE_DIR}/src/ui")
target_link_libraries(xkeys_ui PUBLIC xkeys_core xkeys_record_ui Qt6::Quick Qt6::QuickControls2)

qt_add_executable(xkeys src/ui/main.cpp)
target_link_libraries(xkeys PRIVATE xkeys_ui xkeys_uiplugin)
target_compile_definitions(xkeys PRIVATE XKEYS_VERSION="${PROJECT_VERSION}")
add_dependencies(xkeys xkeysd xkeys-record)

add_executable(xkeys_service_demo_test tests/service/demo_test.cpp)
target_link_libraries(xkeys_service_demo_test PRIVATE xkeys_core Qt6::Test)
add_dependencies(xkeys_service_demo_test xkeys)
add_test(NAME service_demo COMMAND xkeys_service_demo_test)
set_tests_properties(service_demo PROPERTIES LABELS demo TIMEOUT 30
    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
    ENVIRONMENT_MODIFICATION "__GLX_VENDOR_LIBRARY_NAME=unset:")

qt_add_executable(xkeys_ui_demo_test tests/ui/demo_test.cpp)
target_include_directories(xkeys_ui_demo_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_ui_demo_test PRIVATE xkeys_ui xkeys_uiplugin Qt6::Test)
add_dependencies(xkeys_ui_demo_test xkeysd)
add_test(NAME ui_demo COMMAND xkeys_ui_demo_test)
set_tests_properties(ui_demo PROPERTIES LABELS demo)

qt_add_executable(xkeys_ui_recording_test tests/ui/recording_test.cpp)
target_include_directories(xkeys_ui_recording_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_ui_recording_test PRIVATE xkeys_ui xkeys_uiplugin Qt6::Test)
add_dependencies(xkeys_ui_recording_test xkeysd)
add_test(NAME ui_recording COMMAND xkeys_ui_recording_test)
set_tests_properties(ui_recording PROPERTIES LABELS "recording;editor")

qt_add_executable(xkeys_ui_test_mode_test tests/ui/test_mode_test.cpp)
target_include_directories(xkeys_ui_test_mode_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_ui_test_mode_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME ui_test_mode COMMAND xkeys_ui_test_mode_test)
set_tests_properties(ui_test_mode PROPERTIES LABELS session)

qt_add_executable(xkeys_ui_profiles_test tests/ui/profiles_test.cpp)
target_include_directories(xkeys_ui_profiles_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_ui_profiles_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME ui_profiles COMMAND xkeys_ui_profiles_test)
set_tests_properties(ui_profiles PROPERTIES LABELS activation)

qt_add_executable(xkeys_ui_binding_editor_test tests/ui/binding_editor_test.cpp)
target_include_directories(xkeys_ui_binding_editor_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_ui_binding_editor_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME ui_binding_editor COMMAND xkeys_ui_binding_editor_test)
set_tests_properties(ui_binding_editor PROPERTIES LABELS editor)

qt_add_executable(xkeys_theme_test tests/ui/theme_test.cpp)
target_include_directories(xkeys_theme_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_theme_test PRIVATE xkeys_ui xkeys_uiplugin Qt6::Test)
add_test(NAME theme COMMAND xkeys_theme_test)
set_tests_properties(theme PROPERTIES LABELS theme TIMEOUT 30
    ENVIRONMENT_MODIFICATION "__GLX_VENDOR_LIBRARY_NAME=unset:")

qt_add_executable(xkeys_layout_test tests/ui/layout_test.cpp)
target_include_directories(xkeys_layout_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_layout_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME layout COMMAND xkeys_layout_test)
set_tests_properties(layout PROPERTIES LABELS "theme;layout")

qt_add_executable(xkeys_navigation_test tests/ui/navigation_test.cpp)
target_include_directories(xkeys_navigation_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_navigation_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME navigation COMMAND xkeys_navigation_test)
set_tests_properties(navigation PROPERTIES LABELS navigation)

qt_add_executable(xkeys_multi_device_ui_test tests/ui/multi_device_ui_test.cpp)
target_include_directories(xkeys_multi_device_ui_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_multi_device_ui_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME multi_device_ui COMMAND xkeys_multi_device_ui_test)
set_tests_properties(multi_device_ui PROPERTIES LABELS multi-device)

qt_add_executable(xkeys_recovery_test tests/integration/recovery_test.cpp)
target_include_directories(xkeys_recovery_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_recovery_test PRIVATE xkeys_ui xkeys_uiplugin xkeys_session Qt6::Test)
add_test(NAME recovery COMMAND xkeys_recovery_test)
set_tests_properties(recovery PROPERTIES LABELS recovery)

set_tests_properties(ui_demo ui_recording ui_test_mode ui_profiles ui_binding_editor layout navigation multi_device_ui recovery PROPERTIES TIMEOUT 30
    ENVIRONMENT
        "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1"
    ENVIRONMENT_MODIFICATION
        "__GLX_VENDOR_LIBRARY_NAME=unset:;QT_IM_MODULE=unset:;QT_IM_MODULES=unset:")

include(cmake/install.cmake)

add_executable(xkeys_install_test tests/integration/install_test.cpp)
target_include_directories(xkeys_install_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_link_libraries(xkeys_install_test PRIVATE xkeys_session Qt6::Test)
target_compile_definitions(xkeys_install_test PRIVATE
    XKEYS_VERSION="${PROJECT_VERSION}"
    XKEYS_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    XKEYS_BUILD_DIR="${PROJECT_BINARY_DIR}"
    XKEYS_INSTALL_PREFIX="${CMAKE_INSTALL_PREFIX}"
    XKEYS_INSTALL_BINDIR="${CMAKE_INSTALL_BINDIR}"
    XKEYS_INSTALL_DATADIR="${CMAKE_INSTALL_DATADIR}"
    XKEYS_CMAKE_COMMAND="${CMAKE_COMMAND}")
add_dependencies(xkeys_install_test xkeys xkeysd xkeys-record)
add_test(NAME install COMMAND xkeys_install_test)
set_tests_properties(install PROPERTIES LABELS install TIMEOUT 30
    ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
    ENVIRONMENT_MODIFICATION "__GLX_VENDOR_LIBRARY_NAME=unset:")

include(cmake/QualityChecks.cmake)
