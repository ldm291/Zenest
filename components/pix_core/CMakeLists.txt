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

idf_build_get_property(_pix_board TAMANEST_BOARD)
if(_pix_board STREQUAL "amoled" AND TAMANEST_PIX_DUAL)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PIX_HOT=1)
endif()

option(TAMANEST_PIX_FAST_SYS "Direct Pix barriers and non-pending BASEPRI" OFF)
if(TAMANEST_PIX_FAST_SYS AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FAST_SYS=1)
    if(TAMANEST_THUMB_BENCH AND _core_timing AND TAMANEST_GLACIER_CFG)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_SYS_AB=1)
    endif()
endif()

option(TAMANEST_PIX_STREAM "Extend read ahead only on long Pix ROM runs" OFF)
if(TAMANEST_PIX_STREAM AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_STREAM=1)
endif()
if(TAMANEST_PIX_FULL_TRIAL AND _core_timing)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_SYS_AB=1 PIX_STREAM_AB=1)
endif()

option(TAMANEST_PIX_FAST_CC "Evaluate EQ/NE and simple conditions in Pix fast_run" OFF)
if(TAMANEST_PIX_FAST_CC AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FAST_CC=1)
endif()
option(TAMANEST_PIX_FAST_BRANCH "Inline Pix Thumb wide branch in fast_run" OFF)
if(TAMANEST_PIX_FAST_BRANCH AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FAST_BRANCH=1)
endif()
option(TAMANEST_PIX_FAST_UMULL "Fast path for Pix UMULL" OFF)
if(TAMANEST_PIX_FAST_UMULL AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FAST_UMULL=1)
endif()

if(TAMANEST_PIX_SAMPLE AND TAMANEST_PIX_FULL_TRIAL AND TAMANEST_PIX_FAST_UMULL AND (TAMANEST_PIX_FAST_BRANCH OR TAMANEST_PIX_FAST_CC))
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_SAMPLE=1)
endif()

option(TAMANEST_PIX_FETCH_INLINE "Inline guarded Pix instruction fetch in fast_run" OFF)
if(TAMANEST_PIX_FETCH_INLINE AND _pix_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FETCH_INLINE=1)
endif()

if(TAMANEST_PIX_V2_RAM AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_V2_RAM=1)
endif()

if(TAMANEST_PIX_V2_SHIFT AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_V2_SHIFT=1)
endif()

if(TAMANEST_PIX_REGIONS AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_REGIONS=1)
endif()

if(TAMANEST_PIX_NR AND TAMANEST_PIX_REGIONS AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_NR=1)
endif()
