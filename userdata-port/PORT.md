# Порт драйверов доступа к зашифрованной userdata Android (Pixel 10a / stallion) на ядро Linux 7.3-rc6

Дата: 2026-12-21.
Целевая платформа: Google Pixel 10a (`stallion`, SoC `zumapro` / Tensor G4, UFS, Titan M2).
Целевое дерево ядра: `7.3.0-rc6-omamobile` (`/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources`, конфигурация `out-stallion/.config`).
Вся работа выполнена офлайн: без подключения к телефону, без `sudo`, без записи вне `userdata-port/`, без чтения `private/`.

---

## 1. Состав результата

### 1.1 Серия патчей (`patches/`, формат `git format-patch`, без `Signed-off-by`)

1. `patches/0001-soc-google-gsa-add-KDN-mailbox-commands-and-child-de.patch`
   - Изменяет: `include/linux/soc/google/gsa.h`, `drivers/soc/google/gsa.c`.
   - Добавляет команды KDN (`GSA_MB_CMD_KDN_SET_OP_MODE=75`, `DERIVE_RAW_SECRET=72`, `PROGRAM_KEY=73`, `RESTORE_KEYS=74`), когерентный DMA bounce-буфер 4 КБ с занулением после каждой команды, экспортируемые функции `gsa_send_cmd()` и `gsa_send_dma_cmd()` (с захватом wakelock GSA и временным открытием S2MPU `CTRL0=0`), а также `devm_of_platform_populate()` для дочерних узлов GSA.
   - Источник: `google-modules/soc/gs` (ветка `android-gs-caimito-6.1-android16`): `drivers/soc/google/gsa/gsa_core.c`, `gsa_mbox.h`, `include/linux/gsa/gsa_kdn.h`.

2. `patches/0002-soc-google-gsa-add-GSC-dev-gsc0-Titan-M2-mailbox-dri.patch`
   - Добавляет: `include/uapi/linux/gsc.h`, `drivers/soc/google/gsa_gsc.c`; обновляет `drivers/soc/google/Kconfig`, `drivers/soc/google/Makefile` (`CONFIG_GOOGLE_GSA_GSC`).
   - Реализует символьное устройство `/dev/gsc0` для общения с Titan M2 (Weaver и т.д.) через почтовый ящик GSA (`GSC_IOC_GSA_NOS_CALL`, `GSC_IOC_TPM_DATAGRAM`, `GSC_IOC_RESET`).
   - Источник: `google-modules/soc/gs` (`android-gs-caimito-6.1-android16`): `drivers/soc/google/gsa/gsa_gsc.c`, `gsa_mbox.h`; бинарный формат `struct gsc_ioc_nos_call_req` и номер `GSC_IOC_GSA_NOS_CALL` сверены по `recovery-tensor-daemon/src/weaver/gsc.rs` (OrangeFox).

3. `patches/0003-scsi-ufs-exynos-add-KDN-hardware-wrapped-key-inline-.patch`
   - Изменяет: `include/ufs/ufshcd.h`, `drivers/ufs/core/ufshcd-priv.h`, `drivers/ufs/core/ufshcd-crypto.h`, `drivers/ufs/core/ufshcd-crypto.c`, `drivers/ufs/core/ufshcd.c`, `drivers/ufs/host/Kconfig`, `drivers/ufs/host/ufs-exynos.h`, `drivers/ufs/host/ufs-exynos.c`.
   - Добавляет режим аппаратно обёрнутых ключей KDN (`CONFIG_SCSI_UFS_EXYNOS_KDN`, параметр `ufs_exynos.use_kdn=1`) в `ufs-exynos` с привязкой к `blk-crypto` (`BLK_CRYPTO_KEY_TYPE_HW_WRAPPED`, 15 слотов `0..14`, `keyslot_program`, `keyslot_evict`, `derive_sw_secret`), восстановление всех ключей после сброса/resume через `gsa_kdn_restore_keys()` и заполнение 128-байтных KDN PRDT-записей.
   - Источник: `google-modules/soc/gs` (`android-gs-caimito-6.1-android16`): `drivers/ufs/ufs-pixel-crypto.c`, `drivers/ufs/ufs-exynos-crypto.c`.

