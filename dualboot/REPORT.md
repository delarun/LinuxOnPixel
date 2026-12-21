# Дуалбут Android + Linux на Pixel 10a (stallion): разбор

Дата: 2026-12-21. Работа офлайн: телефон не трогался, sudo не использовался, `private/` не читался.
Обозначения: **[факт]** — проверено по файлу или исходнику (путь и строки указаны); **[вывод]** — моё заключение из фактов; **[не проверено]** — проверить можно только на телефоне или по исходникам, которых нет.

Исходники и рабочие файлы:

- `dualboot/src/twrp_device_google_pixels` — OrangeFox Tensor AIO, ветка R12_16 (shallow).
- `dualboot/src/orangefox-tensor-manager` — Android-приложение, к расшифровке отношения не имеет.
- `dualboot/src/vold` — AOSP `platform/system/vold`, HEAD от 2025-03-18.
- `dualboot/src/keymint` — AOSP `platform/system/keymint`: Rust TA и HAL.
- `dualboot/src/twrp-vold-android-14.1/KeyStorage.cpp` — vold из форка TeamWin.
- `dualboot/src/google-modules-soc-gs` — отдельные файлы `kernel/google-modules/soc/gs`, ветка `android-gs-caimito-6.1-android16`, то есть zumapro.
- `dualboot/src/ack-android16-6.12` — `dm-default-key.c` и `blk-crypto.h` из ACK.
- `dualboot/src/aosp-libfiemap`, `dualboot/src/aosp-dsu` — libfiemap, libsnapshot, gsid.
- `dualboot/work/` — rc-файлы из `vendor.img`, `super_empty.img` и таблицы FBPT (`partition0.fbpt` и т.д.), вырезанные из `bootloader.img` (сам он удалён), разобранные из фабричного архива. `system.img` извлекался для проверки и удалён.

---

## 0. Главное, коротко

1. На этом телефоне userdata зашифрована в два слоя: **metadata encryption** (dm-default-key, AES-256-XTS, *аппаратно обёрнутый* ключ) поверх всего раздела и **FBE v2** (содержимое AES-256-XTS, имена AES-256-HCTR2, IV_INO_LBLK_64, тоже обёрнутые ключи). Открытого ключа не видит ни ядро, ни userspace: ключ разворачивает GSA (KDN) по команде из Trusty KeyMint. **[факт]**
2. OrangeFox расшифровывает так: **стоковое ядро** Google (в нём уже есть dm-default-key, KDN, `/dev/gsc0`, Trusty) плюс свой userspace: KeyMint HAL из исходников, свой storageproxy, свой Weaver-клиент к Titan M2 через `/dev/gsc0`, vold из TWRP с отключённым коммитом обновлённых ключей и своей реализацией KDF синтетического пароля v4. **[факт]**
3. На нашем mainline-ядре не хватает: dm-default-key (в 7.3 есть родственный `dm-inlinecrypt`, но без «пропуска» FBE-bio), поддержки обёрнутых ключей в UFS (KDN через GSA), драйвера `/dev/gsc0`, fscrypt, casefold и сжатия f2fs. Код Google открыт (GPL), порт реален, но это несколько недель работы с риском для данных Android. **[факт + вывод]**
4. **Есть путь без расшифровки вообще: образ DSU (Dynamic System Updates).** Android сам создаёт в `/data/gsi/dsu/` закреплённый (pinned) файл. Его физические экстенты записаны в **нешифрованный** `/metadata/gsi/dsu/<slot>/lp_metadata`. Сам Android отображает образ через **dm-linear прямо на сырой userdata, в обход dm-default-key**. Linux может сделать то же: прочитать экстенты из `/metadata` и собрать dm-linear поверх `/dev/sda34`. Ключи не нужны, стирать данные не нужно, данные Android Linux не трогает. **[факт по исходникам AOSP; на телефоне не проверено]**
5. Отдельная проблема для любого варианта: **OTA Android всегда пишется в неактивный слот**, то есть в слот B с ядром Linux (`ro.product.ab_ota_partitions` включает boot, init_boot, vendor_boot, vendor_kernel_boot, dtbo, modem, vbmeta). После каждой OTA загрузочные разделы Linux надо ставить в другой слот. **[факт по списку; вывод о последствиях]**

---

## A. Как OrangeFox расшифровывает userdata на Tensor Pixel

### A.1 Как userdata и metadata зашифрованы на stallion (сток CP4A.261205.008.B4)

`/vendor/etc/fstab.zumapro` (`work/` → `debugfs cat /etc/fstab.zumapro`), строки 27–30 **[факт]**:

```
/dev/block/platform/13200000.ufs/by-name/userdata /data f2fs noatime,nosuid,nodev,discard,reserve_root=32768,reserve_node=8192,resgid=1065,fsync_mode=nobarrier,inlinecrypt,atgc,checkpoint_merge,compress_cache
   latemount,wait,check,quota,formattable,sysfs_path=/dev/sys/block/bootdevice,checkpoint=fs,reservedsize=128M,fscompress,readahead_size_kb=128,
   fileencryption=:aes-256-hctr2:inlinecrypt_optimized+wrappedkey_v0,
   metadata_encryption=:wrappedkey_v0,
   keydirectory=/metadata/vold/metadata_encryption,
   device=zoned:/dev/block/by-name/zoned_device
(вторая строка — ext4 с теми же ключевыми опциями, запасная для GSI)
/dev/block/platform/13200000.ufs/by-name/metadata /metadata f2fs noatime,nosuid,nodev,sync wait,check,formattable,first_stage_mount
```

Что это значит:

