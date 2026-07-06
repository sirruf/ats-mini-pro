# TFT_eSPI as an ESP-IDF component for ats-mini-pro.
# Config comes from our tft_setup.h (Setup206, ST7789 8-bit parallel), force-included
# into every TU that pulls TFT_eSPI.h, with USER_SETUP_LOADED so the library skips its
# default User_Setup.h. PUBLIC so `main` (which includes TFT_eSPI.h via Common.h) sees
# the identical configuration.
idf_component_register(SRCS "TFT_eSPI.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES arduino-esp32)

target_compile_definitions(${COMPONENT_LIB} PUBLIC USER_SETUP_LOADED=1)
target_compile_options(${COMPONENT_LIB} PUBLIC
    "SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/tft_setup.h")

# Third-party library: don't let inherited -Werror fail the build on its warnings.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)