4. `patches/0004-dm-add-dm-default-key-target-with-FBE-bio-skip-hooks.patch`
   - Изменяет: `include/linux/blk_types.h`, `include/linux/blk-crypto.h`, `fs/crypto/block.c`, `fs/f2fs/data.c`, `drivers/md/Kconfig`, `drivers/md/Makefile`; добавляет `drivers/md/dm-default-key.c` (`CONFIG_DM_DEFAULT_KEY`).
   - Реализует цель `default-key` с `DM_TARGET_PASSES_CRYPTO`, поддержкой `wrappedkey_v0` и полными хуками пропуска FBE-запросов (`BIO_SKIP_DM_DEFAULT_KEY`), включая перемещение сырых зашифрованных блоков сборщиком мусора f2fs (`fio->encrypted_page`). По умолчанию открывает только read-only отображения (`allow_writes=0`).
   - Источник: Android Common Kernel `ack-android16-6.12`: `drivers/md/dm-default-key.c`, `include/linux/blk-crypto.h`.

### 1.2 Внедеревные модули (`modules/`)

Собраны и проверены без предупреждений (`W=1`) против `out-stallion`:

- `modules/google-gsa/` (`gsa.ko`) — полная замена штатного `CONFIG_GOOGLE_GSA=m` с командами KDN, DMA bounce-буфером, `gsa_send_cmd`/`gsa_send_dma_cmd` и `devm_of_platform_populate()`. Сохраняет все существующие символы AoC.
- `modules/gsa-gsc/` (`gsa_gsc.ko`) — `/dev/gsc0`, линкуется с `modules/google-gsa/Module.symvers`.
- `modules/dm-default-key/` (`dm-default-key.ko`) — **строго read-only** внедеревная сборка для непатченного ядра: безоговорочно запрещает запись (`-EROFS` в `ctr`, `DM_MAPIO_KILL` в `map`), поскольку в непатченном `vmlinux` нет бита `BIO_SKIP_DM_DEFAULT_KEY` и хуков GC f2fs; при чтении пропускает FBE-запросы по `bio_has_crypt_ctx(bio)`.

### 1.3 Что обязательно требует пересборки ядра (нельзя сделать внедеревным модулем)

1. **Патч 3 (`ufs-exynos` + ядро `ufshcd`)**:
   - В `out-stallion/.config` драйвер `CONFIG_SCSI_UFS_EXYNOS=y` и `CONFIG_SCSI_UFSHCD=y` вкомпилированы в `vmlinux`.
   - Требуются правки в `ufshcd` core: передача `lrbp->crypto_key_slot` в `fill_crypto_prdt()`, пропуск записи стандартных UFSHCI-полей в UTRD при `UFSHCD_QUIRK_KEYS_IN_PRDT`, новый колбэк `vops->reprogram_all_keys()` и экспорт `ufshcd_pause_command_processing()`/`ufshcd_resume_command_processing()`.
   - Кроме того, чтобы встроенный `ufs-exynos` мог вызывать символы `gsa_kdn_*`, нужно либо перевести `CONFIG_GOOGLE_GSA=y` (вместе с `CONFIG_TRUSTY=y`, `TRUSTY_VIRTIO=y`, `TRUSTY_VIRTIO_IPC=y`), либо перевести `CONFIG_SCSI_UFS_EXYNOS=m` (с загрузкой из initramfs).
2. **Патч 4 (хуки пропуска `BIO_SKIP_DM_DEFAULT_KEY` в `struct bio`, `fscrypt`, `f2fs`)**:
   - Изменяет `include/linux/blk_types.h`, `include/linux/blk-crypto.h`, `fs/crypto/block.c` (встроенный код) и `fs/f2fs/data.c`. Без этого патча **нельзя** монтировать userdata на запись (иначе GC f2fs перешифрует FBE-блоки ключом metadata по новому LBA).
3. **Опции конфигурации (`config.fragment`)**:
   - В текущем `out-stallion/.config` выключены `CONFIG_FS_ENCRYPTION`, `CONFIG_UNICODE`, `CONFIG_F2FS_FS_COMPRESSION`, `CONFIG_CRYPTO_HCTR2`, `CONFIG_FS_VERITY`. Без `CONFIG_UNICODE` f2fs с casefold не смонтируется даже на чтение.

### 1.4 Оверлей дерева устройства и конфиг

- `dts/zumapro-stallion-userdata-crypto.dtso` — оверлей поверх `zumapro-stallion.dtb` (проверено: базовый `out-stallion/.../zumapro-stallion.dtb` собран с `__symbols__`, оверлей компилируется `dtc` и без ошибок накладывается `fdtoverlay`).
- `config.fragment` — фрагмент конфигурации ядра для `scripts/kconfig/merge_config.sh`.

---

## 2. Изменения при переносе (API Google 6.x → mainline 7.3) и усиление безопасности