- `fileencryption=:aes-256-hctr2:inlinecrypt_optimized+wrappedkey_v0`. Режим содержимого не указан, значит по умолчанию **aes-256-xts**. Имена файлов шифруются **aes-256-hctr2**, это подтверждает и `ro.crypto.volume.options=aes-256-xts:aes-256-hctr2` в vendor `build.prop`. `inlinecrypt_optimized` означает политику fscrypt v2 с флагом IV_INO_LBLK_64: DUN = ino<<32 | lblk, шифрует встроенный в UFS движок. `wrappedkey_v0` означает аппаратно обёрнутые ключи.
- `metadata_encryption=:wrappedkey_v0`: dm-default-key на весь раздел, шифр по умолчанию aes-256-xts, ключ обёрнутый. Всё, что не покрыто FBE (метаданные f2fs, суперблок, каталоги `encryption=None`), шифруется ключом metadata.
- f2fs монтируется с `inlinecrypt`, `fscompress` (сжатие), `quota`, `checkpoint=fs`. В Android на /data используется casefold (`/data/media`). Это на телефоне не проверено, но верно для всех современных Pixel.
- `device=zoned:/dev/block/by-name/zoned_device` — многодисковый f2fs с zoned-LUN. В списке разделов stallion zoned-LUN нет (только sda–sdd). Патч OrangeFox в `patches/files/patches/system/vold/MetadataCrypt.cpp.patch` прямо упоминает, что libfstab пропускает `zoned_device` по `access()`, если узла нет. **[вывод: на stallion userdata однодисковая; проверить на Android: `ls /dev/block/by-name/zoned_device`]**
- `/metadata` — обычный **нешифрованный f2fs**, 64 МБ. **[факт]**
- В vendor `build.prop` стоит `ro.crypto.metadata_init_delete_all_keys.enabled=true`. Если каталог ключа metadata пропадёт, vold вызовет `Keystore::deleteAllKeys()` (`vold/MetadataCrypt.cpp:131-141`). **Портить или форматировать `/metadata` из Linux нельзя никогда**: Android тогда уничтожит все ключи KeyMint. **[факт]**

### A.2 Что запускает OrangeFox

Инициализация лежит в `recovery/root/init.recovery.pixel_common.rc`; rc для stallion и zumapro только импортируют его (`devices/stallion/recovery/root/init.recovery.stallion.rc`, `families/zumapro/recovery/root/init.recovery.zumapro.rc`). **[факт]**

| Шаг | Где | Что делает |
|---|---|---|
| props патча | rc 45–50, `BoardConfig.mk:158-162` | `ro.build.version.security_patch=2099-12-31`, `PLATFORM_VERSION=99.87.36` (классический приём TWRP) |
| ожидание Trusty | rc 54 | `wait /dev/trusty-ipc-dev0` |
| storageproxy | rc 57–59, 119–120 | `recovery-tensor-daemon storageproxy -d /dev/trusty-ipc-dev0 -r /dev/sg1 -p /tmp/ss` — свой Rust-демон вместо стокового `storageproxyd`, которому нужен SystemSuspend. RPMB идёт через SG_IO на well-known LUN UFS, TD-файлы в **/tmp/ss** |
| KeyMint | rc 65, 129–130 | `android.hardware.security.keymint-service.rust.trusty --dev /dev/trusty-ipc-dev0`, собран из AOSP (`docs/decrypt.md`: для zuma и zumapro Rust HAL, C++ HAL не подходит к TA). Манифест VINTF `families/zumapro/etc/vintf/manifest/keymint.xml`: IKeyMintDevice v5, RPC v3, SecureClock, SharedSecret |
| health | rc 71 | для батареи, к крипто не относится |
| Titan M2 | rc 75–80, 152 | `wait /dev/gsc0`, затем `recovery-tensor-daemon weaver`: свой Rust-клиент Weaver к Titan через `/dev/gsc0`, protobuf-путь для M2. Заменяет стоковые `citadeld` и `weaver-service.citadel` |
| vold и keystore2 | патчи в `patches/files/patches/system/{vold,security/keystore2}` | vold из TWRP с `Decrypt.cpp` (порт LockSettings/SyntheticPasswordManager на C++). keystore2 пропатчен так, чтобы недоступный KeyMint не валил запуск |

Стоковый Android для сравнения (`work/init.zumapro.board.rc`) **[факт]**:

- строки 125–127: `on post-fs: wait /dev/sg1; start storageproxyd`;
- строки 490–497: `storageproxyd -d /dev/trusty-ipc-dev0 -r /dev/sg1 -p /data/vendor/ss -t ufs -f 0:…/trusty_userdata -f persist/0:…/trusty_persist -m …/trusty_userdata`.

Сток держит TD-файлы Trusty в `/data/vendor/ss`, то есть внутри зашифрованной userdata. KeyMint — `vendor.keymint.rust-trusty`, плюс отдельный `keymint-service.citadel` (StrongBox на Titan), `weaver-service.citadel` через `citadeld`, `gatekeeper-service.trusty`, `authsecret-service.citadel` (rc в `work/`).

### A.3 Какие интерфейсы ядра нужны этой цепочке **[факт, kernel/google-modules/soc/gs]**

