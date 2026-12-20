idf_component_register(SRCS "main.cpp" "CemCore.cpp" "Journal.cpp" "P3Retest.cpp" "p2_bench.cpp"
                            "P1Bench.cpp"
                            "P1AltSearchApp.cpp" "P1Memory.cpp"
                            "P1RankValidation.cpp"
                            "P1PairHoldout.cpp"
                            "P1PairRank.cpp"
                            "P1AdaptiveRank.cpp"
                            "P1PrefixSweep.cpp"
                            "P1PacingPilot.cpp"
                            "P1All100Rank.cpp"
                            "P1DepthSearch.cpp"
                            "P1Search.cpp" "P1SearchApp.cpp" "P1Transfer.cpp"
                            "P1UsbCodec.cpp" "P1Vault.cpp"
                            "P2SearchApp.cpp" "p2_search.cpp" "p2_fram_journal.cpp"
                            "CommandJsonParsers.cpp" "P1StatusJson.cpp" "P1ValidationJson.cpp"
                            "E2Frames.cpp" "E2Store.cpp" "E2Loaders.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_driver_twai esp_driver_gpio esp_driver_rmt esp_driver_usb_serial_jtag
             esp_driver_uart esp_rom esp_hw_support bt nvs_flash esp_timer mbedtls
             esp_app_format)
if(NOT DEFINED CEM_RGB_GPIO)
    # The supplied DevKitC-1 is v1.0 (GPIO48); v1.1 users can override 38.
    set(CEM_RGB_GPIO 48)
endif()
if(NOT CEM_RGB_GPIO STREQUAL "38" AND NOT CEM_RGB_GPIO STREQUAL "48")
    message(FATAL_ERROR "CEM_RGB_GPIO must be 38 (DevKitC-1 v1.1) or 48 (v1.0)")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE CEM_RGB_GPIO=${CEM_RGB_GPIO})
if(NOT DEFINED P2_RMT_RX_GPIO)
    set(P2_RMT_RX_GPIO 5)
endif()
if(NOT P2_RMT_RX_GPIO STREQUAL "5" AND NOT P2_RMT_RX_GPIO STREQUAL "6")
    message(FATAL_ERROR "P2_RMT_RX_GPIO must be 5 (shared RXD) or 6 (separate RXD tap)")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE P2_RMT_RX_GPIO=${P2_RMT_RX_GPIO})
if(NOT DEFINED P2_SEARCH_EXPERIMENTAL)
    set(P2_SEARCH_EXPERIMENTAL 1)
endif()
if(NOT P2_SEARCH_EXPERIMENTAL STREQUAL "0" AND NOT P2_SEARCH_EXPERIMENTAL STREQUAL "1")
    message(FATAL_ERROR "P2_SEARCH_EXPERIMENTAL must be 0 or 1")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE P2_SEARCH_EXPERIMENTAL=${P2_SEARCH_EXPERIMENTAL})
if(NOT DEFINED P2_TURBO_EXPERIMENTAL_ENABLE)
    set(P2_TURBO_EXPERIMENTAL_ENABLE 1)
endif()
if(NOT P2_TURBO_EXPERIMENTAL_ENABLE STREQUAL "0" AND
   NOT P2_TURBO_EXPERIMENTAL_ENABLE STREQUAL "1")
    message(FATAL_ERROR "P2_TURBO_EXPERIMENTAL_ENABLE must be 0 or 1")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    P2_TURBO_EXPERIMENTAL_ENABLE=${P2_TURBO_EXPERIMENTAL_ENABLE})
if(NOT DEFINED P1_NATIVE_SEARCH_ENABLE)
    # Enable the P1 depth worker and legacy three-plus-three search route;
    # their checkpoint records are isolated from P2 storage.
    set(P1_NATIVE_SEARCH_ENABLE 1)
endif()
if(NOT P1_NATIVE_SEARCH_ENABLE STREQUAL "0" AND
   NOT P1_NATIVE_SEARCH_ENABLE STREQUAL "1")
    message(FATAL_ERROR "P1_NATIVE_SEARCH_ENABLE must be 0 or 1")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    P1_NATIVE_SEARCH_ENABLE=${P1_NATIVE_SEARCH_ENABLE})

# Production Bench and guarded OBD2 Identify make bounded 50 90 -> 50 96
# observations and treat a repeated reply as an apparent ID1 token, not a
# verified serial. OBD2 can use a manual physical label after a clean
# unsupported reply and a successful same-part live 50 88 recheck. This flag
# only exposes the separate raw bench diagnostic command.
if(NOT DEFINED CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE)
    set(CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE 0)
endif()
if(NOT CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE STREQUAL "0" AND
   NOT CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE STREQUAL "1")
    message(FATAL_ERROR "CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE must be 0 or 1")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE=${CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE})

# Keep the timing-critical P2 worker optimized for throughput while allowing
# the rest of the command and diagnostics code to use the project-wide -Os.
# Optimizing every source at -O2 overflows the fixed 1 MiB app partition.
set_source_files_properties(p2_search.cpp p2_bench.cpp P2SearchApp.cpp
    PROPERTIES COMPILE_OPTIONS "-O2")
