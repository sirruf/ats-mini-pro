# PU2CLR SI4735 (v2.1.8) as an ESP-IDF component. Uses Arduino Wire/pgmspace.
idf_component_register(SRCS "src/SI4735.cpp"
                    INCLUDE_DIRS "src"
                    REQUIRES arduino-esp32)

# Third-party library: don't let inherited -Werror fail the build on its warnings.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)
