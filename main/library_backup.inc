/* Library restores grouped saves only. The source is always retained. */
typedef struct {
    uint32_t format, rom, layout;
} BackupIdentity;

static bool backup_checksum(FILE *file, size_t bytes, uint32_t *sum)
{
    static EXT_RAM_BSS_ATTR uint8_t buf[4096];
    *sum = 0;
    while (bytes) {
        const size_t n = bytes < sizeof buf ? bytes : sizeof buf;
        if (fread(buf, 1, n, file) != n) return false;
        *sum = cls_crc32_add(*sum, buf, n);
        bytes -= n;
    }
    return true;
}

static bool backup_accessory(FILE *file, size_t size, BackupIdentity *id)
{
    /* TNAS001: ordered flash pages followed by one Pix or Smart state. */
    uint32_t page, last = 0;
    size_t offset = 8;
    while (offset + 4 <= size && fread(&page, 4, 1, file) == 1) {
        offset += 4;
        if (page == UINT32_MAX) {
            uint32_t h[8];
            if (size - offset < 8 || fread(h, 4, 2, file) != 2) return false;
            id->format = h[0];
            id->layout = h[1];
            if (h[0] == 0x32545353u) return h[1] == size - offset && h[1] > 8; /* SST2 */
            if (h[0] != 0x31535850u || last > 2048 || fread(h + 2, 4, 6, file) != 6) return false;
            id->rom = h[2];
            if (h[4] > 1536 || h[6] > 2161 || !h[5] ||
                36ull + h[3] + h[4] + 65536 + 4100ull * h[6] != size - offset) return false;
            uint32_t sum, stored;
            return !fseek(file, (long)offset, SEEK_SET) && backup_checksum(file, size - offset - 4, &sum) &&
                   fread(&stored, 4, 1, file) == 1 && sum == stored;
        }
        if (page < last || page >= 4096 || size - offset < 4096 || fseek(file, 4096, SEEK_CUR)) return false;
        last = page + 1;
        offset += 4096;
    }
    return false;
}

static bool backup_header(FILE *file, size_t size, BackupIdentity *id)
{
    uint32_t h[8];
    if (size < sizeof h || fread(h, 1, sizeof h, file) != sizeof h) return false;
    *id = (BackupIdentity){ .format = h[0] };
    if (!memcmp(h, "TNAS001", 8))
        return !fseek(file, 8, SEEK_SET) && backup_accessory(file, size, id);
    if (!memcmp(h, "H717SAV1", 8)) {
        id->rom = h[2];
        uint32_t sum;
        return h[4] <= 256 && h[5] <= 64 && h[6] == size && 32 + h[4] * 8 + h[5] * 4100 == size &&
               backup_checksum(file, size - 32, &sum) && (sum ^ cls_crc32(h, 28)) == h[7];
    }
    if (!memcmp(h, "TNC1", 4)) {
        id->rom = h[2];
        id->layout = h[3];
        uint32_t sum, stored;
        return h[1] == 1 && size == 20ull + h[3] && !fseek(file, 16, SEEK_SET) &&
               backup_checksum(file, h[3], &sum) && fread(&stored, 4, 1, file) == 1 && sum == stored;
    }
    if (!memcmp(h, "T18S", 4)) {
        id->rom = h[2];
        id->layout = h[3];
        if (h[1] != 1 || h[4] != 0x20000 || h[5] > 2048 ||
            24ull + h[3] + h[4] + 4100ull * h[5] != size ||
            fseek(file, (long)(24 + h[3] + h[4]), SEEK_SET)) return false;
        for (uint32_t i = 0; i < h[5]; ++i) {
            uint32_t sector;
            if (fread(&sector, 4, 1, file) != 1 || sector >= 2048 || fseek(file, 4096, SEEK_CUR)) return false;
        }
        return true;
    }
    if (h[0] != SAVE_MAGIC || h[1] != sizeof(Emu) || h[2] != OVL_SLOTS ||
        h[3] != OVL_SIZE || h[4] != SAVE_GRAM_BYTES) return false;
    const size_t base = sizeof(SaveHdr) + sizeof(Emu) + SAVE_POOL_BYTES + SAVE_GRAM_BYTES;
    if (size == base) return true;
    if (size < base + 8 || fseek(file, (long)base, SEEK_SET) || fread(h, 4, 2, file) != 2) return false;
    size_t end = base;
    if ((h[0] == PG_MAGIC && h[1] <= PG_PAGES) || (h[0] == PG_MAGIC2 && h[1] <= PG_PARTS)) {
        end += 8 + h[1] * OVL_SIZE;
        if (size == end) return true;
        if (size != end + 8 || fseek(file, (long)end, SEEK_SET) || fread(h, 4, 2, file) != 2) return false;
    }
    id->rom = h[1];
    return size == end + 8 && h[0] == RSIG_MAGIC;
}

static bool backup_identity(const char *path, BackupIdentity *id)
{
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < 32 || st.st_size > 32 * 1024 * 1024) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    const bool ok = backup_header(file, (size_t)st.st_size, id);
    return fclose(file) == 0 && ok;
}

