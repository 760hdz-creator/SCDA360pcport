# Fonts with Cyrillic for Russian text (#43, magma_font.cpp), embedded as C arrays. OFL: fonts/OFL-*.txt.
set(SCDA_FONT_SOURCES)
foreach(font RussoOne-cyr RobotoCondensedMedium-cyr)
    string(MAKE_C_IDENTIFIER "${font}" id)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/embed_${id}.c")
    add_custom_command(OUTPUT "${out}"
        COMMAND "${CMAKE_COMMAND}" -DIN=${CMAKE_CURRENT_SOURCE_DIR}/fonts/${font}.ttf -DOUT=${out} -DNAME=${id} -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_file.cmake"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fonts/${font}.ttf" "${CMAKE_CURRENT_SOURCE_DIR}/embed_file.cmake")
    list(APPEND SCDA_FONT_SOURCES "${out}")
endforeach()
