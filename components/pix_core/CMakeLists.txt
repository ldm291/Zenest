idf_component_register(
    SRCS "pix_session.c" "port/pix_cpu.c" "port/pix_hw.c" "port/pix_machine.c"
         "port/pix_ppu.c" "port/pix_audio.c" "port/pix_state.c"
    INCLUDE_DIRS "." "port"
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -Wno-error)

idf_build_get_property(_core_timing TAMANEST_GAMEPLAY_BENCH)
if(_core_timing)
 target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_CORE_TIMING=1)
 target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_timer)
 target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_timer/include")
endif()
