idf_component_register(SRCS "smart_session.c" "port/smart_machine.c"
                       INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "port" PRIV_REQUIRES esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)

idf_build_get_property(_core_timing TAMANEST_GAMEPLAY_BENCH)
if(_core_timing)
 target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_CORE_TIMING=1)
 target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_timer)
 target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_timer/include")
endif()
