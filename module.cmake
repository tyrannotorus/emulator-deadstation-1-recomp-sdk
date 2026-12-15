# A recomp module's build, the same for every module. Its CMakeLists.txt is:
#
#   cmake_minimum_required(VERSION 3.20)
#   project(MyGameRecomp LANGUAGES C CXX)
#   include(sdk/module.cmake)
#   deadstation_module(EXE SLUS_123.45 TITLE "My Game recomp module" PLAYERS 2 SOURCES src/plugin.cpp)
#
# EXE: the boot file's name (generated/<EXE>_dispatch.c and _full_*.c: the game's C, from the builder's own disc);
# TITLE: the window's, which names the executable (module.cfg's exec: its letters and digits, the rest _); PLAYERS: the
# pads it takes; SOURCES: its plugin. Its own drawing: SHADERS DIR FILE... (each file in DIR into
# <file_name_with_underscores>.h, a uint32_t array of that name) and, on the handheld's build only, VULKAN_SOURCES FILE...
# (code built with the Vulkan headers: a layer, deadstation_module_layer). Its overlays, captured (overlays/), are baked into generated/overlays_static.c
# by tools/build-module.sh; its package (mods/preloaded) turns its plugin on.
set(PSXRECOMP_ROOT "${CMAKE_CURRENT_LIST_DIR}/psxrecomp" CACHE PATH "Path to psxrecomp")
if(NOT EXISTS "${PSXRECOMP_ROOT}/runtime/runtime.cmake")
    message(FATAL_ERROR "PSXRecomp is missing: ${PSXRECOMP_ROOT}/runtime/runtime.cmake "
        "(git submodule update --init sdk; git -C sdk submodule update --init psxrecomp; sdk/tools/prepare-psxrecomp.sh)")
endif()
set(PSX_RECOMP_UI OFF CACHE BOOL "No recomp-ui" FORCE)
include("${PSXRECOMP_ROOT}/runtime/runtime.cmake")
set(DEADSTATION_SDK "${CMAKE_CURRENT_LIST_DIR}")

# A module's own shaders (deadstation_world_shaders, a layer's): each FILE in DIR into <file_name_with_underscores>.h, a
# uint32_t array of that name (SPIR-V), for any source of the module to include. Made for a PC build too, where they're
# handed to calls that do nothing.
find_program(DEADSTATION_GLSLANG glslangValidator NO_CMAKE_FIND_ROOT_PATH REQUIRED)
function(deadstation_module_shaders _dir)
    set(_outs)
    foreach(_shader ${ARGN})
        string(REPLACE "." "_" _name ${_shader})
        set(_out ${CMAKE_BINARY_DIR}/deadstation_shaders/${_name}.h)
        file(GLOB _includes ${_dir}/*.glsl)
        add_custom_command(OUTPUT ${_out}
                COMMAND ${DEADSTATION_GLSLANG} -V --quiet -I${_dir} -I${DEADSTATION_SDK}/brick/shaders --vn ${_name} -o ${_out} ${_dir}/${_shader}
                DEPENDS ${_dir}/${_shader} ${_includes})
        list(APPEND _outs ${_out})
    endforeach()
    target_sources(psx-runtime PRIVATE ${_outs})
    target_include_directories(psx-runtime PRIVATE ${CMAKE_BINARY_DIR}/deadstation_shaders)
endfunction()

macro(deadstation_module)
    cmake_parse_arguments(_dsm "" "EXE;TITLE;PLAYERS" "SOURCES;SHADERS;VULKAN_SOURCES" ${ARGN})
    if(NOT _dsm_EXE OR NOT _dsm_TITLE OR NOT _dsm_SOURCES)
        message(FATAL_ERROR "deadstation_module: EXE, TITLE and SOURCES are needed")
    endif()
    if(NOT _dsm_PLAYERS)
        set(_dsm_PLAYERS 1)
    endif()
    set(_dsm_mods "${CMAKE_CURRENT_SOURCE_DIR}/mods/preloaded")
    if(NOT IS_DIRECTORY "${_dsm_mods}")
        set(_dsm_mods "NONE")
    endif()
    psxrecomp_add_game_runtime(psx-runtime
        PRELOADED_MODS_DIR "${_dsm_mods}"
        WINDOW_TITLE "${_dsm_TITLE}"
        DEFAULT_GAME_CONFIG_PATH "game.toml"
        MAX_PLAYERS ${_dsm_PLAYERS}
        # (optional until the first bake has made it; before GEN_FULL_GLOB, whose list would take it as another glob)
        GAME_OVERLAY_STATIC_C "${CMAKE_CURRENT_SOURCE_DIR}/generated/overlays_static.c"
        APP_ICON "${PSXRECOMP_ROOT}/assets/psxrecomp.ico"
        GEN_MARKER "generated/${_dsm_EXE}_dispatch.c"
        GEN_FULL_GLOB "generated/${_dsm_EXE}_full_*.c")
    # the plugin, and the SDK's PlayStation libraries as host code and frame-loop services (brick/psx_sdk.h, frame.h)
    target_sources(psx-runtime PRIVATE ${_dsm_SOURCES} "${DEADSTATION_SDK}/brick/psx_sdk.cpp" "${DEADSTATION_SDK}/brick/psx_disc.cpp"
            "${DEADSTATION_SDK}/brick/frame.cpp")
    # the handheld: the presenter, the panel, the GPU in Vulkan (brick/brick.cmake); a PC build: the port layer's calls as
    # nothing (pc/port.cpp), the runtime's own picture
    if(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
        include("${DEADSTATION_SDK}/brick/brick.cmake")
    else()
        target_sources(psx-runtime PRIVATE "${DEADSTATION_SDK}/pc/port.cpp")
    endif()
    if(_dsm_SHADERS)
        list(POP_FRONT _dsm_SHADERS _dsm_shader_dir)
        if(NOT IS_ABSOLUTE "${_dsm_shader_dir}")
            set(_dsm_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/${_dsm_shader_dir}")
        endif()
        deadstation_module_shaders("${_dsm_shader_dir}" ${_dsm_SHADERS})
    endif()
    if(_dsm_VULKAN_SOURCES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
        list(TRANSFORM _dsm_VULKAN_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" REGEX "^[^/]")
        deadstation_module_sources(${_dsm_VULKAN_SOURCES})
    endif()
    # the game's settings beside the executable, for a run from the build folder
    foreach(_dsm_config game.toml game_options.toml)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_dsm_config}")
            add_custom_command(TARGET psx-runtime POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/${_dsm_config}"
                    "$<TARGET_FILE_DIR:psx-runtime>/${_dsm_config}"
                VERBATIM)
        endif()
    endforeach()
endmacro()
