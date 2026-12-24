# Packs a directory of projectM presets into a single binary Qt resource file
# (see ProjectMVisualisation::InitProjectM). Installing one file is much
# faster than installing ~10,000 small ones, especially on Windows.
#
# add_projectm_presets_rcc(<target> <presets_dir> <output_file>)

function(add_projectm_presets_rcc target presets_dir output_file)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  get_filename_component(presets_dir "${presets_dir}" ABSOLUTE)

  # Presets are packed again when one is added, removed or renamed. This file
  # has a hash of the list rather than the build depending on each preset,
  # because some of their names contain [ or ;, which CMake lists can't hold.
  file(GLOB_RECURSE presets RELATIVE "${presets_dir}" "${presets_dir}/*")
  string(SHA256 presets_hash "${presets}")
  set(hash_file "${CMAKE_CURRENT_BINARY_DIR}/projectm-presets.sha256")
  file(CONFIGURE OUTPUT "${hash_file}" CONTENT "${presets_hash}\n")

  set(script "${CMAKE_SOURCE_DIR}/cmake/pack_projectm_presets.py")
  set(qrc_file "${CMAKE_CURRENT_BINARY_DIR}/projectm-presets.qrc")

  add_custom_command(
    OUTPUT "${output_file}"
    COMMAND Python3::Interpreter "${script}" "${presets_dir}"
            "${CMAKE_CURRENT_BINARY_DIR}/projectm-presets" "${qrc_file}"
    COMMAND Qt6::rcc --binary --compress-algo zstd --compress 19
            -o "${output_file}" "${qrc_file}"
    DEPENDS "${script}" "${hash_file}"
    COMMENT "Packing projectM presets into ${output_file}"
    VERBATIM
  )
  add_custom_target(${target} ALL DEPENDS "${output_file}")
endfunction()
