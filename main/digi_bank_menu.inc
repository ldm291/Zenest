/* SPDX-License-Identifier: GPL-3.0-or-later
 * Zenest's native cards for the TamaNest 1.20 Digimon Bank. The
 * cartridge adapter and journal come from Rurounik's implementation.
 */
#include "digi_store.inc"
#include "digi_names.inc"

static void db_notice(const char *message)
{
    const char *parts[] = {message};
    ui_notice("DIGIMON BANK", parts, 1, "B:Ok C:Back");
    dc_release_keys();
    while (!s_power_req && !(keys_poll() & 6)) vTaskDelay(pdMS_TO_TICKS(10));
}

static bool db_confirm(const char *text, const char *pet)
{
    const char *parts[] = {pet, text};
    ui_notice("DIGIMON BANK", parts, 2, "B:Yes C:Back");
    dc_release_keys();
    while (!s_power_req) {
        unsigned keys = keys_poll();
        if (keys & 6) return (keys & 6) == 2;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

static void db_show_dex(const DbUser *user)
{
    const char *editions[DB_EDITIONS];
    for (unsigned i = 0; i < DB_EDITIONS; ++i) editions[i] = dmc_bank_name(i+1);
    int selected = 0;
    while (!s_power_req && (selected = run_list("DIGIDEX", editions, DB_EDITIONS, selected)) >= 0) {
        unsigned edition = (unsigned)selected + 1, count = dmc_bank_count(edition);
        const char *species[64];
        for (unsigned i = 0; i < count; ++i)
            species[i] = user->dex[selected] & (UINT64_C(1) << i) ? db_name(edition, i) : "UNDISCOVERED";
        run_list(dmc_bank_name(edition), species, (int)count, 0);
    }
}

/* Return true when a pending journal requires the cartridge to stop. */
static bool db_menu(Dmc *d, const char *save)
{
    DbBook *book = db_alloc(sizeof *book);
    DbPortrait *portrait = db_alloc(sizeof *portrait);
    if (!book || !portrait || !db_load(book)) {
        free(book);
        free(portrait);
        db_notice("The bank could not be read. Check the SD card.");
        return !db_recover();
    }
    static EXT_RAM_BSS_ATTR char labels[DB_SLOTS][64];
    static EXT_RAM_BSS_ATTR const char *slots[DB_SLOTS];
    static EXT_RAM_BSS_ATTR unsigned indexes[DB_SLOTS];
    bool pending = false;
    int selected = 0;
    while (!s_power_req) {
        const DbInfo info = dmc_bank_info(d);
        DbUser *user = &book->users[book->player];
        const bool occupied = info.readable && info.backup.words[0] != DB_EMPTY;
        char profile[24];
        snprintf(profile, sizeof profile, "PROFILE %u", (unsigned)book->player + 1);
        const char *const items[] = {"DEPOSIT", "STORED >", "DIGIDEX >", profile};
        selected = run_list("DIGIMON BANK", items, 4, selected);
        if (selected < 0) break;
        DbResult result = DB_OK;
        if (selected == 0) {
            if (!info.ready || !occupied) { db_notice("A backup partner must be present and the toy must be idle."); continue; }
            unsigned slot = 0;
            while (slot < DB_SLOTS && user->slots[slot].edition) ++slot;
            if (slot == DB_SLOTS) { db_notice("This profile has no free slots."); continue; }
            if (db_confirm("Transfer this backup partner to the SD card?", db_name(info.backup.edition, info.backup.words[0])))
                result = db_move(book, d, save, slot, DB_PUT, &info.backup, NULL, portrait);
        } else if (selected == 1) {
            unsigned count = 0;
            for (unsigned slot = 0; slot < DB_SLOTS; ++slot) {
                const DbPet *pet = &user->slots[slot];
                if (!pet->edition) continue;
                snprintf(labels[count], sizeof labels[0], "%s\n%s", db_name(pet->edition, pet->words[0]), dmc_bank_name(pet->edition));
                slots[count] = labels[count];
                indexes[count++] = slot;
            }
            if (!count) { db_notice("There are no stored partners in this profile."); continue; }
            int which = run_list("STORED", slots, (int)count, 0);
            if (which < 0) continue;
            const unsigned index = indexes[which];
            const DbPet pet = user->slots[index];
            const char *const actions[] = {occupied ? "SWAP" : "WITHDRAW", "DELETE"};
            int action = run_list(db_name(pet.edition, pet.words[0]), actions, 2, 0);
            if (action < 0) continue;
            if (!action && (!info.ready || pet.edition != info.backup.edition)) {
                db_notice("The toy must be idle and use the same cartridge edition.");
                continue;
            }
            if (!db_confirm(action ? "Permanently delete this stored partner?" :
                            occupied ? "Swap this partner with the toy's backup partner?" :
                                       "Move this partner to the toy's backup slot?", db_name(pet.edition, pet.words[0]))) continue;
            result = db_move(book, d, save, index, action ? DB_DELETE : occupied ? DB_SWAP : DB_TAKE,
                             &pet, occupied ? &info.backup : NULL, portrait);
        } else if (selected == 2) {
            if (info.readable) result = db_track(d, book, portrait, info, info.observed);
            if (result == DB_OK) db_show_dex(&book->users[book->player]);
        } else {
            const char *const players[] = {"PROFILE 1", "PROFILE 2", "PROFILE 3", "PROFILE 4"};
            int player = run_list("PROFILE", players, DB_USERS, (int)book->player);
            if (player < 0 || player == (int)book->player) continue;
            book->player = (uint32_t)player;
            result = db_commit(book, NULL, NULL);
            if (result == DB_OK) {
                db_known = 0;
                dmc_bank_ack(d);
            }
        }
        if (result != DB_OK) {
            pending = result == DB_PENDING;
            db_notice(pending ? "A transfer is pending. Reopen the game to recover it." :
                                "The operation did not complete. Check the toy and SD card.");
            break;
        }
    }
    free(portrait);
    free(book);
    return pending;
}
