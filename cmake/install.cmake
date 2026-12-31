include(GNUInstallDirs)

set(_xkeys_packaging_script "${CMAKE_BINARY_DIR}/cmake/install_packaging.cmake")
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/install_packaging.cmake.in"
    "${_xkeys_packaging_script}"
    @ONLY)

install(TARGETS xkeys xkeysd xkeys-record
    COMPONENT xkeys
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE
        GROUP_READ GROUP_EXECUTE
        WORLD_READ WORLD_EXECUTE)

install(SCRIPT "${_xkeys_packaging_script}" COMPONENT xkeys)

add_custom_target(uninstall
    COMMAND "${CMAKE_COMMAND}"
        "-DMANIFEST=${CMAKE_BINARY_DIR}/install_manifest.txt"
        -P "${CMAKE_CURRENT_LIST_DIR}/uninstall.cmake"
    COMMENT "Removing installed xkeys files (preserving user profiles)"
    VERBATIM)