### 2.1 GSA KDN (`gsa.c`, `gsa.h`)
- **Обход S2MPU без pKVM**: в стоковом ядре Google S2MPU программирует гипервизор pKVM. В нашем mainline-ядре гипервизора нет, но `gsa.c` уже реализует безопасное временное открытие `S2MPU_CTRL0 = 0` под `GSA_MB_CMD_WAKELOCK_ACQUIRE` (что гарантирует питание блока GSA и его S2MPU). Все DMA-команды KDN (`PROGRAM_KEY`, `DERIVE_RAW_SECRET`) и GSC (`NOS_CALL`, `TPM_DATAGRAM`) проведены через `gsa_send_dma_cmd()`.
- **Ограничение команд KDN**: перенесены только 4 команды чтения/загрузки ключей (`SET_OP_MODE`, `DERIVE_RAW_SECRET`, `PROGRAM_KEY`, `RESTORE_KEYS`). Команды генерации и переобёртывания (`GENERATE_KEY=70`, `EPHEMERAL_WRAP_KEY=71`) намеренно не добавлялись.
- **Проверка диапазона слотов и очистка памяти**: `slot >= GSA_KDN_SLOT_NUM` (15) отклоняется с `-EINVAL` (слот 15 зарезервирован под самотест CMVP). После каждого обмена DMA-буфер очищается через `memzero_explicit()`.
- **Свойство DT**: вместо стокового `gsa-device` используется принятое в mainline `zumapro.dtsi` (как у AoC) свойство `google,gsa = <&gsa>;` через `gsa_get_device()`.

### 2.2 GSC `/dev/gsc0` (`gsa_gsc.c`, `uapi/linux/gsc.h`)
- **Отличия API 6.1 → 7.3**:
  - `class_create(THIS_MODULE, KBUILD_MODNAME)` → `class_create(KBUILD_MODNAME)` (1 аргумент).
  - `platform_driver.remove` теперь возвращает `void`.
  - `no_llseek` удалён в 6.12+; `.llseek` опущен, используется `nonseekable_open()`.
  - Устаревший `of_get_named_gpio()` / `devm_gpio_request()` заменён на `devm_gpiod_get_optional(dev, "ctdl-ap-irq", GPIOD_IN)` из `<linux/gpio/consumer.h>`.
  - `u64_to_user_ptr()` для указателя `buf` в ioctl-структурах.
- **Исправления и защита**:
  - В исходном `gsa_gsc.c` отсутствовала проверка возвращённого прошивкой `reply_len` против запрошенного буфера (`max_reply_len` / `bbuf_sz`) перед `copy_to_user()` — добавлена.
  - В исходном `gsa_gsc.c` вызов `idr_alloc(..., 0, MAX_DEVICES - 1, ...)` при `MAX_DEVICES=1` передавал `end=0` (без верхней границы), а в `remove()` забыт `idr_remove()` — исправлено.
  - Буфер `s->bbuf` очищается `memzero_explicit()` после каждого ioctl (чтобы ключи Weaver не оставались в когерентной памяти).
  - `GSC_IOC_RESET` по умолчанию заблокирован (`allow_reset=0`), чтобы исключить случайный сброс Titan M2.
  - GPIO `ctdl-ap-irq` сделан опциональным: `GSC_IOC_GSA_NOS_CALL` (основной транспорт Weaver) работает синхронно по прерыванию почтового ящика GSA и не требует этого GPIO; без него просто отключён `poll()`.

