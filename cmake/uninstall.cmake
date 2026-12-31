if(NOT DEFINED MANIFEST OR NOT EXISTS "${MANIFEST}")
    message(FATAL_ERROR "Install manifest not found: ${MANIFEST}")
endif()

set(allowed_suffixes
    "/bin/xkeys"
    "/bin/xkeysd"
    "/bin/xkeys-record"
    "/share/applications/xkeys.desktop"
    "/share/systemd/user/xkeysd.service")

file(READ "${MANIFEST}" manifest_contents)
string(REGEX REPLACE "\r?\n" ";" installed_files "${manifest_contents}")

set(destdir "$ENV{DESTDIR}")
set(validated_targets "")

# Pass 1: validate every manifest entry before deleting any file.
foreach(installed_path IN LISTS installed_files)
    if("${installed_path}" STREQUAL "")
        continue()
    endif()
    if(NOT IS_ABSOLUTE "${installed_path}")
        message(FATAL_ERROR "Refusing non-absolute manifest entry: ${installed_path}")
    endif()
    set(normalized "${installed_path}")
    cmake_path(NORMAL_PATH normalized)
    if(NOT "${normalized}" STREQUAL "${installed_path}")
        message(FATAL_ERROR "Refusing unnormalized manifest entry: ${installed_path}")
    endif()

    set(matched FALSE)
    foreach(suffix IN LISTS allowed_suffixes)
        string(LENGTH "${suffix}" suffix_len)
        string(LENGTH "${installed_path}" path_len)
        if(path_len GREATER_EQUAL suffix_len)
            math(EXPR start_pos "${path_len} - ${suffix_len}")
            string(SUBSTRING "${installed_path}" "${start_pos}" "${suffix_len}" tail)
            if("${tail}" STREQUAL "${suffix}")
                set(matched TRUE)
                break()
            endif()
        endif()
    endforeach()
    if(NOT matched)
        message(FATAL_ERROR "Refusing to remove unexpected manifest entry: ${installed_path}")
    endif()

    set(target_path "${destdir}${installed_path}")
    if(IS_DIRECTORY "${target_path}" AND NOT IS_SYMLINK "${target_path}")
        message(FATAL_ERROR "Refusing to remove directory: ${target_path}")
    endif()
    list(APPEND validated_targets "${target_path}")
endforeach()

# Pass 2: remove validated targets and verify removal succeeded.
foreach(target_path IN LISTS validated_targets)
    if(EXISTS "${target_path}" OR IS_SYMLINK "${target_path}")
        message(STATUS "Removing ${target_path}")
        file(REMOVE "${target_path}")
        if(EXISTS "${target_path}" OR IS_SYMLINK "${target_path}")
            message(FATAL_ERROR "Failed to remove ${target_path}")
        endif()
    else()
        message(STATUS "Already absent: ${target_path}")
    endif()
endforeach()
