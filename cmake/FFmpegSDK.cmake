find_package(Python3 3.12 REQUIRED COMPONENTS Interpreter)
file(READ "${PROJECT_SOURCE_DIR}/cmake/ffmpeg-lock.json" _ffmpeg_lock)
string(JSON AFC_FFMPEG_BUILD GET "${_ffmpeg_lock}" build)
if(WIN32)
    set(_ffmpeg_platform windows-x64)
else()
    set(_ffmpeg_platform linux-x64)
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
        NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    message(FATAL_ERROR "The locked FFmpeg SDK requires x86_64.")
endif()
if(NOT DEFINED FFmpeg_ROOT)
    if(DEFINED ENV{FFmpeg_ROOT})
        set(FFmpeg_ROOT "$ENV{FFmpeg_ROOT}")
    else()
        set(FFmpeg_ROOT "${PROJECT_SOURCE_DIR}/external/ffmpeg/${AFC_FFMPEG_BUILD}/${_ffmpeg_platform}")
    endif()
endif()
file(TO_CMAKE_PATH "${FFmpeg_ROOT}" FFmpeg_ROOT)
set(FFmpeg_ROOT "${FFmpeg_ROOT}" CACHE PATH "Verified locked FFmpeg SDK" FORCE)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/prepare_ffmpeg.py"
        --verify-only --platform "${_ffmpeg_platform}" --root "${FFmpeg_ROOT}"
    RESULT_VARIABLE _ffmpeg_verified OUTPUT_VARIABLE _ffmpeg_message ERROR_VARIABLE _ffmpeg_error)
if(NOT _ffmpeg_verified STREQUAL "0")
    message(FATAL_ERROR "${_ffmpeg_error}\nRun python tools/prepare_ffmpeg.py before configuring. "
        "Remove a stale FFmpeg_ROOT cache value or select the restored SDK with -DFFmpeg_ROOT:PATH=<path>.")
endif()
set(_ffmpeg_include_dir "${FFmpeg_ROOT}/include")
set(_ffmpeg_library_dir "${FFmpeg_ROOT}/lib")
set(_ffmpeg_binary_dir "${FFmpeg_ROOT}/bin")
set(_ffmpeg_suffix "")
if(WIN32)
    set(_ffmpeg_suffix ".exe")
endif()
# Assign exact paths even when a previous CMake cache selected tools from PATH.
set(FFMPEG_EXECUTABLE "${_ffmpeg_binary_dir}/ffmpeg${_ffmpeg_suffix}" CACHE FILEPATH "Locked FFmpeg tool" FORCE)
set(FFPROBE_EXECUTABLE "${_ffmpeg_binary_dir}/ffprobe${_ffmpeg_suffix}" CACHE FILEPATH "Locked FFprobe tool" FORCE)
configure_file("${PROJECT_SOURCE_DIR}/cmake/FFmpegBuild.h.in"
    "${PROJECT_BINARY_DIR}/generated/FFmpegBuild.h" @ONLY)

# Targets sharing an output directory share one staging target, so parallel builds never copy the same file twice.
function(afc_stage_ffmpeg_runtime target)
    if(NOT WIN32)
        set_target_properties("${target}" PROPERTIES
            BUILD_RPATH "$ORIGIN/../lib/AudioLibraryToolkit"
            INSTALL_RPATH "$ORIGIN/../lib/AudioLibraryToolkit"
            BUILD_WITH_INSTALL_RPATH TRUE)
    endif()
    get_target_property(_runtime_output_dir "${target}" RUNTIME_OUTPUT_DIRECTORY)
    if(_runtime_output_dir)
        message(FATAL_ERROR "afc_stage_ffmpeg_runtime expects '${target}' in its default output directory.")
    endif()
    get_target_property(_binary_dir "${target}" BINARY_DIR)
    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(_output_dir "${_binary_dir}")
    if(_multi_config)
        string(APPEND _output_dir "/$<CONFIG>")
    endif()
    string(MD5 _directory_key "${_binary_dir}")
    set(_stage_target "afc_ffmpeg_runtime_${_directory_key}")
    if(NOT TARGET "${_stage_target}")
        set(_runtime_files "${FFMPEG_EXECUTABLE}" "${FFPROBE_EXECUTABLE}")
        if(WIN32)
            list(APPEND _runtime_files ${_ffmpeg_runtime_dlls})
        endif()
        set(_staged_files)
        foreach(_runtime_file IN LISTS _runtime_files)
            get_filename_component(_runtime_name "${_runtime_file}" NAME)
            list(APPEND _staged_files "${_output_dir}/${_runtime_name}")
        endforeach()
        set(_patch_commands)
        if(NOT WIN32)
            set(_patch_commands
                COMMAND "${PATCHELF_EXECUTABLE}" --set-rpath "$ORIGIN/../lib/AudioLibraryToolkit"
                    "${_output_dir}/ffmpeg"
                COMMAND "${PATCHELF_EXECUTABLE}" --set-rpath "$ORIGIN/../lib/AudioLibraryToolkit"
                    "${_output_dir}/ffprobe")
        endif()
        add_custom_command(OUTPUT ${_staged_files}
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_output_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy ${_runtime_files} "${_output_dir}"
            ${_patch_commands}
            DEPENDS ${_runtime_files}
            COMMENT "Staging FFmpeg runtime in ${_binary_dir}"
            VERBATIM)
        add_custom_target("${_stage_target}" DEPENDS ${_staged_files})
    endif()
    add_dependencies("${target}" "${_stage_target}")
endfunction()