- **Trusty IPC** `/dev/trusty-ipc-dev0` — общение с TA KeyMint, Gatekeeper и storage.
- **Titan M2 на zumapro подключён не по SPI** (`/dev/citadel0` у gs101/gs201), а **через GSA**: `drivers/soc/google/gsa/gsa_gsc.c`. Это chardev `/dev/gsc0`, ioctl NOS_CALL превращается в почтовую команду `GSA_MB_CMD_GSC_NOS_CALL` (строки 58–175) с bounce-буфером по DMA. Документация OrangeFox тоже пишет, что транспорт сам выбирает `/dev/citadel0` или `/dev/gsc0`.
- **Обёрнутые ключи UFS идут через KDN в GSA.** `drivers/ufs/ufs-pixel-crypto.c`:
  - строки 135–220: `keyslot_program` → `gsa_kdn_program_key()`, `derive_sw_secret` → `gsa_kdn_derive_raw_secret()`;
  - строка 313: `key_types_supported = BLK_CRYPTO_KEY_TYPE_HW_WRAPPED`;
  - API в `include/linux/gsa/gsa_kdn.h`: режимы `KDN_FMP_MODE`, `KDN_HW_KDF_MODE`, `KDN_SW_KDF_MODE` и тип дескриптора PRDT или UTRD;
  - реализация в `gsa_core.c:258-393` — почтовые команды `GSA_MB_CMD_KDN_*`.
- **dm-default-key** (ACK, `ack-android16-6.12/drivers/md/dm-default-key.c`, 456 строк): bio с флагом `bi_skip_dm_default_key` (выставляют fscrypt и f2fs для FBE-данных) проходит без изменений (строки 300–306), остальные получают крипто-контекст ключа metadata (строки 308–319). Флаг объявлен в `include/linux/blk-crypto.h:200-207`.
- **fscrypt v2 с обёрнутыми ключами** — `FS_IOC_ADD_ENCRYPTION_KEY` с флагом HW_WRAPPED; f2fs `inlinecrypt`.
- **RPMB** через `/dev/sg*` (SCSI generic на well-known LUN). В стоке это `/dev/sg1`.

### A.4 Как разворачивается ключ metadata (`/metadata/vold/metadata_encryption/key`) **[факт, AOSP vold]**

1. `MetadataCrypt.cpp:120-145` `read_key()` вызывает `retrieveOrGenerateKey(dir, …, kEmptyAuthentication, …)`. Секрета нет, но `KeyAuthentication::usesKeystore()` возвращает true при пустом секрете (`KeyStorage.h:34`), поэтому ключ хранится **через KeyMint, без PIN**.
2. В каталоге лежат `version`, `secdiscardable`, `keymaster_key_blob`, `encrypted_key`. `appId = SHA512(prefix || secdiscardable) + secret` (секрет пуст; `KeyStorage.cpp:183-194`, 413). `keymaster_key_blob` — AES-256-GCM ключ KeyMint с `APPLICATION_ID=appId`, `NO_AUTH_REQUIRED` и, если TA поддерживает, **`ROLLBACK_RESISTANCE`** (`KeyStorage.cpp:117-134`).
3. vold через keystore2 (Domain::BLOB) делает KeyMint `begin/finish` DECRYPT над `encrypted_key` и получает «storage key». Это KeyMint-блоб с `TAG_STORAGE_KEY` (`KeyStorage.cpp:136-146`, генерация), то есть **долгосрочно обёрнутый** ключ.
4. Для `wrappedkey_v0` вызывается `exportWrappedStorageKey()` → KeyMint `convertStorageKeyToEphemeral()` (`KeyStorage.cpp:148-157`, `Keystore.cpp:162`). Получается **эфемерно обёрнутый** ключ, действительный до перезагрузки.
5. Ключ в hex уходит в таблицу dm `default-key … wrappedkey_v0` (`MetadataCrypt.cpp:155-205`). Ядро передаёт его в `gsa_kdn_program_key()`, GSA разворачивает ключ в слот KDN. Открытый ключ в памяти AP не появляется.

То же устройство у ключей DE: системный `/data/unencrypted/key` и пользовательский `/data/misc/vold/user_keys/de/0`. Им тоже не нужен PIN, только KeyMint. **[вывод из того же кода `retrieveKey`; пути взяты из vold FsCrypt.cpp, конкретные строки не цитирую]**

### A.5 PIN → синтетический пароль → CE-ключ **[факт, патч OrangeFox на TWRP Decrypt.cpp]**

Это порт `SyntheticPasswordManager` (Java, system_server) на C++:

1. Читаются `/data/system_de/0/spblob/*`: `.pwd` (параметры scrypt), `.weaver` (номер слота; патч `Decrypt.cpp.patch` 39–53 добавляет упакованный 5-байтовый формат), `.spblob`.
2. scrypt(PIN) даёт ключ Weaver. `Weaver.read(slot, key)` на Titan M2 возвращает секрет. Неверный ключ увеличивает счётчик троттлинга Titan.
3. Затем keystore2 расшифровывает (ключ `synthetic_password_*`), после этого AES-GCM с personalized appId.
4. **v4 (Android 17)**: последний KDF — SP800-108 в режиме счётчика, PRF HMAC-SHA512, L=256 (`Decrypt.cpp.patch:112-160`). Код *перебирает* варианты KDF: пробует `fscrypt_unlock_ce_storage()` и при неудаче берёт следующий из `fox_kdf.conf` (строки 129–135 и ниже). Перебор не тратит попытки Weaver: чтение Weaver уже прошло.

### A.6 Привязки к состоянию загрузки и как OrangeFox их обходит

TA KeyMint (AOSP `system/keymint`, это ядро Trusty KeyMint; что именно он используется в прошивке Pixel, — **[вывод]**):

