// Host regression test. Pass local H717ROM1 paths as arguments.
#include "h717_core.h"
#include "para_damage.h"
#include "h717_cpu.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

void *h717_alloc(size_t size, size_t alignment)
{
    (void)alignment;
    return calloc(1, size);
}
void h717_free(void *ptr, size_t size, size_t alignment)
{
    (void)size;
    (void)alignment;
    free(ptr);
}
void h717_panic(void) { abort(); }

static unsigned reads;
static bool fail_index, corrupt_last_entry;

static bool read_rom(void *file, uint32_t offset, uint8_t *out, size_t length)
{
    ++reads;
    if (fseek(file, offset, SEEK_SET) != 0 || fread(out, 1, length, file) != length)
        return false;
    if (length == 4096 * 12) {
        if (fail_index) return false;
        if (corrupt_last_entry) memset(out + length - 12, 0, 12);
    }
    return true;
}

static void test_rom(const char *path)
{
    FILE *file = fopen(path, "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length > 0);
    fail_index = true;
    assert(!h717_create_reader(read_rom, file, (size_t)length));
    fail_index = false;
    corrupt_last_entry = true;
    assert(!h717_create_reader(read_rom, file, (size_t)length));
    corrupt_last_entry = false;
    reads = 0;
    H717Machine *machine = h717_create_reader(read_rom, file, (size_t)length);
    assert(machine);
    assert(reads == 4);
    H717Stats stats = {0};
    uint16_t frame[128 * 128];
    unsigned frames = 0, combined = 0;
    unsigned progress = 0;
    assert(h717_display_progress(machine) == 0);
    uint32_t last_frame = 0;
    uint64_t elapsed_us = 0;
    H717Machine *gated = h717_create_reader(read_rom, file, (size_t)length);
    assert(gated);
    /* A batch must stop at an already reached replay deadline. Single steps
     * remain available for the exact event boundary. */
    h717_c_machine_set_te_deadline(gated, 0);
    assert(!h717_step(gated, 4096));
    H717Stats stopped = {0};
    h717_stats(gated, &stopped);
    assert(stopped.cycles == 0 && stopped.instructions == 0);
    h717_c_machine_set_te_deadline(gated, UINT64_MAX);
    uint16_t shown[128 * 128];
    while (stats.cycles < 100000000) {
        uint8_t buttons = stats.cycles >= 2000000 && stats.cycles < 2600000 ? 2 : 0;
        h717_buttons(machine, buttons);
        int result = h717_step(machine, 4096);
        h717_stats(machine, &stats);
        if (result) {
            fprintf(stderr, "%s: PC %08x, error %u\n", path, stats.pc, stats.error);
            abort();
        }
        /* Land, Sky and Water previously stopped on a split Thumb branch. */
        assert(stats.error == 0);

        unsigned current = h717_display_progress(machine);
        assert(current <= 100);
        if (current > progress) progress = current;
        if (h717_frame(machine, frame)) ++frames;
        h717_buttons(gated, buttons);
        assert(!h717_step(gated, 4096));
        H717Stats other;
        h717_stats(gated, &other);
        assert(other.pc == stats.pc && other.cycles == stats.cycles && other.frames == stats.frames);
        /* Model a slow target where a full transfer spans many wall seconds. */
        elapsed_us += 10000;
        if (h717_frame_due(gated, last_frame, elapsed_us)) {
            elapsed_us = 0;
            assert(h717_frame(gated, shown));
            assert(!memcmp(frame, shown, sizeof frame));
            ++combined;
            last_frame = other.frames;
        }
    }
    assert(frames > 1 && combined > 1 && combined < frames);
    assert(progress == 100);
    assert(!memcmp(frame, shown, sizeof frame));
    h717_destroy(gated);
    size_t size = h717_save(machine, NULL, 0);
    uint8_t *save = malloc(size), *copy = malloc(size);
    assert(size && save && copy && h717_save(machine, save, size) == size);
    H717Machine *restored = h717_create_reader(read_rom, file, (size_t)length);
    assert(restored && h717_restore_save(restored, save, size));
    assert(h717_save(restored, copy, size) == size && !memcmp(copy, save, size));
    save[size - 1] ^= 1;
    assert(!h717_restore_save(restored, save, size));
    assert(h717_save(restored, save, size) == size && !memcmp(copy, save, size));
    free(copy);
    free(save);
    h717_destroy(restored);
    h717_destroy(machine);
    fclose(file);
    printf("%s: %u frames, %u combined, save OK\n", path, frames, combined);
}

static void test_presentation(void)
{
    static uint16_t previous[128 * 128], current[128 * 128];
    assert(!para_should_yield(3999, false));
    assert(para_should_yield(4000, false));
    assert(para_should_yield(0, true));
    assert(!para_strip_same(previous, current, 0, 128));
    assert(!para_strip_same(previous, current, 5, 4));
    const unsigned sizes[] = {256, 384, 448, 480};
    for (unsigned i = 0; i < 4; ++i) {
        unsigned size = sizes[i];
        for (unsigned y = 0; y < size; y += 8) {
            unsigned first = y * 128 / size;
            unsigned last = (y + 7) * 128 / size;
            assert(!para_strip_same(NULL, current, first, last));
            assert(para_strip_same(previous, current, first, last));
            current[last * 128 + 127] = 1;
            assert(!para_strip_same(previous, current, first, last));
            current[last * 128 + 127] = 0;
        }
    }
}

int main(int argc, char **argv)
{
    test_presentation();
    if (argc < 2) {
        fprintf(stderr, "Usage: %s ROM [ROM ...]\n", argv[0]);
        return 2;
    }
    for (int i = 1; i < argc; ++i) test_rom(argv[i]);
    return 0;
}