### 2.3 UFS Exynos KDN (`ufs-exynos.c`, `ufshcd*`)
- **Порядок подготовки UTRD и PRDT в 7.3**: в ядре Google 6.1 `pixel_ufs_crypto_fill_prdt` обнулял `lrbp->crypto_key_slot = -1` до заполнения UTRD. В mainline 7.3 `ufshcd_setup_scsi_cmd()` (и `ufshcd_prepare_req_desc_hdr_crypto()`) вызывается **раньше** `ufshcd_map_sg()`. Поэтому `ufshcd_prepare_req_desc_hdr_crypto()` теперь принимает `hba` и пропускает запись стандартных UFSHCI-полей в UTRD при `UFSHCD_QUIRK_KEYS_IN_PRDT`, а `fill_crypto_prdt()` получает `lrbp->crypto_key_slot`.
- **Эксклюзивный доступ при смене keyslot**: в 7.3 удалены `hba->scsi_block_reqs_cnt`, `scsi_block_requests()` и второй аргумент у `ufshcd_hold(hba)`. Вместо самописного цикла ожидания дверного звонка из 6.1 используются штатные функции mainline 7.3 `ufshcd_pause_command_processing(hba, 5 * USEC_PER_SEC)` / `ufshcd_resume_command_processing(hba)` (перенесены в `include/ufs/ufshcd.h` и экспортированы). При начальной очистке слотов из `ufshcd_init_crypto()` (когда `hba->ufshcd_state != UFSHCD_STATE_OPERATIONAL`) пауза пропускается, так как запросы ещё не идут.
- **Восстановление ключей после reset/resume**: добавлен `vops->reprogram_all_keys()`, вызываемый из `ufshcd_crypto_enable()`. Это позволяет восстановить все слоты одним вызовом `gsa_kdn_restore_keys()` (как в Google, без риска взаимной блокировки с `pause_command_processing` внутри `ufshcd_hba_start` и с активацией защиты GSA от атак по побочным каналам).
- **Ошибки `derive_sw_secret`**: по контракту mainline 7.3 (`blk-crypto-profile.h`, `drivers/soc/qcom/ice.c`) ошибка невалидного ключа (`-EIO`/`-EINVAL` от GSA) преобразуется в `-EBADMSG`. Операции `import_key`/`generate_key`/`prepare_key` оставлены `NULL` (ключи разворачивает KeyMint).
- **Отложенная инициализация и безопасный откат**: `exynos_ufs_fmp_init()` возвращает `int` и пробрасывает `-EPROBE_DEFER`, если `gsa` ещё не проинициализировался. Если в DT нет `google,gsa`, драйвер сохраняет прежний режим сырых ключей FMP; если `google,gsa` указан, но KDN вернул ошибку — inline crypto отключается без падения UFS.
- **Контроль `HSI2_KDN_CONTROL_MONITOR` (`0x400`)**: читается через уже запитанный и тактируемый `ufs->sysreg` (`sysreg_ufs@13020000`, такт `CLK_GOUT_SYSREG_HSI2` включён в `ufshcd_init_clocks()` до `exynos_ufs_init()`). При расхождении выводится `dev_warn`, без `WARN()`-трассировки.

### 2.4 `dm-default-key` и хуки пропуска FBE (`dm-default-key.c`, `blk_types.h`, `blk-crypto.h`, `fs/crypto/block.c`, `fs/f2fs/data.c`)
- **Отличия API ACK 6.12 → mainline 7.3** (сверено по `drivers/md/dm-inlinecrypt.c`):
  - `BLK_CRYPTO_KEY_TYPE_STANDARD` → `BLK_CRYPTO_KEY_TYPE_RAW`.
  - `blk_crypto_init_key()` принимает 8-й аргумент `BLK_CRYPTO_CFG_ALLOW_HW`.
  - `prepare_ioctl` в 7.3 принимает 5 аргументов `(ti, bdev, cmd, arg, forward)`.
  - `BLK_FEAT_ORDERED_HWQ` отсутствует в 7.3; в `io_hints` выставляется `limits->dma_alignment = limits->logical_block_size - 1`.
  - В `default_key_map()` после `bio_crypt_set_ctx()` вызывается `__blk_crypto_submit_bio(bio)` (возвращает `DM_MAPIO_REMAPPED` для нативного HW-крипто или `DM_MAPIO_SUBMITTED` для fallback).
  - Добавлена проверка выравнивания `iv_offset` по `sector_size`.
- **Хранение флага пропуска**: вместо отдельного поля `bool` в `struct bio` выделен бит `BIO_SKIP_DM_DEFAULT_KEY` (бит 14 из 16) в `bio->bi_flags` — нулевой рост `struct bio`, автоматическая очистка в `bio_reset()`, клонирование в `bio_crypt_clone()`.
- **Унификация fscrypt в 7.3**: в 7.3 вся блочная часть fscrypt сведена в `fs/crypto/block.c` (`fscrypt_set_bio_crypt_ctx` вызывается из `f2fs`, `ext4`, `buffer.c`, `iomap/direct-io.c`). Хук выставляет `BIO_SKIP_DM_DEFAULT_KEY` на все FBE-bio, а `fs/f2fs/data.c` дополнительно выставляет этот бит при GC-перемещении сырых FBE-страниц (`fio->encrypted_page != NULL && IS_ENCRYPTED(inode) && S_ISREG(inode->i_mode)`) и запрещает слияние bio с разными значениями флага пропуска в `f2fs_crypt_mergeable_bio()` и `fscrypt_mergeable_bio()`.
- **Защита read-only по умолчанию**: параметр `dm_default_key.allow_writes` по умолчанию `0` (запрет `BLK_OPEN_WRITE` в `ctr` и `DM_MAPIO_KILL` на запись в `map`).

