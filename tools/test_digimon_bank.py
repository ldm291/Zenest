"""Check Bank transactions and recovery using temporary SD files."""
from pathlib import Path
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[1]
source = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "dmc_bank.h"

#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_malloc(size, caps) malloc(size)
#define heap_caps_free free
#define ESP_LOGW(...) ((void)0)
#define DB_ROOT "sd/saves/"
#define SAVE DB_ROOT "COLOUR DIGIMON/DMC/Test.bin/state.sav"

struct Dmc { uint8_t live[256], image[256]; };
static const char s_game_file[] = "Test.bin";
static void save_daily_backup(const char *file, const char *save) {
    assert(!strcmp(file, "Test.bin") && !strcmp(save, SAVE));
}
unsigned dmc_bank_count(unsigned edition) { return edition >= 1 && edition <= DB_EDITIONS ? 24 : 0; }
bool dmc_bank_valid(const DbPet *pet) { return pet->count == 18 && pet->words[0] < dmc_bank_count(pet->edition); }
bool dmc_bank_art(Dmc *d, unsigned id, DbArt *art) {
    (void)d;
    memset(art, (int)id, sizeof *art);
    return true;
}
size_t dmc_bank_size(void) { return 256; }
const void *dmc_bank_prepare(Dmc *d, const DbPet *pet, bool to_rom) {
    memset(d->image, to_rom ? pet->words[0] : 0xff, sizeof d->image);
    return d->image;
}
const void *dmc_bank_prepare_swap(Dmc *d, const DbPet *out, const DbPet *in) {
    assert(dmc_bank_valid(out));
    return dmc_bank_prepare(d, in, true);
}
bool dmc_bank_apply(Dmc *d, const void *image) {
    memcpy(d->live, image, sizeof d->live);
    return true;
}
uint64_t dmc_bank_seen(const Dmc *d) { (void)d; return 0; }
void dmc_bank_ack(Dmc *d) { (void)d; }
DbInfo dmc_bank_info(Dmc *d) { (void)d; return (DbInfo){0}; }

static bool interrupt_install;
static int rename_for_test(const char *src, const char *dst) {
    if (interrupt_install && !strcmp(dst, SAVE)) { errno = EIO; return -1; }
    return rename(src, dst);
}
#define rename rename_for_test
#include "digi_store.inc"
#undef rename

int main(void) {
    assert(!mkdir("sd", 0777) && !mkdir(DB_ROOT, 0777));
    assert(!mkdir(DB_ROOT "COLOUR DIGIMON", 0777));
    assert(!mkdir(DB_ROOT "COLOUR DIGIMON/DMC", 0777));
    assert(!mkdir(DB_ROOT "COLOUR DIGIMON/DMC/Test.bin", 0777));
    assert(db_path_ok(SAVE) && db_path_ok(DB_ROOT "Legacy.sav"));
    assert(!db_path_ok(DB_ROOT "Pix/Game/state.sav"));
    assert(!db_path_ok(DB_ROOT "COLOUR DIGIMON/DMC/../state.sav"));
    assert(!db_path_ok(DB_ROOT "COLOUR DIGIMON/DMC//state.sav"));
    assert(!db_path_ok(DB_ROOT "COLOUR DIGIMON/DMC/Test.bin/backup.sav"));

    Dmc d = {0};
    assert(db_write(SAVE, d.live, sizeof d.live));
    DbBook *book = db_alloc(sizeof *book);
    DbPortrait *art = db_alloc(sizeof *art);
    assert(book && art && db_load(book));
    const DbPet backup = {.edition=1, .count=18, .words={7}};
    const DbPet leaving = {.edition=1, .count=18, .words={9}};
    assert(db_move(book,&d,SAVE,0,DB_PUT,&backup,NULL,art) == DB_OK);
    assert(db_matches(SAVE,d.live,sizeof d.live) && d.live[0]==255);
    assert(book->users[0].dex[0] == (UINT64_C(1)<<7));
    assert(db_move(book,&d,SAVE,0,DB_SWAP,&backup,&leaving,art) == DB_OK);
    assert(book->users[0].slots[0].words[0] == 9 && d.live[0] == 7);
    assert(db_matches(SAVE,d.live,sizeof d.live));

    interrupt_install = true;
    assert(db_move(book,&d,SAVE,0,DB_TAKE,&leaving,NULL,art) == DB_PENDING);
    assert(access(DB_MOVE,F_OK) == 0 && db_matches(SAVE,d.live,sizeof d.live));
    assert(!db_recover());
    interrupt_install = false;
    assert(db_recover() && db_recover());
    assert(access(DB_MOVE,F_OK) == -1 && db_load(book));
    assert(!book->users[0].slots[0].edition);
    assert(db_matches(SAVE,d.image,sizeof d.image) && d.image[0] == 9);
    free(book);
    free(art);
}
'''
with tempfile.TemporaryDirectory() as temp:
    subprocess.run(
        ["clang", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-I", str(repo / "main"), "-I", str(repo / "components/dmc"),
         "-x", "c", "-", "-o", "bank"],
        input=source, text=True, check=True, cwd=temp,
    )
    subprocess.run(["./bank"], check=True, cwd=temp)
print("PASS: grouped and legacy save paths, deposit, swap, and interrupted journal recovery")
