# Pokemon mini (2026-12-13): PokeMini by JustBurn (GPL-3.0-or-later), the source Rurounik pinned for his port, with his two
# changed files in classic/pokemini/generated (PokeMini.c: memory in PSRAM; MinxAudio.c: his AUDIO modes) and his
# wrapper pmmini_core.c. Only the files PokeMini needs on the device (its file / libretro helpers included).
set(PM "classic/pokemini")
set(TN_PMMINI_SOURCES
    "${PM}/freebios/freebios.c" "${PM}/source/CommandLine.c" "${PM}/source/Hardware.c" "${PM}/source/Joystick.c"
    "${PM}/generated/MinxAudio_enhanced08.c" "${PM}/source/MinxColorPRC.c" "${PM}/source/MinxCPU_CE.c" "${PM}/source/MinxCPU_CF.c"
    "${PM}/source/MinxCPU_SP.c" "${PM}/source/MinxCPU_XX.c" "${PM}/source/MinxCPU.c" "${PM}/source/MinxIO.c" "${PM}/source/MinxIRQ.c"
    "${PM}/source/MinxLCD.c" "${PM}/source/MinxPRC.c" "${PM}/source/MinxTimers.c" "${PM}/source/Multicart.c" "${PM}/source/PMCommon.c"
    "${PM}/generated/PokeMini_psram07.c" "${PM}/source/Video_x1.c" "${PM}/source/Video_x2.c" "${PM}/source/Video_x3.c"
    "${PM}/source/Video_x4.c" "${PM}/source/Video_x5.c" "${PM}/source/Video_x6.c" "${PM}/source/Video_x7.c" "${PM}/source/Video.c"
    "${PM}/resource/PokeMini_ColorPal.c"
    "${PM}/libretro/libretro-common/compat/compat_posix_string.c" "${PM}/libretro/libretro-common/compat/compat_snprintf.c"
    "${PM}/libretro/libretro-common/compat/compat_strcasestr.c" "${PM}/libretro/libretro-common/compat/compat_strl.c"
    "${PM}/libretro/libretro-common/compat/fopen_utf8.c" "${PM}/libretro/libretro-common/encodings/encoding_utf.c"
    "${PM}/libretro/libretro-common/file/file_path.c" "${PM}/libretro/libretro-common/file/file_path_io.c"
    "${PM}/libretro/libretro-common/streams/file_stream.c" "${PM}/libretro/libretro-common/streams/file_stream_transforms.c"
    "${PM}/libretro/libretro-common/streams/memory_stream.c" "${PM}/libretro/libretro-common/string/stdstring.c"
    "${PM}/libretro/libretro-common/time/rtime.c" "${PM}/libretro/libretro-common/vfs/vfs_implementation.c"
    "${PM}/pmmini_core.c")