- **Root of trust** входит в скрытые параметры каждого блоба (`keymint/common/src/tag.rs:255-265`, `ta/src/lib.rs:407`). Это `verified_boot_key`, `device_boot_locked`, `verified_boot_state` (`lib.rs:585-589`). **Дайджест vbmeta в привязку не входит.** Если у загрузчика другой ключ vbmeta или другое состояние (ORANGE/GREEN), все ключи Android становятся нерасшифровываемыми, `InvalidKeyBlob`. Это безопасный отказ, но расшифровки не будет.
- **Уровни патчей** (`lib.rs:426-500`): OS version, OS patchlevel и vendor patchlevel приходят **от userspace HAL** (`set_hal_info`, один раз за загрузку, `lib.rs:602-612`). Boot patchlevel приходит **от загрузчика** (`set_boot_info`, только в early boot, `lib.rs:556-596`). Если уровень ключа ниже текущего, TA отвечает `KeyRequiresUpgrade`. Если выше («из будущего»), отвечает **`InvalidKeyBlob`**, понизить нельзя.
- **Опасная ловушка.** AOSP vold при обновлении пишет новый блоб и сразу (вне checkpoint) делает `CommitUpgradedKey`: переименовывает файл и вызывает **`keystore.deleteKey(old)`** (`vold/KeyStorage.cpp:209-231`, 357–366). Удаление rollback-resistant ключа необратимо. Если чужая система (recovery или Linux) представится с *более высоким* уровнем патча и закоммитит обновление, стоковый Android с его настоящим уровнем увидит ключ «из будущего». **Ключ metadata будет потерян вместе со всей userdata.**
- Как с этим живёт OrangeFox **[факт]**:
  - заявляет OS 99.87.36 и патч 2099-12-31 (`BoardConfig.mk:158-162`, rc 45–50), поэтому ключи Android для TA всегда «старые», и это не `InvalidKeyBlob`;
  - **TWRP vold закомментировал коммит обновления**: `twrp-vold-android-14.1/KeyStorage.cpp:363-381`. Обновлённый блоб пишется только в `keymaster_key_blob_upgraded`, старый остаётся и не удаляется. Стоковый vold при следующей загрузке удалит этот остаток (`DeleteUpgradedKey`, `vold/KeyStorage.cpp:302-318, 340-341`). Обновлённый блоб нужен лишь на время сессии.
  - Root of trust совпадает, потому что загружается **стоковое ядро** со стоковым `vbmeta` в том же слоте; заменён только recovery-ramdisk в `vendor_boot`. Ключ vbmeta остаётся ключом Google. **[вывод]**
  - Boot patchlevel даёт загрузчик из стокового boot/vbmeta, поэтому он совпадает с Android.
- В стоковом `boot.img` поле `os_version` в заголовке равно 0 (проверено скриптом: `hdr 4 os 0.0.0 patch 2000-00`). Уровень патча boot берётся из AVB-свойств, а не из заголовка. Что именно загрузчик Pixel отдаёт в TA, если `boot_b` наш и без AVB-футера, а `vbmeta_b` стоковый, — **[не проверено]**.

---

## B. Может ли Linux на нашем mainline смонтировать userdata Android на чтение и запись

### B.1 Чего нет в ядре (`build/cache/ubuntu-mobile/kernel/sources`, `.config` из `out-stallion`)

| Компонент | В нашем дереве | Открытая реализация | Размер порта |
|---|---|---|---|
| **dm-default-key** | Нет. Есть **upstream `drivers/md/dm-inlinecrypt.c`** (620 строк, `Documentation/admin-guide/device-mapper/dm-inlinecrypt.rst`), поддерживает `keytype:hw-wrapped` (стр. 271), только aes-xts-plain64. Но на bio с готовым крипто-контекстом даёт **`WARN_ON_ONCE`** (стр. 455) и пропуска FBE-bio не умеет. `CONFIG_DM_INLINECRYPT` выключен (`.config:2804`) | ACK `dm-default-key.c` (456 строк, GPL) + поле `bi_skip_dm_default_key` и хуки в block, fscrypt и f2fs (патчи ANDROID в ACK) | Средний: таргет почти готов в виде dm-inlinecrypt, но нужны изменения в `struct bio`, fscrypt и f2fs (в том числе GC зашифрованных блоков). Порядка 500–900 строк чужих патчей в ядро 7.3 |
| **Обёрнутые ключи в UFS** | Фреймворк blk-crypto HW_WRAPPED в mainline есть (`ufs-qcom.c:269-312`, только qcom). `ufs-exynos.c:1431-1510`: FMP **только с сырыми ключами в PRDT** (`key_types_supported = RAW`, стр. 1497), включается через SMC `FMP_SECURITY DESCTYPE_3` | `ufs-pixel-crypto.c` (362 строки) + `ufs-exynos-crypto.c` (278) из google-modules; API уже в форме `blk_crypto_ll_ops` с `derive_sw_secret` | Средний–крупный: режим KDN (`gsa_kdn_set_operating_mode(HW_KDF, …)`) несовместим с текущей FMP-инициализацией. Нужны слоты ключей, restore после power collapse, отладка на живом UFS |
| **GSA: KDN** | `drivers/soc/google/gsa.c` (876 строк) — наш почтовый драйвер только для AoC (команды 90–92, 100, 150–151; стр. 76–94), KDN нет | `gsa_core.c:258-393` (GPL) | Малый по коду (около 150 строк). Но KDN передаёт блоб через DMA bounce-буфер, а S2MPU GSA в стоке программирует гипервизор. Наш драйвер уже обходит это для AoC (комментарий в `gsa.c` 18–23). Риск средний |
| **Titan M2 (`/dev/gsc0`)** | Нет | `gsa_gsc.c` (470 строк, GPL) поверх той же почты GSA | Малый–средний |
| **Trusty** | **Есть**: `drivers/trusty/*`, `CONFIG_TRUSTY=m`, `TRUSTY_VIRTIO_IPC=m`, `TRUSTY_LOG=m`, даёт `/dev/trusty-ipc-dev0` | — | 0 |
| **RPMB** | `CHR_DEV_SG=m` есть (`CONFIG_RPMB` не нужен) | — | 0 |
| **fscrypt** | `# CONFIG_FS_ENCRYPTION is not set` (`.config:11296`), `CRYPTO_HCTR2` выключен (11689) | mainline | Только конфиг: `FS_ENCRYPTION`, `FS_ENCRYPTION_INLINE_CRYPT`, `CRYPTO_HCTR2` |
| **f2fs: casefold** | `# CONFIG_UNICODE is not set`. Без него f2fs с casefold **не монтируется** (`fs/f2fs/super.c:1564-1568`) | mainline | Конфиг |
| **f2fs: сжатие** | `# CONFIG_F2FS_FS_COMPRESSION is not set` | mainline | Конфиг (+LZ4/ZSTD) |
| **fs-verity** | `# CONFIG_FS_VERITY is not set` | mainline | Конфиг |
| **quota** | `CONFIG_QUOTA=y` | — | 0 |
| **zoned** | `# CONFIG_BLK_DEV_ZONED is not set`. Без него f2fs с blkzoned не монтируется (`super.c:1575-1600`) | mainline | Нужен, только если на stallion всё же есть zoned-LUN (по списку разделов нет) |
| **binder** | `ANDROID_BINDER_IPC=y`, `BINDERFS=y` | — | 0 (для chroot-HAL) |