static bool backup_matches(const char *source, const char *current)
{
    BackupIdentity selected, active;
    if (!backup_identity(source, &selected) || !backup_identity(current, &active)) return false;
    return selected.format == active.format && selected.layout == active.layout &&
           (!active.rom || !selected.rom || active.rom == selected.rom);
}

/* The temporary file must be complete and identical before the active save is moved. */
static bool backup_stage(const char *source, const char *stage)
{
    FILE *in = fopen(source, "rb");
    if (!in) return false;
    const int fd = open(stage, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) { fclose(in); return false; }
    static EXT_RAM_BSS_ATTR uint8_t buf[4096], check[4096];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) != 0) {
        if (write(fd, buf, n) != (ssize_t)n) { ok = false; break; }
    }
    if (ferror(in) || fsync(fd)) ok = false;
    if (close(fd)) ok = false;
    FILE *out = ok ? fopen(stage, "rb") : NULL;
    ok = out && !fseek(in, 0, SEEK_SET);
    while (ok && (n = fread(buf, 1, sizeof buf, in)) != 0)
        ok = fread(check, 1, n, out) == n && !memcmp(buf, check, n);
    if (ok) ok = !ferror(in) && fgetc(out) == EOF && !ferror(out);
    if (out) fclose(out);
    fclose(in);
    if (!ok) unlink(stage);
    return ok;
}

static bool backup_archive_path(const char *game, char *out, size_t capacity)
{
    char folder[192];
    if (snprintf(folder, sizeof folder, "%s/backups", game) >= (int)sizeof folder ||
        (mkdir(folder, 0777) && errno != EEXIST)) return false;
    struct stat st;
    for (int i = 1; i <= 999; ++i) {
        if (snprintf(out, capacity, "%s/before-restore-%03d.sav", folder, i) >= (int)capacity) return false;
        if (stat(out, &st)) return errno == ENOENT;
    }
    return false;
}

static bool backup_restore(const char *source, const char *game)
{
    char current[192], stage[192], old[192], archive[224];
    if (strlen(game) + sizeof "/state.restore.tmp" > sizeof stage) return false;
    snprintf(current, sizeof current, "%s/state.sav", game);
    snprintf(stage, sizeof stage, "%s/state.restore.tmp", game);
    snprintf(old, sizeof old, "%s/state.restore.old", game);
    struct stat st;
    if (!stat(old, &st) || errno != ENOENT ||
        !backup_archive_path(game, archive, sizeof archive) || !backup_stage(source, stage)) return false;
    if (!backup_matches(stage, current) || !backup_stage(current, archive)) {
        unlink(stage);
        return false;
    }
    /* The verified archive is already in place before either FAT rename. */
    if (rename(current, old)) { unlink(stage); return false; }
    if (rename(stage, current)) {
        if (!rename(old, current)) unlink(stage);
        return false;
    }
    unlink(old);
    /* The current pet picture and stage belong to the displaced save. */
    const char *const suffixes[] = { ".age", ".pet", ".stg" };
    char side[192];
    for (int i = 0; i < 3; ++i) {
        snprintf(side, sizeof side, "%s/state%s", game, suffixes[i]);
        strcpy(strrchr(archive, '.'), suffixes[i]);
        if (stat(archive, &st) && errno == ENOENT) rename(side, archive);
    }
    return true;
}

static bool backup_game_path(const char *path, char *game, size_t capacity)
{
    if (strncasecmp(path, "/sdcard/saves/", sizeof "/sdcard/saves/" - 1)) return false;
    const char *name = strrchr(path, '/');
    if (!name || name[1] == '.' || strstr(path, "/../")) return false;
    size_t length = (size_t)(name - path);
    const char *folder = "/backups";
    if (length > strlen(folder) && !strncasecmp(name - strlen(folder), folder, strlen(folder))) {
        if (!ends_with_ci(name, ".sav") && !ends_with_ci(name, ".bak") && !ends_with_ci(name, ".sav.prev")) return false;
        length -= strlen(folder);
    } else if (strcasecmp(name, "/state.sav.bak") && strcasecmp(name, "/state.sav.prev") &&
               strcasecmp(name, "/state.bak") && strcasecmp(name, "/state.before-restart.sav") &&
               strcasecmp(name, "/state.before-child.sav")) return false;
    if (length >= capacity || length + sizeof "/state.restore.tmp" > 192) return false;
    memcpy(game, path, length);
    game[length] = 0;
    const char *group = game + sizeof "/sdcard/saves/" - 1;
    const char *folder_end = strchr(group, '/');
    if (!folder_end || !folder_end[1] || strstr(group, "//") || strstr(group, "/./")) return false;
    const char *const groups[] = { "COLOUR TMGC", "COLOUR DIGIMON", "CLASSIC TMGC", "CLASSIC DIGIMON",
                                  "CLASSIC OTHER", "Paradise", "Pix", "Smart" };
    for (size_t i = 0; i < sizeof groups / sizeof groups[0]; i++)
        if (strlen(groups[i]) == (size_t)(folder_end - group) && !strncasecmp(group, groups[i], folder_end - group))
            return true;
    return false;
}