---

## 3. Что не сделано / не проверено офлайн и почему

1. **Пин прерывания `ctdl-ap-irq-gpios` для `/dev/gsc0`**: в `ref/stock-0.dts` присутствует только базовый SoC DTB `zumapro` (без бортового DTBO `stallion`), где узел `gsc` и номер его GPIO отсутствуют. Угадывать GPIO запрещено правилами безопасности, поэтому GPIO сделан опциональным. Для Weaver (`GSC_IOC_GSA_NOS_CALL`) он не требуется; для `poll()` на старом TPM-пути пин нужно будет взять из декомпилированного DTBO `stallion`.
2. **Оригинальный заголовок `include/uapi/linux/gsc.h`**: отсутствовал в `ref/src/google-modules-soc-gs/`. Структура `struct gsc_ioc_nos_call_req` (24 байта) и `GSC_IOC_GSA_NOS_CALL` (`_IOW('c', 3, ...)`) точно подтверждены по `weaver/gsc.rs` + `gsa_gsc.c`; номера `GSC_IOC_TPM_DATAGRAM` (1) и `GSC_IOC_RESET` (2) соответствуют стандартному UAPI Google `gsc.h`/`citadel.h`, но не проверялись по оригинальному заголовку.
3. **Проверка на реальном железе не выполнялась**:
   - не проверено, разрешает ли прошивка GSA на `stallion` доступ AP к `s2mpu_s0_gsa@16470000` под wakelock (и требуется ли открытие S2MPU на `zumapro` вообще, или буфер уже доступен);
   - не проверено смещение `HSI2_KDN_CONTROL_MONITOR = 0x400` в `sysreg_ufs@13020000` именно на ревизии silicon `stallion`;
   - не проверено совпадение `root of trust` и `boot patchlevel` в Trusty KeyMint при загрузке нашего ядра из слота B (см. `REPORT.md`, разделы A.6 и B.3 п.2);
   - не собирался полный `vmlinux` (исходное дерево и `out-stallion` трогать запрещено), вместо этого выполнена проверка компиляции отдельных патченных `.c`-файлов флагами из `out-stallion` (см. раздел 4).
4. **Userspace-утилита расшифровки**: по заданию переносились только ядерные драйверы, DTS и конфиг. Для фактической загрузки ключа metadata понадобится отдельный минимальный userspace-клиент к Trusty KeyMint (см. `REPORT.md`, раздел B.2), который **никогда** не коммитит `KeyRequiresUpgrade`.

---

## 4. Как проверено офлайн

1. **Внедеревные модули** собраны напрямую тулчейном `clang-r596125` (`ARCH=arm64 LLVM=1 W=1`) против `out-stallion` с нулём ошибок и нулём предупреждений:
   - `modules/google-gsa/gsa.ko` (`vermagic: 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89 SMP preempt mod_unload aarch64`)
   - `modules/gsa-gsc/gsa_gsc.ko`
   - `modules/dm-default-key/dm-default-key.ko`
2. **Серия патчей** проверена командой `git -C build/cache/ubuntu-mobile/kernel/sources apply --check userdata-port/patches/000*.patch` — применяется чисто, строк `Signed-off-by` нет.
3. **Компиляция встроенных патченных файлов** проверена компилятором `clang-r596125` с точными флагами из `out-stallion/.*.o.cmd` (выход в `work/buildcheck/`, исходники не изменялись) — 0 ошибок, 0 предупреждений:
   - `drivers/ufs/core/ufshcd-crypto.c`, `drivers/ufs/core/ufshcd.c`
   - `drivers/ufs/host/ufs-exynos.c` (и с `-DCONFIG_SCSI_UFS_EXYNOS_KDN=1`, и без него)
   - `drivers/md/dm-default-key.c`, `fs/f2fs/data.c`, `block/bio.c`, `fs/crypto/block.c` (с `-DCONFIG_FS_ENCRYPTION=1 -DCONFIG_DM_DEFAULT_KEY_MODULE=1`)
4. **Оверлей DTS** скомпилирован `out-stallion/scripts/dtc/dtc -@ -I dts -O dtb` и успешно объединён с `out-stallion/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dtb` через `fdtoverlay`; проверена привязка phandle `google,gsa` → `gsa@16490000`, `reg` S2MPU `0x16470000` и дочернего узла `gsc`.
5. **Docker-сборка**: не запускалась отдельно, так как хостовый `make` + `clang-r596125` сработали напрямую; команда Docker ниже указана для воспроизведения в контейнерной среде.