### B.2 Userspace: стоковый стек в chroot или свой минимальный

- **Стоковый стек в chroot** (по образцу omamobile, где модем, Goodix HAL, KeyMint, Gatekeeper и storageproxyd уже работают в vendor-chroot: `upstream/omamobile/device/cheetah/FINGERPRINT-PLAN.md:47-52, 137-144`). Понадобятся servicemanager, keystore2 с базой в `/data/misc/keystore` (DE-ключ системы), vold (свойства init, fs_mgr, dm-default-key с таким именем таргета), KeyMint HAL, Weaver HAL (`weaver-service.citadel` + `citadeld` → `/dev/gsc0`), свой storageproxyd. Плюс собственный код вместо LockSettingsService для синтетического пароля, как `Decrypt.cpp` в TWRP. Объём большой; property-service придётся эмулировать. **[вывод]**
- **Свой минимальный инструмент** (рекомендую, если вообще идти этим путём): маленький Rust-клиент, который говорит с TA KeyMint напрямую через `/dev/trusty-ipc-dev0` в формате `system/keymint` (crate `wire`, Apache-2.0). Делает `set_hal_info` с **точными** значениями Android: release 17, `security_patch=2026-12-05`, vendor 2026-12-05 из `system.img` и `vendor.img` этой сборки. Дальше `begin/finish(DECRYPT)` над `encrypted_key` и `convertStorageKeyToEphemeral`. Затем таблица dm-default-key и `FS_IOC_ADD_ENCRYPTION_KEY` для DE-ключей. **Никогда** не писать обновлённые блобы. Для CE добавляются Weaver через `/dev/gsc0` (протокол есть в Rust у OrangeFox: `include/recovery-tensor-daemon/weaver/`), чтение блоба из sqlite keystore2 и KDF v4. Порядка 1,5–3 тыс. строк. **[вывод]**

### B.3 Конкретные риски для данных Android