idf_build_get_property(_tn_board TAMANEST_BOARD)
set(TN_BSP esp32_s3_touch_amoled_2_16)
idf_component_register(
    SRCS "main.c" "report.c" "gif_out.c" "gif_in.c" "mix_air.c" "mix_now.c" "wg_panel.c" "rtc_pcf85063.c" "battery_axp2101.c" "wifi_update.c" "file_server.c" "png_out.c" "dlc.c" "t18_bench.c" "t18_game.c" "t18_ble.c" "t18_nest_link.c" "tn4u_ble.c" "classic_game.c" "classic/mini191x.c" "classic/v3/v3cpu.c" "classic/ura/vintage_uracpu.c" "classic/t7/t7.c" "classic/t7/t7_cpu.c" "classic/t7/t7_memory.c" "classic/t7/t7_eeprom.c" "classic/t7/t7_sound.c" "classic/t7/figure_data.c" "classic/t7/tn_t7_port.c" "classic/friends_link.c" "classic/cls_pet.c" "classic/dpower/dpower_port.cpp" "classic/devil/devil_bridge.cpp" ${TN_PMMINI_SOURCES} "skin_img.c" "jpg_thumb.c" "motion.c" "irlink.c" "food_rom.c"
    INCLUDE_DIRS "."
    LDFRAGMENTS "classic.lf"
    PRIV_REQUIRES spi_flash sdmmc
    REQUIRES dmc ${TN_BSP} paradise_adapter lvgl__lvgl espressif__esp_tinyusb pix_core smart_core tama_core t18_core fatfs esp_timer esp_partition nvs_flash esp_driver_gpio perfmon esp_pm esp_driver_usb_serial_jtag app_update esp_wifi esp_netif esp_event esp_http_client mbedtls esp_http_server dns_server bt esp_adc
)
option(TAMANEST_PIX_DUAL "Run Pix guest on S3 core 1 with a back buffer" OFF)
if(TAMANEST_PIX_DUAL AND _tn_board STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PIX_DUAL=1)
endif()
option(TAMANEST_PIX_SKIP_UNCHANGED "Skip unchanged Pix game-area transfers" OFF)
if(TAMANEST_PIX_SKIP_UNCHANGED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PIX_SKIP_UNCHANGED=1)
endif()

# Store the unified File Manager page compressed in flash.
idf_build_get_property(ZENEST_PY PYTHON)
set(MANAGER_HTML "${CMAKE_CURRENT_SOURCE_DIR}/web/file_manager.html")
set(MANAGER_GZ "${CMAKE_CURRENT_BINARY_DIR}/file_manager.html.gz")
add_custom_command(OUTPUT "${MANAGER_GZ}"
    COMMAND "${ZENEST_PY}" -c "import gzip,pathlib,sys;pathlib.Path(sys.argv[2]).write_bytes(gzip.compress(pathlib.Path(sys.argv[1]).read_bytes(),compresslevel=9,mtime=0))"
            "${MANAGER_HTML}" "${MANAGER_GZ}"
    DEPENDS "${MANAGER_HTML}" VERBATIM)
add_custom_target(zenest_file_manager DEPENDS "${MANAGER_GZ}")
target_add_binary_data(${COMPONENT_LIB} "${MANAGER_GZ}" BINARY DEPENDS zenest_file_manager)

# 2026-12-28 crash reports: our hook runs inside ESP-IDF's crash handler first (main/report.c)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")

# Developer build (battery diary, flash-save records, traces) without editing main.c: idf.py -DTAMANEST_DEV=1 ...
if(TAMANEST_DEV)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_DEVLOG=1)
endif()
if(TAMANEST_CRASHTEST)   # 2026-12-28: one-time crash report test (crashes on purpose, then prints crash.txt)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_CRASHTEST=1)
endif()
if(TAMANEST_MPTEST)   # 2026-12-05: one-time memory protection test at start-up (must end in a protection fault)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_MPTEST=1)
endif()
if(TAMANEST_SNAP)   # quick menu SNAPSHOT items (RAM + screen to SD:/snaps, for finding pet data addresses)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_RAMDUMP=3)
endif()

# 2026-12-03: the firmware is built for size (room for Bluetooth); main keeps -O2 (screen conversion, sound, emulator glue)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
# Keep the new OTA image within the fixed 3 MiB slot. main.c's real-time
# loops retain -O2 locally, and the emulator components keep their own flags.
set_property(SOURCE main.c APPEND PROPERTY COMPILE_OPTIONS -Os)

idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
target_compile_options(
    ${LVGL_LIB}
    PRIVATE
        -DLV_LVGL_H_INCLUDE_SIMPLE
        -Wno-attributes
)
if(TAMANEST_AUTOTEST)   # 2026-12-03: starts roms/on_magic_en.bin by itself, presses C every 1.5 s (with and without screen updates), no save
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_AUTOTEST=${TAMANEST_AUTOTEST})
endif()
if(TAMANEST_TOURQUICK)   # 2026-12-29: memory tour (AUTOTEST 10) with only one Meets/On game + CHECK ONLINE
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_TOUR_QUICK=1)
endif()
if(TAMANEST_MENUSHOT)   # 2026-12-07: README screenshots - a menu shown unchanged for 3 s is printed over USB (MSHOT lines)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_MENUSHOT=1)
endif()
if(TAMANEST_FRAMECAPTURE) # Development preview: save the displayed 480x480 RGB565 framebuffer to the SD card
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_FRAMECAPTURE=1)
endif()
if(TAMANEST_T18BENCH)   # T18 (Meets/On) speed test at start-up, ROM in SD:/t18/
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_T18BENCH=1)
endif()
# Connection v3 core (Paramix Studio): the deferred-timer path, as Paramix ships it
set_source_files_properties(classic/devil/devil_bridge.cpp PROPERTIES COMPILE_OPTIONS "-O2;-Wno-error")
set_source_files_properties(classic/v3/v3cpu.c classic/ura/vintage_uracpu.c PROPERTIES COMPILE_OPTIONS "-DV3_TMFAST;-Wno-parentheses")
set_source_files_properties(classic/t7/t7.c classic/t7/t7_cpu.c classic/t7/t7_memory.c classic/t7/t7_eeprom.c classic/t7/t7_sound.c classic/t7/figure_data.c classic/t7/tn_t7_port.c PROPERTIES COMPILE_OPTIONS "-Wno-error;-Wno-unused-variable;-Wno-unused-function;-O2"
    # Paramix ESP options (as Paramix t7/src/app/build.sh and Rurounik's port): small buffers, no trace, game clock in real time at 3.03 MHz
    COMPILE_DEFINITIONS "T7_FASTRUN;T7_VIDEO_CYCLES;T7_NO_SYNTH;T7_STOP;T7_STOP_KEYACT=4000000u;T7_PW_FIX;SPI_TRACE_MAX=1;T7_SND_RING=256u;T7_SND_SYN_N=4u;T7_TBH_RATE=1515150u;T7_HOT=")
# Pokemon mini: its include folders and build options (as Rurounik's port: libretro build, PokeMini's own 44.1 kHz)
target_include_directories(${COMPONENT_LIB} PRIVATE "${PM}/source" "${PM}/resource" "${PM}/freebios" "${PM}/libretro"
    "${PM}/libretro/libretro-common/include")
set_source_files_properties(${TN_PMMINI_SOURCES} PROPERTIES COMPILE_DEFINITIONS "__LIBRETRO__;MINX_AUDIOFREQ=44100;MINX_AUDIOINC=184969"
    COMPILE_OPTIONS "-Wno-error;-O2")

if(TAMANEST_H717_STEP_IRAM OR TAMANEST_H717_SCHED_IRAM)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_H717_INTERNAL_RESERVE=1)
endif()
option(TAMANEST_PARA_AB "Run a read-only Paradise comparison before showing Home" OFF)
if(TAMANEST_PARA_AB)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PARA_AB=1)
endif()
option(TAMANEST_ACCESSORY_PROFILE "Measure accessory gameplay stages" OFF)
if(TAMANEST_ACCESSORY_PROFILE)
 target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_ACCESSORY_PROFILE=1)
endif()

idf_build_get_property(_gameplay_bench TAMANEST_GAMEPLAY_BENCH)
if(_gameplay_bench)
 if(TAMANEST_PIX_AB216 AND _tn_board STREQUAL "amoled")
   target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PIX_AB216=1)
 endif()
 option(TAMANEST_PARA_DAMAGE_AB "Run dedicated Paradise strip comparison" OFF)
 if(TAMANEST_PARA_DAMAGE_AB)
   target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_PARA_DAMAGE_AB=1)
 endif()
 target_sources(${COMPONENT_LIB} PRIVATE fixture_guard.c)
 target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_GAMEPLAY_BENCH=1 TAMANEST_ACCESSORY_PROFILE=1)
 foreach(operation esp_flash_write esp_flash_write_encrypted esp_flash_erase_chip esp_flash_erase_region sdmmc_write_sectors sdmmc_erase_sectors nvs_flash_init nvs_flash_init_partition nvs_flash_erase nvs_flash_erase_partition nvs_open nvs_open_from_partition sdmmc_host_do_transaction rename unlink remove mkdir rmdir fopen)
  target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${operation}")
 endforeach()
