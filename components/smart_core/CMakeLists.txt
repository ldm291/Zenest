idf_component_register(SRCS "smart_session.c" "port/smart_machine.c"
                       INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "port" PRIV_REQUIRES esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)

idf_build_get_property(_core_timing TAMANEST_GAMEPLAY_BENCH)
if(_core_timing)
 target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_CORE_TIMING=1)
 target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_timer)
 target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_timer/include")
endif()

if(TAMANEST_SMART_V2 AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_V2=1)
endif()

if(TAMANEST_SMART_TIMER AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_TIMER=1)
endif()

# Experimental Smart-only paths. Keep the interpreter and reference renderer
# when the option is off. No additional profiling in the full app.
if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_SPRITES)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_SPRITES=1)
endif()

if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_V2 AND TAMANEST_SMART_TIMER AND TAMANEST_SMART_REGION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_REGION=1)
endif()

if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_V2 AND TAMANEST_SMART_LEAF)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_LEAF=1)
endif()
if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_SPRITES AND TAMANEST_SMART_BANDS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_BANDS=1)
endif()

# Opt-in only. V4 inherits the V2 fallback and V3 IRQ and PPU paths.
if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_V4)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_V4=1 SMART_V2=1
        SMART_TIMER=1 SMART_REGION=1 SMART_LEAF=1 SMART_SPRITES=1 SMART_BANDS=1)
endif()


# Page-local execution is separate so the standalone AOT build is reproducible.
if(TAMANEST_BOARD STREQUAL "amoled" AND TAMANEST_SMART_V4 AND TAMANEST_SMART_WINDOW)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMART_V4_WINDOW=1)
endif()
