# MicroGoose ESP-IDF component: the Goose runtime + POSIX shim + HAL.
# goose_runtime.c is written by `goose --emit-runtime` (microgoose/core.py:generate_runtime does it).
idf_component_register(
    SRCS "goose_runtime.c" "mg_compat.c" "mg_fs.c" "mg_fs_vfs.c" "mg_hal.c" "mg_main.c" "mg_sync.c" "mg_qnode.c"
         "mg_net.c" "mg_mqtt.c" "mg_ota.c" "mg_console.c"
         "mg_ssh.c" "mg_ssh_shell.c" "mg_sftp.c" "mg_ssh_esp.c"
         "third_party/monocypher/monocypher.c" "third_party/monocypher/monocypher-ed25519.c"
         "mg_fs_flash.c" "third_party/littlefs/lfs.c" "third_party/littlefs/lfs_util.c"
    INCLUDE_DIRS "include" "compat"
    PRIV_INCLUDE_DIRS "third_party/monocypher" "third_party/littlefs"
    REQUIRES esp_partition esp_driver_gpio esp_driver_rmt esp_driver_ledc esp_driver_tsens esp_driver_dac esp_driver_uart esp_driver_twai
             esp_driver_i2c esp_driver_spi esp_driver_gptimer esp_driver_i2s esp_adc esp_timer
             esp_hw_support esp_system freertos heap pthread vfs
             # networking (mg_net.c, `import net;`); linked only when a program uses it
             esp_wifi esp_netif esp_event nvs_flash esp_http_client esp_http_server
             lwip mbedtls app_update
)

# Same prefix for the runtime here and for the generated program (main/).
set(MG_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/compat/mg_prefix.h")
# -fno-tree-sra/-fno-ipa-sra: works around an Xtensa GCC 15.2 miscompile
# (esp-15.2.0_20251204): SRA turns a 64-bit field of a packed struct (every
# Goose array header, gs_rhdr) into a scalar that keeps align(1), and the
# Xtensa backend then passes it in an odd register pair (a11:a12 instead of
# a12:a13), so the callee reads garbage. See docs/FINDINGS.md.
target_compile_options(${COMPONENT_LIB} PUBLIC
    "SHELL:-include ${MG_PREFIX}" -fno-tree-sra -fno-ipa-sra
    -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable)
set_source_files_properties(goose_runtime.c PROPERTIES COMPILE_OPTIONS
    "-O2;-Wno-error;-w")
# LittleFS reports through return codes, which mg_fs_flash.c turns into
# errno; its own log lines (a "corrupted" one for blank flash) stay off.
set_source_files_properties(third_party/littlefs/lfs.c PROPERTIES COMPILE_DEFINITIONS
    "LFS_NO_ERROR;LFS_NO_WARN;LFS_NO_DEBUG")

# Park instead of rebooting when a program ends; name data stack overflows;
# make fflush(NULL) work (see mg_main.c). On a board with PSRAM a worker's
# thread is joined as it ends, which frees its native stack then, and a
# spawn that finds no room for its native stack waits for finished workers
# to be freed (mg_compat.c).
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=_exit" "-Wl,--wrap=_Exit" "-Wl,--wrap=exit"
    "-Wl,--wrap=esp_panic_handler" "-Wl,--wrap=fflush"
    "-Wl,--wrap=pthread_create" "-Wl,--wrap=pthread_exit")