endif()
idf_build_get_property(_region_file TAMANEST_REGION_CHECKPOINT)
if(_gameplay_bench AND TAMANEST_PARA_DAMAGE_AB AND _region_file)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_REGION_AB=1)
    target_add_binary_data(${COMPONENT_LIB} "${_region_file}" BINARY RENAME_TO scene_chk)
endif()

# Opt-in AMOLED direct menu baseline measurements.
if(TAMANEST_UI_TRACE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_UI_TRACE=1)
endif()

if(TAMANEST_UI_TRACE AND TAMANEST_UI_TRACE_REGIONS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TAMANEST_UI_TRACE_REGIONS=1)
endif()

if(TAMANEST_THUMB_BENCH)
    if(NOT _gameplay_bench OR NOT _tn_board STREQUAL "amoled" OR NOT EXISTS "${TAMANEST_THUMB_SCENE}")
        message(FATAL_ERROR "Thumb trials require the read-only AMOLED gameplay bench and a scene checkpoint")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_THUMB_BENCH=1)
    target_add_binary_data(${COMPONENT_LIB} "${TAMANEST_THUMB_SCENE}" BINARY RENAME_TO thumb_scene)
endif()
if(TAMANEST_THUMB_BENCH AND TAMANEST_THUMB_BOOT_ONLY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_THUMB_BOOT_ONLY=1)
endif()

if(TAMANEST_THUMB_BENCH AND TAMANEST_GLACIER_CFG AND TAMANEST_PIX_FAST_SYS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE REGION_TRIAL=1)
endif()

if(TAMANEST_PIX_FULL_TRIAL)
    if(NOT _gameplay_bench OR TAMANEST_THUMB_BENCH OR NOT TAMANEST_PIX_FAST_SYS OR NOT TAMANEST_PIX_STREAM OR NOT TAMANEST_PIX_DUAL OR NOT _tn_board STREQUAL "amoled")
        message(FATAL_ERROR "Full Pix trials require guarded AMOLED build, dual, stream and fast sys")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FULL_TRIAL=1)
endif()

if(TAMANEST_THUMB_BENCH AND TAMANEST_GLACIER_CFG AND TAMANEST_CFG_PALETTE AND TAMANEST_PIX_FAST_SYS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE REGION_EXTENDED=1)
endif()

if(TAMANEST_THUMB_BENCH AND TAMANEST_GLACIER_CFG AND TAMANEST_CFG_PALETTE AND TAMANEST_PIX_FAST_SYS AND TAMANEST_CFG_BOOT AND TAMANEST_CFG_COLOR)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SPEED_TRIAL=1)
    if(TAMANEST_CFG_ADDRESS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ADDRESS_TRIAL=1)
    endif()
endif()

if(TAMANEST_PIX_FULL_TRIAL AND TAMANEST_PIX_FAST_UMULL)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_UMULL_TRIAL=1)
    if(TAMANEST_PIX_FAST_BRANCH OR TAMANEST_PIX_FAST_CC)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_BRANCH_TRIAL=1)
    endif()
endif()

