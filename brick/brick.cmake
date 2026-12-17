# A recomp module's handheld build (aarch64): included by deadstation_module (module.cmake) after psxrecomp_add_game_runtime.
# The Vulkan presenter shows the runtime's frames (host.cpp, patch 0007); no desktop OpenGL there
# (gl_absent.c). DEADSTATION_VULKAN_INCLUDE: the folder with the Vulkan headers (tools/build-module.sh).
if(NOT DEADSTATION_VULKAN_INCLUDE OR NOT EXISTS "${DEADSTATION_VULKAN_INCLUDE}/vulkan/vulkan.hpp")
    message(FATAL_ERROR "DEADSTATION_VULKAN_INCLUDE: the folder with the Vulkan headers (vulkan/vulkan.hpp)")
endif()
set(_ds_brick "${CMAKE_CURRENT_LIST_DIR}")
find_program(DEADSTATION_GLSLANG glslangValidator NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(_ds_spirv)
foreach(_shader frame.vert frame.frag frame_exact.frag)
    string(REPLACE "." "_" _name ${_shader})
    set(_out ${CMAKE_CURRENT_BINARY_DIR}/deadstation_shaders/${_name}.h)
    add_custom_command(OUTPUT ${_out}
            COMMAND ${DEADSTATION_GLSLANG} -V --quiet --vn ${_name} -o ${_out} ${_ds_brick}/shaders/${_shader}
            DEPENDS ${_ds_brick}/shaders/${_shader})
    list(APPEND _ds_spirv ${_out})
endforeach()
foreach(_shader psx_gpu.vert psx_gpu_flat.frag psx_gpu_tex.frag
        psx_gpu_cached.frag psx_gpu_cached_opaque.frag psx_gpu_world.vert psx_gpu_world.frag psx_gpu_world_opaque.frag psx_gpu_world_edge.frag psx_gpu_world_sky.vert psx_gpu_world_sky.frag psx_gpu_lean.vert psx_gpu_lean.frag psx_gpu_lean_opaque.frag psx_gpu_decode.frag psx_gpu_rect.vert psx_gpu_blit.frag psx_gpu_pack.frag)
    string(REPLACE "." "_" _name ${_shader})
    set(_out ${CMAKE_CURRENT_BINARY_DIR}/deadstation_shaders/${_name}.h)
    add_custom_command(OUTPUT ${_out}
            COMMAND ${DEADSTATION_GLSLANG} -V --quiet -I${_ds_brick}/shaders --vn ${_name} -o ${_out} ${_ds_brick}/shaders/${_shader}
            DEPENDS ${_ds_brick}/shaders/${_shader} ${_ds_brick}/shaders/psx_gpu.glsl
                    ${_ds_brick}/shaders/psx_gpu_cached.glsl ${_ds_brick}/shaders/psx_gpu_lean.glsl)
    list(APPEND _ds_spirv ${_out})
endforeach()
# PSXRecomp's lean CPU timing (patch 0011): whole-instruction cycles and an inline branch check, for the Brick's CPU;
# its GPU drawn by Deadstation's Vulkan (psx_gpu.cpp, patch 0012: PSXRecomp's own Vulkan backend left out)
target_compile_definitions(psx-runtime PRIVATE PSX_LEAN_TIMING=1 PSX_HOST_VK_RENDERER=1)
# The compiled game's lean CPU time charged a block at a time, at each block's leader (patch 0046): its translation
# units, generated an instruction's step at each instruction (the recompiler's default) and psx_slice_block with the
# block's instruction count at each block; not the BIOS's (OpenBIOS_full.c: no block leaders)
get_target_property(_ds_runtime_sources psx-runtime SOURCES)
foreach(_src IN LISTS _ds_runtime_sources)
    if(_src MATCHES "/generated/(overlays_static_[0-9]+|[^/]+_full_[0-9]+)\\.c$")
        set_property(SOURCE "${_src}" TARGET_DIRECTORY psx-runtime APPEND PROPERTY COMPILE_DEFINITIONS PSX_LEAN_BLOCK_CHARGE=1)
    endif()
endforeach()
set(_ds_sources ${_ds_brick}/host.cpp ${_ds_brick}/host_link.cpp ${_ds_brick}/psx_gpu.cpp ${_ds_brick}/video.cpp ${_ds_brick}/panel.cpp
        ${_ds_brick}/device.cpp)
target_sources(psx-runtime PRIVATE ${_ds_sources} ${_ds_brick}/gl_absent.c ${_ds_spirv})
set_source_files_properties(${_ds_sources} PROPERTIES
        INCLUDE_DIRECTORIES "${_ds_brick};${DEADSTATION_VULKAN_INCLUDE};${CMAKE_CURRENT_BINARY_DIR}/deadstation_shaders;${_ds_brick}/../psxrecomp/runtime/include")
# Deadstation starts a module as <exec> <disc>: host_link.cpp makes PSXRecomp's arguments; an H700's motor driven from
# PSXRecomp's rumble (host.cpp); the Vulkan driver opened directly on an H700 (video.cpp)
target_link_options(psx-runtime PRIVATE -Wl,--wrap=main -Wl,--wrap=SDL_GameControllerRumble)
target_link_libraries(psx-runtime PRIVATE ${CMAKE_DL_LIBS})

# A module's own Vulkan code (deadstation_module_layer): deadstation_module's VULKAN_SOURCES, compiled with the Vulkan
# headers and this folder on their include paths
function(deadstation_module_sources)
    target_sources(psx-runtime PRIVATE ${ARGN})
    set_source_files_properties(${ARGN} PROPERTIES
            INCLUDE_DIRECTORIES "${_ds_brick};${DEADSTATION_VULKAN_INCLUDE};${CMAKE_BINARY_DIR}/deadstation_shaders;${_ds_brick}/../psxrecomp/runtime/include")
endfunction()
