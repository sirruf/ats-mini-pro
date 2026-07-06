# arduino-libraries NTPClient (v3.2.1) as an ESP-IDF component. Uses Arduino WiFiUdp.
idf_component_register(SRCS "NTPClient.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES arduino-esp32)