if(TAMANEST_NEXT_TRIAL)
    if(NOT (TAMANEST_THUMB_BENCH AND _gameplay_bench AND TAMANEST_GLACIER_CFG AND TAMANEST_CFG_PALETTE AND TAMANEST_PIX_FAST_SYS AND TAMANEST_CFG_BOOT AND TAMANEST_CFG_COLOR AND TAMANEST_CFG_ADDRESS AND TAMANEST_NEXT_BOOT AND TAMANEST_NEXT_RGB AND TAMANEST_NEXT_DISPATCH AND _tn_board STREQUAL "amoled"))
        message(FATAL_ERROR "Next trial requires protected AMOLED speed benchmark and all regions")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_NEXT_TRIAL=1)
endif()

if(TAMANEST_PIX_SAMPLE AND TAMANEST_PIX_FULL_TRIAL AND TAMANEST_PIX_FAST_UMULL AND (TAMANEST_PIX_FAST_BRANCH OR TAMANEST_PIX_FAST_CC))
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_SAMPLE=1)
endif()

if(TAMANEST_BLOCK_TRIAL)
    if(NOT (TAMANEST_NEXT_TRIAL AND TAMANEST_BLOCK_LINK AND TAMANEST_CFG_UNPACK))
        message(FATAL_ERROR "Block comparison requires the guarded H717 benchmark and both candidates")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_BLOCK_TRIAL=1)
    if(TAMANEST_LINK_PAIRS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_LINK_PAIRS=1)
    endif()
endif()

if(TAMANEST_PIX_FETCH_INLINE AND TAMANEST_PIX_FULL_TRIAL)
    if(NOT TAMANEST_PIX_FAST_CC OR NOT TAMANEST_PIX_FAST_UMULL OR TAMANEST_PIX_FAST_BRANCH)
        message(FATAL_ERROR "Pix fetch comparison requires UMULL+CC and no fast B.W")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_FETCH_TRIAL=1)
endif()

if(TAMANEST_V2_TRIAL)
    if(NOT (TAMANEST_BLOCK_TRIAL AND TAMANEST_THUMB_BENCH AND TAMANEST_NEXT_TRIAL AND TAMANEST_GAMEPLAY_BENCH))
        message(FATAL_ERROR "V2 matrix requires the guarded checkpoint bench")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_V2_TRIAL=1)
endif()

if(TAMANEST_V2_INNER AND TAMANEST_V2_TRIAL)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_V2_INNER=1)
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

if(TAMANEST_BOARD STREQUAL "amoled")
    if(TAMANEST_JQ_CHAIN AND TAMANEST_GLACIER_CFG)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_JQ_CHAIN=1)
    endif()
    if(TAMANEST_GROUP_READ)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_GROUP_READ=1)
    endif()
    if(TAMANEST_JQ_TRIAL AND TAMANEST_THUMB_BENCH AND TAMANEST_V2_TRIAL AND TAMANEST_V2_INNER)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_JQ_TRIAL=1)
        if(TAMANEST_JQ_NEON)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_JQ_NEON=1)
        endif()
    endif()
endif()

if(TAMANEST_JQ_FAIRY AND _gameplay_bench AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE JQ_FAIRY=1)
    # With the normal menu removed these callbacks are only referenced
    # from the later t18_core archive. Keep the production implementations.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,tg18_link_ir_fast,-u,tg18_link_out")
endif()

if(TAMANEST_NR_PROFILE AND TAMANEST_JQ_TRIAL AND TAMANEST_GAMEPLAY_BENCH
   AND TAMANEST_THUMB_BENCH AND TAMANEST_V2_TRIAL AND TAMANEST_V2_INNER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_NR_PROFILE=1)
endif()

if(TAMANEST_NR AND TAMANEST_GLACIER_CFG AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_NR=1)
endif()

if(TAMANEST_PIX_NR AND TAMANEST_PIX_REGIONS AND TAMANEST_BOARD STREQUAL "amoled")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PIX_NR=1)
endif()

if(TAMANEST_NR AND TAMANEST_JQ_TRIAL AND TAMANEST_THUMB_BENCH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE H717_NR_PLAYER=$<BOOL:${TAMANEST_NR_PLAYER}>)
endif()
