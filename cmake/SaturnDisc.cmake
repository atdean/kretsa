# saturn_add_disc(<name>
#     PROGRAM <executable target>
#     TITLE <string> [VERSION V1.000] [RELEASE_DATE YYYYMMDD]
#     [FILES <file>...]          copied to the disc root
#     [DIRECTORIES <dir>...]     copied to the disc root (contents keep their folder name)
#     [MASTER_STACK addr] [SLAVE_STACK addr] [FIRST_READ_ADDR addr])
#
# Builds <name>.iso + <name>.cue in the build directory, using libyaul's own
# make-ip / make-iso / make-cue tools, so the image matches what a stock
# libyaul Makefile project would produce.

find_program(XORRISOFS xorrisofs REQUIRED)

function(saturn_add_disc name)
    cmake_parse_arguments(D "" "PROGRAM;TITLE;VERSION;RELEASE_DATE;MASTER_STACK;SLAVE_STACK;FIRST_READ_ADDR"
                          "FILES;DIRECTORIES" ${ARGN})
    set(defaults VERSION V1.000 RELEASE_DATE 20261214 MASTER_STACK 0x06004000
                 SLAVE_STACK 0x06001E00 FIRST_READ_ADDR 0x06004000)
    while(defaults)
        list(POP_FRONT defaults key value)
        if(NOT D_${key})
            set(D_${key} ${value})
        endif()
    endwhile()

    # Rebuild the image when anything in the copied directories changes.
    set(dir_deps)
    foreach(d IN LISTS D_DIRECTORIES)
        file(GLOB_RECURSE files CONFIGURE_DEPENDS "${d}/*")
        list(APPEND dir_deps ${files})
    endforeach()

    # The stack symbols libyaul's crt0 expects (ip.bin.mk does the same).
    target_link_options(${D_PROGRAM} PRIVATE
        "-Wl,--defsym=___master_stack=${D_MASTER_STACK}"
        "-Wl,--defsym=___slave_stack=${D_SLAVE_STACK}"
        "-Wl,-Map,$<TARGET_FILE_DIR:${D_PROGRAM}>/${D_PROGRAM}.map")
    set_target_properties(${D_PROGRAM} PROPERTIES SUFFIX ".elf")

    set(work "${CMAKE_CURRENT_BINARY_DIR}/${name}-disc")
    set(cd   "${work}/cd")
    set(bin  "${work}/${D_PROGRAM}.bin")
    set(env  ${CMAKE_COMMAND} -E env
             YAUL_INSTALL_ROOT=${YAUL_INSTALL_ROOT}
             YAUL_ARCH_SH_PREFIX=${YAUL_ARCH_SH_PREFIX}
             MAKE_ISO_XORRISOFS=${XORRISOFS})

    list(TRANSFORM D_FILES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" REGEX "^[^/]")
    set(copy_cmds)
    foreach(f IN LISTS D_FILES)
        list(APPEND copy_cmds COMMAND ${CMAKE_COMMAND} -E copy_if_different "${f}" "${cd}/")
    endforeach()
    foreach(d IN LISTS D_DIRECTORIES)
        get_filename_component(dn "${d}" NAME)
        list(APPEND copy_cmds COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${d}" "${cd}/${dn}")
    endforeach()

    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${name}.iso" "${CMAKE_CURRENT_BINARY_DIR}/${name}.cue"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${cd}" "${work}/audio-tracks"
        COMMAND ${CMAKE_OBJCOPY} -O binary "$<TARGET_FILE:${D_PROGRAM}>" "${bin}"
        COMMAND ${env} "${YAUL_INSTALL_ROOT}/bin/make-ip" "${bin}"
                "${D_VERSION}" ${D_RELEASE_DATE} JTUBKAEL JAMKST "${D_TITLE}"
                ${D_MASTER_STACK} ${D_SLAVE_STACK} ${D_FIRST_READ_ADDR} 0
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${bin}" "${cd}/A.BIN"
        ${copy_cmds}
        COMMAND ${env} "${YAUL_INSTALL_ROOT}/bin/make-iso" "${cd}" "${work}/IP.BIN"
                "${CMAKE_CURRENT_BINARY_DIR}" "${name}"
        COMMAND ${env} "${YAUL_INSTALL_ROOT}/bin/make-cue" "${work}/audio-tracks"
                "${CMAKE_CURRENT_BINARY_DIR}/${name}.iso"
        DEPENDS ${D_PROGRAM} ${D_FILES} ${dir_deps}
        COMMENT "Building ${name}.iso / ${name}.cue"
        VERBATIM)
    add_custom_target(${name}_disc ALL
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/${name}.iso" "${CMAKE_CURRENT_BINARY_DIR}/${name}.cue")
endfunction()