---

## 5. Инструкция по сборке

### 5.1 Сборка внедеревных модулей (без пересборки ядра)

Важно собирать `google-gsa` **до** `gsa-gsc` (последний использует `modules/google-gsa/Module.symvers`):

```bash
cd /home/delarun/Projects/LinuxOnPixel
for mod in google-gsa gsa-gsc dm-default-key; do
  docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:$PWD" -w "$PWD" \
    -e HOME="$PWD/build/home" linuxonpixel-kbuild bash -c "
      k=build/cache/ubuntu-mobile/kernel
      export PATH=\"\$PWD/\$k/toolchain/clang-r596125/bin:\$PATH\"
      make -C \$k/out-stallion M=\$PWD/userdata-port/modules/$mod ARCH=arm64 LLVM=1 W=1 modules"
done
```

### 5.2 Полная пересборка ядра (для UFS KDN, fscrypt, casefold, сжатия f2fs и skip-хуков)

1. Применить серию патчей на рабочую копию дерева ядра:
   ```bash
   git -C <kernel-sources> am /home/delarun/Projects/LinuxOnPixel/userdata-port/patches/000*.patch
   ```
2. Подмешать конфиг:
   ```bash
   <kernel-sources>/scripts/kconfig/merge_config.sh -O <out-dir> \
     <out-dir>/.config /home/delarun/Projects/LinuxOnPixel/userdata-port/config.fragment
   ```
3. Собрать `Image`, модули и базовый `zumapro-stallion.dtb` с `ARCH=arm64 LLVM=1`.
4. Собрать и наложить оверлей (или включить изменения из `.dtso` в `zumapro.dtsi` / `zumapro-stallion.dts`):
   ```bash
   <out-dir>/scripts/dtc/dtc -@ -I dts -O dtb \
     -o zumapro-stallion-userdata-crypto.dtbo \
     /home/delarun/Projects/LinuxOnPixel/userdata-port/dts/zumapro-stallion-userdata-crypto.dtso
   fdtoverlay -i <out-dir>/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dtb \
     -o zumapro-stallion-merged.dtb zumapro-stallion-userdata-crypto.dtbo
   ```

### 5.3 Порядок загрузки модулей

**Вариант A — пересобранное ядро с `config.fragment` (`TRUSTY=y`, `GOOGLE_GSA=y`, `SCSI_UFS_EXYNOS_KDN=y`):**
1. `trusty`, `trusty-virtio`, `trusty-ipc`, `gsa`, `ufs-exynos` поднимаются автоматически при старте ядра (UFS при необходимости отложит probe через `-EPROBE_DEFER` до готовности GSA).
2. `modprobe trusty-log` (опционально, для диагностики `boot_info` в `dmesg`).
3. `modprobe sg` (если нужен `/dev/sg1` — **внимание**: не запускать `storageproxyd` на запись TD!).
4. `modprobe gsa_gsc` → появится `/dev/gsc0`.
5. `modprobe dm-mod`
6. `modprobe dm-default-key` (строго без `allow_writes=1` на всех этапах тестирования!)
7. `modprobe f2fs`

**Вариант B — внедеревные модули на текущем ядре (только для ранних проверок GSA/GSC и тестов `dm-default-key` на сыром ключе, без UFS KDN и без FBE/casefold):**
1. `modprobe trusty-core && modprobe trusty-virtio && modprobe trusty-ipc`
2. `rmmod gsa 2>/dev/null || true; insmod gsa.ko s2mpu_probe=1`
3. `insmod gsa_gsc.ko` (при наличии узла `gsc` в DTB)
4. `modprobe dm-mod && insmod dm-default-key.ko`

---

## 6. Правила безопасности (обязательны на всех этапах)

1. **Первый рабочий режим — только чтение**:
   - `dmsetup create ... --readonly` + `mount -o ro,norecovery,inlinecrypt`.
   - Параметр `dm_default_key.allow_writes` держать в `0`.
   - Никогда не монтировать `/metadata` на запись (`-o ro,norecovery` — любая порча `/metadata/vold/metadata_encryption` заставит Android уничтожить все ключи через `deleteAllKeys()`).
