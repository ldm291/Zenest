/* Benchmark-only storage barrier. Return the failure to the original caller. */
#define PARA_DENY_WRITE(name, ...) \
    esp_err_t __wrap_##name(__VA_ARGS__) { return ESP_ERR_NOT_SUPPORTED; }

PARA_DENY_WRITE(esp_flash_write, esp_flash_t *chip, const void *buffer,
                uint32_t address, uint32_t length)
PARA_DENY_WRITE(esp_flash_write_encrypted, esp_flash_t *chip, uint32_t address,
                const void *buffer, uint32_t length)
PARA_DENY_WRITE(esp_flash_erase_chip, esp_flash_t *chip)
PARA_DENY_WRITE(esp_flash_erase_region, esp_flash_t *chip, uint32_t start, uint32_t length)
PARA_DENY_WRITE(sdmmc_write_sectors, sdmmc_card_t *card, const void *source,
                size_t start, size_t count)
PARA_DENY_WRITE(sdmmc_erase_sectors, sdmmc_card_t *card, size_t start,
                size_t count, sdmmc_erase_arg_t argument)

/* Prevent NVS initialization and erase retries from entering recovery at all. */
PARA_DENY_WRITE(nvs_flash_init, void)
PARA_DENY_WRITE(nvs_flash_init_partition, const char *name)
PARA_DENY_WRITE(nvs_flash_erase, void)
PARA_DENY_WRITE(nvs_flash_erase_partition, const char *name)

#undef PARA_DENY_WRITE

/* Only ordinary SD initialization, status and read commands are permitted.
 * Ambiguous CMD6/13 require the read-data form or the non-mutating status form.
 * CMD52/53, erase, lock, program and vendor commands are denied. */
extern esp_err_t __real_sdmmc_host_do_transaction(int slot, sdmmc_command_t *cmd);
static bool para_sd_read_allowed(const sdmmc_command_t *cmd)
{
    if (!cmd || (cmd->datalen && (!(cmd->flags & SCF_CMD_READ) || !cmd->data)))
        return false;
    /* SDIO function-0 reset during card identification, not a sector write. */
    if (cmd->opcode == 52 && cmd->arg == 0x80000c08u && !cmd->datalen) return true;
    switch (cmd->opcode) {
    case 0: case 2: case 3: case 5: case 7: case 8: case 9: case 10:
    case 11: case 12: case 16: case 41: case 55: case 58:
        return !cmd->datalen;
    case 13:
        return !cmd->datalen || cmd->datalen == 64;
    case 6:
        /* ACMD6 bus-width selection or SD CMD6 switch-function read. */
        return cmd->datalen ? cmd->datalen == 64 : cmd->arg <= 2;
    case 17: case 18: case 19: case 51:
        return cmd->datalen != 0;
    default:
        return false;
    }
}

esp_err_t __wrap_sdmmc_host_do_transaction(int slot, sdmmc_command_t *cmd)
{
    if (!para_sd_read_allowed(cmd)) return ESP_ERR_NOT_SUPPORTED;
    return __real_sdmmc_host_do_transaction(slot, cmd);
}

/* Reject directory metadata changes before FatFs can cache a partial update. */
#define PARA_DENY_PATH(name, ...) \
    int __wrap_##name(__VA_ARGS__) { errno = EROFS; return -1; }
PARA_DENY_PATH(rename, const char *old_path, const char *new_path)
PARA_DENY_PATH(unlink, const char *path)
PARA_DENY_PATH(remove, const char *path)
PARA_DENY_PATH(mkdir, const char *path, mode_t mode)
PARA_DENY_PATH(rmdir, const char *path)
#undef PARA_DENY_PATH
