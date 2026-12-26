# Benchmark gameplay read-only — trạng thái triển khai

Uniquement AMOLED 2.16. Dernier build réussi, non flashé. BIN 935072 octets, SHA-256 1a3b5aac2e2cf613171a2bcf861e52772e12b58144017eeb95d469cca33f4583. Erase aligné envisagé 0x310000–0x3f5000. Aucun changement board durant cette étape.

## Implémentation

main/gameplay_bench.inc court-circuite ui_task avant startup_time_check et confirmation OTA. Il lit les ROM et saves existants sans appeler les save commits, exécute des workloads bornés, garde les modifications guest en RAM, puis imprime les résultats. NVS init est contourné dans app_main. NVS open/init/erase et fopen hors lecture sont refusés par fixture_guard.c. Les réglages restent aux defaults RAM. Les noms longs SD et certains saves peuvent manquer, à reporter comme OPEN_FAIL, jamais comme succès gameplay.

Le benchmark appelle les mêmes sessions, scale et blit que le jeu. Le CPU Pix et sm_run Smart sont chronométrés séparément du PPU; la lecture ROM est nested, donc ne pas additionner CPU et ROM. Les logs sont émis après les workloads. Il manque encore input latency, percentiles, délai jusqu'à scène complète, mesure overhead, auto-replay On et vingt tours board.

## Barrières

Les composants privés sous outputs/tamanest-116-cores/gameplay-safe/components surchargent esp_driver_sdmmc, spi_flash et esp_hal_mspi uniquement avec TAMANEST_GAMEPLAY_BENCH. SDK commun intact. Les entrées legacy SD et le callback sd_host_slot_sdmmc_do_transaction filtrent les commandes. Generic/MXIC write/erase/status renvoient ESP_ERR_NOT_SUPPORTED, même appels intra-object. memspi et HAL erase/program font trap. Les commandes HAL génériques ont une allowlist de lectures. Les wrappers path mutations et raw sector restent en plus.

Source production n'active aucun de ces guards si option OFF. Les composants fixture sont des copies de développement, pas encore un paquet distribuable autonome.

## Preuves host

storage_test.log passe refus write/erase/rename/unlink/mkdir/rmdir/commandes inconnues et lecture/init admises. hal_test.log vérifie 256 opcodes. driver_negative.log teste les corps de refus extraits, avec types simplifiés; cela ne prouve pas les ABI réelles. L'audit ELF montre les gardes compilés, les branches SD et les retours directs des drivers. Il faut encore fermer l'audit des callbacks ROM et startup.

FatFs réel ff.c + ffunicode.c du SDK, backend sector surveillé. mount/read passent. Truncate, rename, unlink, mkdir/rmdir, flush/close, raw write et trim tentés. Huit écritures et deux erase refusés, zéro octet changé sur 4194304. SHA avant/après 2688cbb675998c78ee3c55e538200f879cce8ba45b5e8f942a39b565decefe3a. Ce test est FatFs, pas encore VFS ESP-IDF complet.

## Gate encore ouvert

esp_flash_init_main appelle rom_spiflash_api_funcs->start_prog et chip_drv->set_io_mode avant app_main. Les writes status sont bloqués. Il faut vérifier via ELF et mock/trace l'état QE déjà correct, QE absent, erreur read et fallback, puis les fonctions ROM directes. Ne pas déduire boot compatible d'un build réussi. Pas de candidate flash avant cette preuve et preflight live actuel.

Board confirmé menu par utilisateur, autorisation reset présente. Pas de nouveau reset, flash ou readback durant cette étape. Production et save conservent leur dernier état connu. Les métriques board demandées ne sont pas encore disponibles.

Logs, scripts, manifests et tests dans outputs/tamanest-116-cores/gameplay-safe. Le build a été corrigé pour déclarer spi_flash/sdmmc et placer gameplay_bench.inc après les définitions sessions/adapters. Les warnings existants Pix sont dans les logs.