2. **Никогда не коммитить обновлённый ключ (key upgrade)**:
   - Userspace-клиент KeyMint должен передавать точные уровни патчей установленного Android (`OS=17`, `security_patch=2026-12-05`, `vendor=2026-12-05` для `CP4A.261205.008.B4`).
   - Если KeyMint вернул `KeyRequiresUpgrade` — **отказать в операции** (или использовать временный обновлённый блоб только в RAM, никогда не перезаписывать `keymaster_key_blob` и никогда не вызывать `deleteKey()` на старом блобе).
3. **Не трогать защищённое хранилище Trusty (RPMB / TD)**:
   - Не запускать `storageproxyd` (или `recovery-tensor-daemon storageproxy`) с отдельным каталогом `/tmp/ss` или любыми операциями записи в TD: первая запись в TD перепишет суперблок в RPMB и сделает TD Android невалидным (эффект сброса к заводским для отпечатков, Gatekeeper и TD-ключей).
4. **Беречь счётчики Weaver на Titan M2**:
   - Не запускать перебор PIN. На этапе проверки `/dev/gsc0` вызывать только `getConfig` (не изменяет счётчики попыток).
5. **Не читать незапитанные регистры PMU/S2MPU**:
   - Доступ к `s2mpu_s0_gsa@16470000` выполняется только через `gsa.c` под `GSA_MB_CMD_WAKELOCK_ACQUIRE`. Не трогать регистры напрямую через `devmem`.

---

## 7. План проверки на телефоне (от безопасных к рискованным)

На каждом шаге при срабатывании **условия остановки** дальнейшие шаги не выполнять.

### Шаг 0. Базовая проверка без записи (GSA mailbox + Trusty log)
- Загрузить Linux (слот B) с наложенным оверлеем, но **без** подключения `dm-default-key` и **без** монтирования `userdata`.
- Проверить `dmesg | grep -iE 'gsa|ufs|trusty'`.
- Прочитать `/sys/kernel/debug/16490000.gsa/sjtag_status`.
- Загрузить `trusty-log` и поискать в `dmesg` сообщения `boot_info` / KeyMint (проверка `root of trust` и `boot patchlevel` без единой записи).
- **Условие остановки**: таймаут почтового ящика GSA (`wedged`), зависание при чтении `sjtag_status`, или ошибки инициализации Trusty.

### Шаг 1. Проверка GSA S2MPU и `/dev/gsc0` (read-only к Titan M2)
- Загрузить `gsa` с `s2mpu_probe=1`, прочитать `/sys/kernel/debug/16490000.gsa/s2mpu_ctrl0` (чтение идёт под wakelock GSA).
- Загрузить `gsa_gsc`, убедиться, что появился `/dev/gsc0` и в `dmesg` есть `initialized /dev/gsc0`.
- Выполнить zero-length probe `GSC_IOC_GSA_NOS_CALL` (`app_id=0, arg_len=0, reply_len=0`), затем read-only вызов Weaver `getConfig` (`APP_ID_WEAVER=0x03`, не расходует попытки).
- **Условие остановки**: перезагрузка/зависание при чтении `s2mpu_ctrl0` (значит адрес/доступ к `0x16470000` требует другого пути — убрать `s2mpu` из оверлея и проверить, работает ли GSA DMA без его открытия); отказ `GSC_IOC_GSA_NOS_CALL` с таймаутом или ошибкой DMA.

### Шаг 2. Проверка UFS KDN инициализации (без монтирования userdata)
- Загрузить пересобранное ядро с патчами `0001..0004` + `config.fragment` + оверлеем (`google,gsa = <&gsa>` на `&ufs`).
- Проверить `dmesg`:
  - `enabled FMP inline encryption with GSA KDN hardware-wrapped keys (15 slots)`;
  - отсутствие предупреждения `unexpected HSI2_KDN_CONTROL_MONITOR`;
  - нормальное обнаружение всех LUN UFS (`/dev/sda..sdd`), отсутствие ошибок чтения на нешифрованном разделе `/metadata` (`mount -o ro,norecovery /dev/disk/by-partlabel/metadata /mnt/meta`).
- Проверить sysfs-профиль криптографии UFS:
  `ls /sys/block/sda/queue/crypto/` — должно показать `hw_wrapped_keys` и `modes/AES-256-XTS`.
- Проверить suspend/resume (или runtime PM) UFS — убедиться, что в `dmesg` нет ошибок `gsa_kdn_restore_keys` и чтение `/metadata` продолжает работать.
- **Условие остановки**: любая ошибка `SMC_CMD_FMP_SECURITY`, `SMC_CMD_SMU`, `kdn: failed to set operating mode`, `unexpected HSI2_KDN_CONTROL_MONITOR`, ошибки I/O на UFS или сбой после resume. При сбое можно мгновенно откатиться на legacy FMP параметром ядра `ufs_exynos.use_kdn=0`.