1. **Обновление ключа при несовпадении уровня патча.** Если Linux заявит OS, vendor или boot уровень выше, чем у Android, и чей-то код закоммитит обновлённый блоб (стоковый vold в chroot сделает это, `KeyStorage.cpp:357-366`), старый rollback-resistant ключ удаляется. Android получит `InvalidKeyBlob` и потеряет **всю** userdata. Защита: точные уровни, vold только с отключённым коммитом (как TWRP) или свой код без записи.
2. **Несовпадение root of trust.** Если для слота Linux загрузчик отдаёт другой verified_boot_key или другое состояние, ключи просто не откроются. Это безопасно, но тупик. Узнать можно без записи: Trusty KeyMint при `set_boot_info` логирует `"Setting boot_info to {:?}"` (`lib.rs:579`; вариант «TEE-provided» — `lib.rs:1107`), а у нас есть `trusty-log`. **[не проверено, что продовый TA Pixel пишет этот лог]**
3. **Trusty secure storage (RPMB, TD).** TD-файлы Android лежат в `/data/vendor/ss`. Если storageproxyd в Linux обслуживает TD из другого каталога (OrangeFox — `/tmp/ss`, omamobile — свой), первая же запись TD обновляет суперблок в RPMB. Тогда TD Android выглядит «откатанным» (`FINGERPRINT-PLAN.md:155, 169-190`: «writes Trusty's TD superblock to the RPMB (the same kind of write as an Android factory reset)»). **Это касается и отпечатка под Linux на stallion при сохранённом Android**: так могут сломаться отпечатки, Gatekeeper и TD-ключи Android. **[вывод]**
4. **Weaver и Titan.** Правильный PIN не тратит попыток. Неверный увеличивает троттлинг Titan (задержки растут). Аппаратного «стирания после N попыток» для Weaver я не нашёл. `titan-wipe` у OrangeFox вызывается только в Format Data. **[вывод]**
5. **f2fs, записанный другим ядром.**
   - Без настоящего dm-default-key с пропуском FBE-bio любой GC или перемещение блоков зашифрованных файлов в Linux перешифрует их ключом metadata по новому сектору. Это **тихая порча файлов Android**. Монтирование только на чтение безопасно; запись — только после полного порта skip-хуков.
   - Различия mainline и ACK в f2fs (atgc, compress_cache, checkpoint_merge, pinned-секции, device_alias) — риск низкий–средний.
   - Нельзя монтировать во время незавершённого checkpoint после OTA (`checkpoint=fs`).
6. **`/metadata`.** Любая порча ведёт к `deleteAllKeys` при следующей загрузке Android (A.1).

**Итог по B:** полный путь в стиле OrangeFox на mainline технически возможен, но это несколько недель работы ядра: KDN, gsc, dm-default-key со skip-хуками, конфиг. Каждый эксперимент на чтение-запись рискует всеми данными Android. Для цели «у Linux есть быстрый собственный диск» он избыточен.

---

## C. Дуалбут без расшифровки данных Android

### C.1 Ужать userdata и добавить раздел Linux в GPT LUN0 (sda)

- **[факт]** `bootloader-stallion-17.0-16433847.img` — пакет FBPK. Внутри для каждого LUN лежит таблица `partition:0..3` в формате «FBPT v2» (разобрано в `work/partition*.fbpt`). Для LUN0 это 34 раздела в точности как на телефоне. **userdata последняя**, у неё размер 1024 МиБ и `flags=0x10`; это, по-видимому, «растянуть до конца LUN». У остальных фиксированные размеры (persist 128M … super 8136M).
- **[вывод]** При `fastboot flash bootloader` (flash-all, Android Flash Tool) загрузчик сверяет и, судя по всему, **переписывает GPT по FBPT**. В логах прошивки Pixel встречаются строки «Validating/Flashing partition partition:0». Раздел Linux из таблицы исчезнет, userdata снова растянется. Данные Linux физически останутся, запись в таблице восстанавливается по сохранённым смещениям. f2fs Android меньше раздела, это допустимо. Тот же механизм служит **страховкой**: при ошибке в GPT LUN0 сам загрузчик (LUN1/2) не задет, и `fastboot flash bootloader` должен вернуть таблицу.
- **[факт/вывод]** OTA таблицу разделов не трогает: в `ro.product.ab_ota_partitions` есть abl, bl1, bl2, bl31, gcf, gsa, gsa_bl1, ldfw, pbl, tzsw, boot… и нет `partition:N` (`families/zumapro/family.json`). `fastboot -w` и сброс к заводским затрагивают только userdata и metadata.
- **Реакция Android.** dm-default-key берёт размер с блочного устройства (`MetadataCrypt.cpp:156-160`). f2fs в ужатом разделе больше устройства и не смонтируется: Android предложит сброс. **Нужен один wipe.** Вариант без wipe: заранее ужать f2fs онлайн (`F2FS_IOC_RESIZE_FS`, root в Android) и только потом менять GPT. Это возможно, но рискованно: pinned-файлы, OTA-COW, atgc.
- Писать GPT из Linux можно (sgdisk по `/dev/sda`, сектор 4096). На этом LUN лежат persist, efs, modem, metadata и всё остальное, то есть ошибка там опасна. Делать один раз, с резервной копией первых и последних мегабайт LUN.
- **Прецеденты** на Tensor Pixel я не нашёл. На Snapdragon-телефонах это делают постоянно (OnePlus 6 + postmarketOS: sgdisk в recovery, Renegade Project / Windows on ARM).
- Оценка: надёжно и быстро, переживает OTA, но **нужен один wipe Android** (или рискованный shrink с root). После flash-all таблицу нужно восстанавливать.

### C.2 Свободное место в `super` или раздел неактивного слота

- **[факт]** `super_empty.img`: Virtual A/B (`header flags 0x1`). Группы `google_dynamic_partitions_a/_b` по 8132 МиБ при размере super 8136 МиБ. Комплект слота: system 963 MB + system_dlkm 12 + system_ext 492 + product 4869 + vendor 964 + vendor_dlkm 25 = **6985 МиБ**, плюс `system_other` во втором слоте 145 МиБ. **Свободно около 1000 МиБ.**
- **[факт]** vendor: `ro.virtual_ab.enabled=true`, `compression`, `userspace.snapshots`, `ublk`. При OTA COW сначала размещается в свободном месте super, остальное уходит в `/data/gsi/ota`. Разделы неактивного слота в VAB пустые и при OTA пересоздаются. `fastboot update-super` из flash-all пересоздаёт метаданные LP.
- Оценка: около 1 ГБ для root Linux мало, место конфликтует с COW, flash-all его сотрёт. **Не годится.**

### C.3 Образ в userdata без FBE-ключей

- **[факт]** В Android есть каталоги `encryption=None`: `/data/gsi` (gsid.rc), `/data/apex` (init.rc:709), `/data/preloads` (815), `lost+found` (864). Но при metadata encryption **всё**, включая суперблок f2fs, зашифровано ключом metadata. Без него Linux не видит даже структуры f2fs.
- **Ключ metadata** (и ключи DE) **не зависит от PIN**: для них достаточно KeyMint, без Weaver, LockSettings и keystore2 (A.4). Но всё равно нужны: Trusty KeyMint с правильными root of trust и уровнями патча, `convertStorageKeyToEphemeral`, **KDN в GSA в ядре** (ключ обёрнутый), dm-default-key. Механизма меньше, чем для FBE, но вся ядерная часть из B.1 остаётся. Сырой ключ dm-crypt здесь не поможет: ключа просто нет в открытом виде.
- **Если ключ metadata есть:**
  - файлы из каталогов `encryption=None` читаются через dm-default-key + f2fs без FBE;
  - файлы в DE-каталогах читаются, если добавить DE-ключи (тоже без PIN);
  - **запись** в f2fs Android по-прежнему требует skip-семантики (B.3 п.5), иначе портятся FBE-файлы.
  - Честно: путь возможен, но по трудоёмкости это почти полный порт из B.

### C.4 DSU (Dynamic System Updates): **ключи не нужны**

**[факт, исходники AOSP]**:

- `fiemap_writer.cpp:92-170` `DeviceMapperStackPop()` спускается по стеку dm до **нижнего** устройства (raw userdata).
- `image_manager.cpp:194-200`: образы на dm-устройстве не сохраняются; хранятся экстенты относительно сырого раздела.
- `image_manager.cpp:228-235`: «*data is dm-crypt, or FBE + dm-default-key. This means the zeroes written by libfiemap were encrypted, so we need to map the image in and correct this*». Образ **отображается через dm-linear на сырую userdata** (`MapWithDmLinear`, 540–557) и пишется в открытом виде, в обход ключа metadata. Это нужно затем, чтобы first-stage init смог смонтировать DSU до расшифровки /data.
- Экстенты хранятся в **`/metadata/gsi/dsu/<slot>/lp_metadata`** (формат LP, как у super) на нешифрованном f2fs `/metadata`. Каталог данных `/data/gsi` создаётся с `encryption=None` (gsid.rc в `system.img` этой сборки).
- В `system.img` CP4A.261205.008.B4 есть `priv-app/DynamicSystemInstallationService`, `gsid`, `gsi_tool`.
- gsid оставляет после установки свободное место размером со **весь super** (`partition_installer.cpp:355-373`), чтобы не мешать OTA VAB. Установка делается только приложением DynamicSystem (`ENFORCE_SYSTEM` в `gsi_service.cpp`), но запускается штатно и без root: `adb shell am start-activity -n com.android.dynsystem/.VerificationActivity -a android.os.image.action.START_INSTALL -d file:///…/system_raw.gz --el KEY_SYSTEM_SIZE … --el KEY_USERDATA_SIZE <байты>` (developer.android.com/topic/dsu).

**Что делает Linux [вывод]:**

1. Смонтировать `/metadata` на чтение без восстановления (`-o ro,norecovery`) или прочитать файлы образа userspace-инструментом.
2. Разобрать `lp_metadata` и взять экстенты `userdata_gsi` (DSU-«userdata»).
3. `dmsetup create linuxroot` с таблицей из линейных отрезков `/dev/sda34`.
4. Использовать как root: ext4, при желании внутри LUKS/dm-crypt (AES-CE на ARMv8 быстрый). Скорость — сырой UFS.

**Почему это безопасно для данных Android:**

- f2fs считает эти блоки занятыми закреплённым файлом. GC их не перемещает, discard не трогает.
- Linux не трогает ни один блок вне экстентов и ничего не пишет в `/metadata`.
- wipe не нужен. Расшифровывать ничего не нужно, данные Android Linux не читает.

**Риски и неизвестные:**

- f2fs может **снять закрепление** после `gc_pin_file_threshold` (по умолчанию 2048) неудачных *foreground* GC (`fs/f2fs/file.c:3612-3626`, `gc.c:751-761`). Если Android переместит образ, а Linux продолжит писать по старым экстентам, **данные Android будут испорчены**. Android и сам полагается на ту же гарантию (DSU, COW для OTA), foreground GC почти не бывает при запасе свободного места, плюс есть `pinned_secmap`. Правила: держать в Android запас места; в Linux на каждой загрузке сверять `lp_metadata` и сигнатуру своей ФС в начале и конце образа, при любом расхождении отказываться монтировать на запись и **никогда не делать mkfs автоматически**.
- Если в Android нажать «Discard» в уведомлении DSU, образ будет удалён и root Linux потерян. Если нажать «Restart» (загрузить DSU), GSI может отформатировать `userdata_gsi`. В качестве system можно поставить заглушку, тогда DSU просто не загрузится. **[не проверено]**
- Устанавливается ли неподписанный образ DSU (документация требует подписи Google или OEM; на разблокированном загрузчике проверка, по моему опыту, снимается). Хранит ли gsid выключенную установку между перезагрузками и мешает ли установленный, но не запущенный DSU приёму OTA (в libsnapshot отдельной проверки нет: `snapshot.cpp`, grep). **[не проверено]**
- Постоянное уведомление DSU в Android (косметика). Объём ограничен: свободное место минус размер super (около 8 ГБ).
- Оценка: усилие **малое** (разбор LP — небольшая программа на Python или C в initramfs; dm-linear есть в ядре; f2fs-модуль есть). Переживает OTA. **wipe не нужен.**

### C.5 Внешний носитель (USB-C host)

- **[факт]** `zumapro-stallion.dts:1370-1394`: TCPC max77779 — `power-role = "sink"`, комментарий «a sink with no link to the USB controller's role yet». `&usb` 1840–1856: `dr_mode = "peripheral"`, `maximum-speed = "high-speed"`. Источника VBUS (OTG-boost зарядника max77779) и связки ролей нет.
- Нужно: dual-role у dwc3 + `usb-role-switch` от TCPM, PDO источника, регулятор VBUS в драйвере зарядника. Только USB 2.0 (около 35–40 МБ/с). Порт занят флешкой: ни кабеля к ПК (NBD), ни зарядки без хаба с PD.
- Оценка: среднее усилие, данные Android в безопасности, но это не «без кабеля» в смысле удобства.

### C.6 Свободные разделы

Подходящих нет **[факт по FBPT]**:

- persist, efs, efs_backup, modem_userdata, mfg_data — калибровки и NV, трогать нельзя;
- trusty_persist и trusty_userdata — хранилище Trusty;
- metadata, fips, ufs_internal, klog, misc, frp — служебные;
- modem_a/b по 300M — прошивка модема своего слота, OTA её перезаписывает;
- boot, vendor_boot, vendor_kernel_boot по 64M — заняты.

Под root (несколько ГБ) нет ничего.

---

## D. Рекомендация

### Этапы

**Этап 0 — безопасный эксперимент, только чтение, Android не меняется.**
В текущем Linux (root по NBD):

1. Посмотреть разделы: `blockdev --getsize64 /dev/sda34`, `ls /dev/disk/by-partlabel`.
2. Смонтировать `/metadata` (sda10) `-o ro,norecovery` и посмотреть `/metadata/gsi/` и `/metadata/vold/metadata_encryption/` (только `ls -l`).
3. Пока DSU не установлен, ожидаемо увидеть пустые `dsu/` и `ota/`. Это проверяет, что Linux читает `/metadata` без побочных эффектов.
4. Попутно: `modprobe trusty-log` (если Trusty поднимается) и поиск `boot_info` в dmesg. Это сведения о root of trust для пути OrangeFox, тоже без записи.

**Этап 1 — DSU-образ как будущий root Linux.**
В Android (по adb, без root):

1. Установить DSU с `KEY_USERDATA_SIZE` = 16–32 ГБ и маленьким system-образом-заглушкой (или настоящим GSI).
2. Перезагрузиться в обычный Android **2–3 раза** и убедиться, что DSU не удалён.
3. В Linux прочитать `lp_metadata`, собрать dm-linear **только на чтение** и проверить, что видны нули или заголовок, записанный gsid.
4. Затем `mkfs.ext4` (или LUKS) **один раз вручную** и запись.
5. Загрузиться в Android и проверить, что всё цело: `dumpsys gsi`, `gsi_tool status`, приложения.
6. Только после этого переносить root с NBD.

**Этап 2 — эксплуатация.**

- initramfs при каждой загрузке: сверить `lp_metadata` и сигнатуры начала и конца ФС, иначе отказ (RAM-rescue, без mkfs).
- Регламент OTA: после каждой OTA Android переходит в другой слот, ставим загрузочные образы Linux в освободившийся слот.
- Отпечаток и любой Trusty storage в Linux **не включать**, пока Android живёт на том же телефоне (B.3 п.3).

**Этап 3 (по желанию) — если когда-нибудь понадобится доступ к файлам Android.**
Сначала доступ на чтение только к каталогам `encryption=None` и DE через ключ metadata (KDN + dm-default-key/dm-inlinecrypt в режиме RO), потом, может быть, CE.

### Когда путь «как OrangeFox» имеет смысл

Должно выполняться всё сразу:

1. Нужен именно **доступ Linux к файлам Android** (фото, загрузки), а не просто свой диск.
2. Подтверждено, что у слота Linux root of trust совпадает с Android (этап 0, `boot_info`) или его можно сделать совпадающим, и известен boot patchlevel.
3. Портированы и отлажены на чтение KDN (GSA) + `ufs-pixel-crypto`, `/dev/gsc0`, dm-default-key со skip-хуками; включены `FS_ENCRYPTION`, `UNICODE`, `F2FS_FS_COMPRESSION`, `HCTR2`.
4. Код Linux не может закоммитить обновлённый ключ и не трогает TD Trusty.
5. Есть свежая внешняя копия важных данных Android.

Альтернатива проще: доступ к файлам Android по сети или MTP из самого Android.

### Таблица

| Вариант | Данные Android в безопасности? | Один wipe? | Переживает OTA Android? | Усилие | Главное неизвестное |
|---|---|---|---|---|---|
| **DSU-образ + dm-linear (C.4)** | Да, если f2fs не снимет pin (держать запас места; проверки в initramfs) | Нет | Да, образ в /data; gsid оставляет место для OTA (загрузку Linux переносить в другой слот) | **Малое** (дни) | Хранится ли DSU между загрузками, ставится ли без подписи, не блокирует ли OTA, поведение pin в f2fs Android |
| Ужать userdata + свой раздел (C.1) | Да после wipe; запись GPT LUN0 — разовая рискованная операция | **Да** (без wipe только с root и online-shrink f2fs) | Да (OTA GPT не трогает); `flash bootloader`/flash-all восстановит GPT по FBPT, запись придётся вернуть | Малое–среднее | Как загрузчик Pixel проверяет и переписывает GPT (флаг 0x10), реакция на «лишний» раздел |
| Свободное место в super (C.2) | Да | Нет | Нет (COW VAB, flash-all) | Малое | — (около 1 ГБ, бесполезно) |
| Только ключ metadata, файлы None/DE (C.3) | Чтение да; запись опасна без skip-порта | Нет | Да, если не трогать ключи | Крупное (KDN, dm-default-key, KeyMint-клиент) | root of trust и boot patchlevel слота Linux; работа KDN без гипервизора (S2MPU) |
| Полная расшифровка «как OrangeFox» (B) | **Риск потери всей userdata** (обновление ключа, TD Trusty, f2fs) | Нет | Нужно сверять уровни патча после каждой OTA | **Очень крупное** (недели) | То же + Weaver и KDF v4, keystore2 DB |
| USB-флешка через OTG (C.5) | Да | Нет | Да | Среднее (DT, TCPM, VBUS) | OTG-boost max77779 в нашем драйвере; занятый порт, USB 2.0 |
| Свободный раздел (C.6) | — | — | — | — | Подходящих нет |

### Что я не смог проверить

- Всё, что требует телефона:
  - есть ли `zoned_device`;
  - какие фичи f2fs userdata включены (суперблок под dm-default-key, не прочитать);
  - что загрузчик отдаёт в KeyMint для слота B с нашими образами;
  - пишет ли продовый Trusty KeyMint лог `boot_info`;
  - поведение DSU на Android 17 stallion: установка неподписанного образа, хранение выключенной установки, отношение к OTA;
  - как именно загрузчик обрабатывает изменённый GPT и флаг `0x10` у userdata в FBPT.
- Что Trusty KeyMint TA в прошивке Pixel построен ровно из AOSP `system/keymint` (имя HAL `rust.trusty` на это указывает, но бинарь TA я не разбирал).
- Точная строка AOSP FsCrypt.cpp для путей DE-ключей не цитируется (взята из общего знания vold; файл есть в `src/vold/FsCrypt.cpp`).
- Прецедентов переразметки UFS именно на Tensor Pixel я не нашёл.
