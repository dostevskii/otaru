# otaru_add_shaders(<target> <src.comp>...)
# Compiles each source with glslc to ${CMAKE_BINARY_DIR}/bin/shaders/<name>.spv; <target> depends on them.
function(otaru_add_shaders target)
    set(outs)
    foreach(src ${ARGN})
        get_filename_component(name ${src} NAME_WE)
        set(out ${CMAKE_BINARY_DIR}/bin/shaders/${name}.spv)
        add_custom_command(OUTPUT ${out}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/shaders
            COMMAND Vulkan::glslc --target-env=vulkan1.3 -O -MD -MF ${out}.d -o ${out} ${src}
            DEPENDS ${src}
            DEPFILE ${out}.d
            VERBATIM)
        list(APPEND outs ${out})
    endforeach()
    add_custom_target(${target}_shaders DEPENDS ${outs})
    add_dependencies(${target} ${target}_shaders)
endfunction()