### Шаг 3. Проверка `dm-default-key` на тестовом loopback/ramdisk (изолированно от userdata)
- Проверить, что `dm-default-key` отказывает в создании rw-таблицы (`dmsetup create test ...` без `--readonly` возвращает `EROFS`).
- Проверить создание ro-таблицы на сыром ключе (`dmsetup create test --readonly` поверх ramdisk/loop с `aes-xts-plain64`) — проверка синтаксиса, `dmsetup table`, `dmsetup remove`.
- **Условие остановки**: любая ошибка/oops/WARN в `dm-default-key`.

### Шаг 4. Развёртывание ключа metadata и монтирование userdata **строго на чтение**
- Смонтировать `/metadata` строго `-o ro,norecovery`, прочитать `keymaster_key_blob`, `encrypted_key`, `secdiscardable`.
- Своим минимальным клиентом KeyMint (без `storageproxyd` на запись TD и с жёстким запретом key upgrade!) получить эфемерно обёрнутый ключ metadata через `begin/finish(DECRYPT)` + `convertStorageKeyToEphemeral`.
  - Если KeyMint вернул `InvalidKeyBlob` (несовпадение `root of trust` / `boot patchlevel` между слотом A и B) — **остановиться**: расшифровка из слота B невозможна без совпадения RoT.
  - Если KeyMint вернул `KeyRequiresUpgrade` — **остановиться**, не записывать и не удалять блоб.
- Создать **read-only** устройство:
  ```bash
  SECTORS=$(($(blockdev --getsz /dev/disk/by-partlabel/userdata) & ~7))
  echo "0 $SECTORS default-key aes-xts-plain64 $EPHEMERAL_HEX 0 /dev/disk/by-partlabel/userdata 0 3 sector_size:4096 iv_large_sectors wrappedkey_v0" \
    | dmsetup create userdata_ro --readonly
  ```
- Проверить суперблок f2fs (только чтение!): `file -s /dev/mapper/userdata_ro` или `dump.f2fs /dev/mapper/userdata_ro` — должен распознаться валидный суперблок f2fs.
- Смонтировать **строго на чтение без replay журнала**:
  ```bash
  mount -t f2fs -o ro,norecovery,inlinecrypt /dev/mapper/userdata_ro /mnt/data
  ```
- Проверить чтение нешифрованных каталогов (`/mnt/data/unencrypted`, `/mnt/data/gsi`, `/mnt/data/apex`) и отсутствие `WARN_ON_ONCE` в `dmesg`.
- **Условие остановки**: невалидный суперблок (ошибка порядка байт IV/ключа KDN), ошибки `EIO`/`EBADMSG` в `dmesg`, любой `WARN_ON_ONCE` из `dm-default-key` или `f2fs`.

### Шаг 5. Чтение FBE DE-файлов (всё ещё только чтение)
- Развернуть системный/пользовательский DE-ключ через KeyMint (без PIN, без key upgrade) и добавить его через `FS_IOC_ADD_ENCRYPTION_KEY` с флагом `FSCRYPT_ADD_KEY_FLAG_HW_WRAPPED` на `/mnt/data`.
- Проверить, что `derive_sw_secret` отработал (имена файлов AES-256-HCTR2 расшифровались) и содержимое DE-файлов читается без ошибок и без `WARN_ON_ONCE` в `dmesg`.
- После размонтирования (`umount /mnt/data && dmsetup remove userdata_ro`) загрузить стоковый Android из слота A и убедиться, что система загружается штатно.
- **Условие остановки**: ошибки `EBADMSG` в `derive_sw_secret`, мусор в содержимом DE-файлов (проблема IV/keyslot в `exynos_ufs_kdn_fill_prdt`), любые предупреждения ядра.

### Шаг 6 (повышенный риск — только после полного прохождения шагов 0–5 и наличия резервной копии)
- Чтение CE-файлов (через Weaver `read(slot, scrypt(PIN))` → KDF v4, всё ещё в режиме `ro,norecovery`).
- Запись в Android userdata (`dm_default_key.allow_writes=1`, `mount -o rw,inlinecrypt`) **не рекомендуется**, пока не проверены на тестовом образе f2fs все сценарии GC с FBE-файлами и совместимость опций Android f2fs (`checkpoint=fs`, `atgc`, `compress_cache`). Для собственного быстрого диска Linux безопаснее использовать путь DSU из `REPORT.md`, раздел C.4.
