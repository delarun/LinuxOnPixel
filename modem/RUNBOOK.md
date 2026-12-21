# Модем Pixel 10a (S5400) под нашим Arch: пошаговый план до первого звонка

Составлено 21.12.2026 на ПК, без телефона. Ни один шаг ниже ещё не выполнялся. Цель: (a) модем ONLINE и SIM видна, (b) регистрация в МегаФоне (25002), (c) первый звонок по коммутации каналов (CSFB или 2G/3G, без VoLTE) со звуком на громкой связи.

Сокращения путей:

- `PORT` = `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a` (порт omamobile для 10a, только чтение);
- `PXL` = `upstream/pixelinux`;
- `SIT` = `packages/modem-sit` (наш форк клиента SIT с `voice = cs`);
- `STAGE` = `modem/stage` (дерево от `/`, переносится на телефон tar'ом);
- «тел.» = команда на телефоне от root (`tools/pixel-ssh`), «ПК» = команда на ПК из корня проекта.

Каждое утверждение, которое не очевидно, снабжено ссылкой `файл:строки`.

---

## 0. Что уже сделано на ПК (этот агент)

| Что | Результат |
| --- | --- |
| Образы vendor chroot из декабрьского заводского образа | `PORT/tools/extract-vendor-chroot -p modem -d stallion` и `-p modem-svc -d stallion` в контейнере `linuxonpixel-kbuild`: оба прошли, `SOURCE` = `google/stallion/stallion:17/CP4A.261205.008.B4/16951543`. Профиль `modem`: 1517 файлов, 32 МБ (cbd, rfsd, gnssd, kepler.bin, carrierconfig, sh, toybox); `modem-svc`: 1509 файлов, 96 МБ (shared_modem_platform, vndservicemanager, servicemanager, VINTF, `firmware/uecapconfig` 75 МБ). Журналы: `modem/logs/extract-*.log`. cbd, rfsd, shared_modem_platform совпали побайтно с `factory/img-dec/ril/` |
| Прокладка (shim) и заглушки chroot | Без них раннер не стартует (`PORT/packages/omamobile-gnss/lib/omamobile-vendor-chroot:128,132-136`). Собраны документированным путём без NDK (`PORT/packages/omamobile-gnss/bionic/Makefile:13-20,38-57`): clang r596125 из `build/cache/ubuntu-mobile/kernel/toolchain`, заголовки AOSP bionic `android16-release` (коммит 09a271af5574, скачаны с android.googlesource.com в `modem/work/aosp-bionic`), линковка с bionic из декабрьского chroot. `-Werror` прошёл. **На телефоне не проверялись.** |
| Пакеты в `STAGE` | `install` каждого пакета в отдельный DESTDIR: omamobile-modem 0.1.29, наш `SIT` 0.3.57, omamobile-mmd 0.1.5, из omamobile-gnss 0.2.12 только раннер chroot, shim и заглушки, из omamobile-device-stallion 0.1.15 только файлы модема и звонков. Тесты `SIT`: 387 OK, 17 пропущено (перезапущено 21.12) |
| Свои файлы | `modem/files/`: чёрный список модулей модема, страж UFS для Arch, `modem-preflight` (проверки только на чтение), `modem-props`, `nv-check`, `ufs-guard`, конфиг `modem-sit.conf` для МегаФона |
| Повторяемость | `modem/build-stage` пересобирает всё (`--clean`: и chroot тоже). Список файлов с источниками: `modem/stage-manifest.tsv`. `modem/.gitignore` не пускает в git `stage/`, `stage-optional/`, `work/`, `logs/`: там бинарники Google |

Не делалось: ничего на телефоне; `/etc/omamobile/modem-nv.sha256` и `/var/lib/omamobile-vendor/modem/props.conf` не подготовлены на ПК (в них данные этого телефона, их делают шаги B2, B3); `usbroot/init` не менялся (предложение в разделе «Страж хранилища»); C-утилиты пакета устройства (`reboot-to`, `stallion-speaker-tuning`, `stallion-tcpc-switch`) не собраны: для модема не нужны, для aarch64 нет sysroot glibc в контейнере.

---

## 1. Правила безопасности и как они выполняются у нас

| Правило (источник) | У порта | У нас |
| --- | --- | --- |
| Разделы NV (`efs`, `efs_backup`, `modem_userdata`, `persist`, `modem_a/b`) только для чтения и не смонтированы; модем работает на копиях в RAM, сверенных с резервной копией (`PORT/AGENTS.md:15,205`; `PORT/device/stallion/MODEM-PLAN.md:12`) | Страж в initramfs + udev | Вручную `blockdev --setro` при каждой загрузке. Добавлено: udev-правило `10-linuxonpixel-ufs-ro.rules` (ставит ro любому диску/разделу UFS при появлении), `60-omamobile-modem-nv-ro.rules` из omamobile-modem, `ufs-guard check`. Профиль сам откажется стартовать, если раздел NV не ro или смонтирован (`PORT/packages/omamobile-modem/profiles/modem.conf:115-122`) и если копия в RAM не совпала с `modem-nv.sha256` (`modem.conf:132-143`). Постоянный страж в initramfs: раздел «Страж хранилища» |
| Оверлей NV выключен: всё, что модем пишет в NV, теряется при остановке (`PORT/AGENTS.md:15`) | `/etc/omamobile/modem-nv-overlay-enable` | Не создавать. `modem-preflight` даёт FAIL, если он есть |
| Проверка NV против резервной копии перед каждым шагом с питанием и после любой зависшей или сброшенной загрузки (`MODEM-PLAN.md:12`; `PORT/AGENTS.md:17`) | `tools/nv-backup --check` | `/usr/lib/linuxonpixel/nv-check` (только чтение, печатает SAME/DIFFERENT, хэши не печатает) |
| После любой загрузки стокового Android (включая откат в слот A) NV меняется: нужна новая резервная копия (`PORT/AGENTS.md:17`; `PORT/device/stallion/BRINGUP-M2.md:228` — `persist` DIFFERENT после отката) | — | Если `nv-check` даёт DIFFERENT: стоп, новая копия `private/nv-backup-*` (делает основной сеанс), новый `modem-nv.sha256` |
| Один запуск модема за загрузку; никогда не останавливать и не запускать заново в той же загрузке, упавший модем не перезапускать (`MODEM-PLAN.md:13,17`; `PORT/AGENTS.md:204`) | Метки и защёлка | Те же скрипты: `omamobile-stallion-modem-up` отказывается, если `cpif` уже загружался (`PORT/packages/omamobile-device-stallion/bin/omamobile-stallion-modem-up:132-134`); профиль отказывается при метке `/run/omamobile-modem/profile-started` (`modem.conf:335-350`). Также sitd: второй старт на том же CP не поддерживается (`SIT/systemd/omamobile-sitd.service:5-6`). Любая повторная попытка = перезагрузка |
| Модули модема не грузятся сами; `pcie_gs201_cp` нужен с `allow_hw=1`, параметр задаётся при загрузке модуля (`modem-up:199-206`; `PXL/devices/stallion/modem/README.md:79`) | `omamobile-stallion-guards.conf` | **Сейчас на телефоне cpif уже загружен автоматически** (есть rmnet0..29). Нужен `linuxonpixel-modem.conf` и перезагрузка до первого старта. Файл порта `omamobile-stallion-guards.conf` не ставить: он запрещает и panthor, gs_decon, brcmfmac, pcie_gs201, phy_zuma_pcie (`PORT/.../vendor/modprobe.d/omamobile-stallion-guards.conf:8-18`) |
| После каждого шага с изменением питания модема: `dmesg | grep ufshcd_err_handler` (`PORT/AGENTS.md:202`; `MODEM-PLAN.md:15`). Каждое выключение CP стоит одного восстановленного прохода обработчика ошибок UFS | — | Считать строки до и после каждого шага C. Корень у нас на NBD, поэтому сбой UFS не роняет систему, но это признак беды |
| Запрет сна, пока CP поднят (`PORT/AGENTS.md:203`; `modem-up:186-193`) | Блокировка через `systemd-inhibit` | Та же блокировка (`omamobile-stallion-modem-nosleep`). Владельцу: **не усыплять телефон кнопкой**, пока модем поднят. После нажатия Power проверить `systemd-inhibit --list`; никакого `rtcwake` и записи в `/sys/power/state` |
| Не читать BAR модема (0x40000000-0x405fffff), не делать `devmem`/mmap `resource*`; `lspci`/`setpci` безопасны (`PORT/AGENTS.md:145`) | — | Ни один шаг ниже этого не делает |
| Не читать регистры PMU из userspace (`PORT/AGENTS.md:18`) | — | `modem-preflight` их не трогает; M0.4 порта про PMU 0x3ec4 пропускаем |
| Пины читать по одному контроллеру за раз (`PORT/AGENTS.md:147`; `MODEM-PLAN.md:100`) | — | Шаг A5, по желанию |
| Ворота GPIO-часов должны быть критическими (`PORT/AGENTS.md:173`; `MODEM-PLAN.md:101`) | — | `modem-preflight` читает `zumapro_gpio_peric0/clk_flags` |
| Страховка перед рискованным шагом: поток журнала ядра на ПК, мёртвая рука для шагов, которые могут оборвать USB (`PORT/AGENTS.md:22-27`) | Скрипты стадий | Шаг C0. Мёртвая рука для модема (по образцу `MODEM-PLAN.md:245`): `systemd-run --on-active=...` с остановкой профиля |
| Спрашивать человека перед каждой перезагрузкой и каждой необратимой записью (`PORT/AGENTS.md:10`) | — | Все шаги «Владелец» ниже |
| Модем с поднятым CP зависал дважды на холостом цикле питания PCIe-канала (через 40 мин и 16 ч), без oops и без сброса сторожевым таймером (`MODEM-PLAN.md:222-240`) | Ручной старт, остановка после теста | Так же: после теста модем останавливать (C6). Не оставлять поднятым без присмотра |
| Сторожевые таймеры ядра ABL на 10a оставляет выключенными (`PORT/device/stallion/NOTES.md:73`); зависание с модемом не сбрасывается само (`MODEM-PLAN.md:237`) | — | Зависание = владелец держит Power (~30 с, `PORT/AGENTS.md:28`). Каждый такой сброс съедает попытку слота B (ниже) |

### Счётчик попыток слота B и откат в слот A

- Слот B никто не помечает успешным, поэтому каждая загрузка B, включая сброс после зависания, тратит одну из трёх попыток ABL; на нуле ABL грузит слот A (`PORT/device/stallion/BRINGUP-M2.md:18`; `PORT/AGENTS.md:133`).
- У нас в слоте A — рабочий Android владельца, `userdata` его. Откат не уничтожит наш корень (он на ПК), но стоковый Android перепишет `persist`, `efs`, `modem_userdata` (`BRINGUP-M2.md:228`) — после этого `nv-check` даст DIFFERENT и профиль модема откажется стартовать до новой резервной копии. И Linux снова придётся запускать через fastboot.
- `reboot-to bootloader` на 10a ABL игнорирует, если не держать Volume Down (`NOTES.md:63`; `BRINGUP-M2.md:276`): владелец держит Volume Down до перезагрузки.
- Перед этапом C у слота B должно оставаться **не меньше двух попыток** (одна на возможный сброс, одна на загрузку после него). `modem-preflight` пытается прочитать их из `devinfo` (только чтение, раскладка Google DevInfo.h, как у `PXL/devices/stallion/boot/slot-health:47-58,116-120`; сам этот инструмент привязан к октябрьскому загрузчику 15819938 и на нашем 16433847 откажется). Если запись не 3.15 или не читается — смотреть в fastboot: `fastboot getvar slot-retry-count:b`, `slot-successful:b`.
- Не помечать слот B успешным (это запись в `devinfo`), пока владелец отдельно не решит.

---

## 2. Ядро: чего хватает и чего нет

Сравнение `PORT/kernel/configs/omamobile.config` + `PORT/device/stallion/kernel.config` с `build/cache/ubuntu-mobile/kernel/out-stallion/.config` (каждая строка фрагментов):

- Отличаются только 4 опции: `CONFIG_SPMI_BITBANG`, `CONFIG_GOOGLE_CP_SPMI` (шина SPMI модема, `PORT/device/stallion/kernel.config:15-19`) и не относящиеся к модему `CONFIG_DRM_PANEL_SAMSUNG_S6E3FC5`, `CONFIG_FB_SIMPLE`. SPMI модему не нужна: модем выходил в ONLINE с этими драйверами в чёрном списке, и порт их не отправлял (`BRINGUP-M2.md:447,463`; `MODEM-PLAN.md:49`).
- Нужное есть: `EXYNOS_MODEM_IF=m`, `SEC_MODEM_S5100=y`, `SHM_IPC=m`, `LINK_DEVICE_PCIE=y`, `LINK_DEVICE_PCIE_IOCC=y`, `CP_PKTPROC=y`, `CP_PKTPROC_UL=y`, `CH_EXTENSION=y`, `MODEM_IF_QOS=y`, `PCIE_GS201_CP=m`, `PHY_ZUMA_PCIE=m`, `F2FS_FS=m` (RAM-копии NV — f2fs, `modem.conf:126-127,202`), `ANDROID_BINDERFS=y` и `ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"` (modem-svc, `omamobile-vendor-chroot:181-187`), `BOOT_CONFIG=y` (cdt_hwid из `/proc/bootconfig`), `BLK_DEV_LOOP=y`, `NAMESPACES`/`PID_NS`/`USER_NS`, `EXYNOS_GNSS_IF_SPI=m`, `RMNET=m`. `PM_WAKELOCKS` нет — профиль это учитывает (`modem.conf:273-296`).
- В исходниках ядра есть правки S5400 из порта: одиночный MSI-вектор (`sources/drivers/soc/google/cpif/modem_ctrl_s5100.c:796`, «S5400: MSI offers»), doorbell в BAR0 (`s51xx_pcie.c:491-546`), `samsung,s5400-modem` (`shm_ipc.c:49`) — это и есть то, что дало ONLINE у порта (`MODEM-PLAN.md:72-73,171`).
- Модули в архиве `modules-7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89.tar.zst`: `cpif.ko`, `shm_ipc.ko`, `pcie-gs201-cp.ko`, `phy-zuma-pcie.ko`, `gnss_spi.ko`, `gnssif.ko`, `f2fs.ko`; `modules.dep`: `cpif` зависит от `pcie-gs201-cp` и `shm_ipc`.
- Дерево устройства: `out-stallion/stallion/stallion-overlaid.dtb` содержит `/cpif` (`samsung,exynos-cp`, `mif,name = "s5400"`, без `status`, т. е. включён) и `pcie@12100000` (`google,zumapro-pcie-cp`, `okay`) — оверлей `modem-cpif` применён. Узла SPMI модема нет (оверлей `modem-spmi` не применён — и не нужен).

**Модули: в чёрный список** (`STAGE/usr/lib/modprobe.d/linuxonpixel-modem.conf`): `cpif`, `shm_ipc`, `pcie_gs201_cp`, `gnss_spi`, `gnssif` (+ `spmi_bitbang`, `google_cp_spmi` на будущее). **Не** в чёрный список: `phy_zuma_pcie`, `pcie_gs201` (Wi-Fi, `PXL/devices/stallion/modem/README.md:79`).

**Порядок загрузки** (делает только `omamobile-stallion-modem-up:205-211`, вручную не повторять): `phy_zuma_pcie` → `pcie_gs201_cp allow_hw=1` → `shm_ipc` → `cpif` → (`gnss_spi`, `gnssif`, без ошибки если нет) → `pcie_aspm policy=performance`. Никогда не `rmmod` их.

---

## 3. Конфиг для МегаФона

`STAGE/etc/omamobile/modem-sit.conf` = конфиг форка по умолчанию с правками (имена ключей из `SIT/lib/paths.py:40-52`, `SIT/etc/omamobile/modem-sit.conf:85-107,162-178`):

```ini
[network]
ims = no                    # VoLTE у МегаФона в конфиге Android выключен
ims_pcscf_from_isim = no
voice = cs                  # звонки и SMS по коммутации каналов (SIT/lib/service.py:344)
rat = lte-gsm-wcdma         # SET_PREFERRED_NTW_TYPE 9 до включения радио (SIT/lib/cs.py:193)
country = ru                # 8XXXXXXXXXX и 9XXXXXXXXX -> +7 (SIT/lib/sms_codec.py:28-38)
nr = off                    # по умолчанию
carrier_manifest =          # пусто: в cfg.db декабрьского образа у 25002 (carrier_id 1016 «MegaFon») нет манифеста
[audio]
card = auto                 # карта AoC; на 10a — маршрут громкой связи TAS2572 (SIT/lib/voice_audio.py:50-55)
```

Важно: `[network]`-ключи читаются только из `/etc/omamobile/modem-sit.conf`; из `/usr/lib/omamobile/modem-sit.conf.d/*.conf` берутся только `[audio]` и `[control] follow_screen` (`SIT/lib/paths.py:22-32,55-70`). Поэтому `sim_slot = auto` в `50-stallion.conf` порта (`PORT/.../modem-sit.conf.d/50-stallion.conf:8`) у нас ни на что не влияет, а `card = none` оттуда перекрыт нашим `card = auto`.

**Почему `rat = lte-gsm-wcdma` для первого теста.**

- С `rat = auto` sitd ничего не отправляет и ждёт регистрации именно в LTE (`SIT/lib/bringup.py:472,553-558`): на краю покрытия LTE запуск упадёт по таймауту 180 с, а повторить можно только перезагрузкой.
- С любым другим `rat` годится регистрация в любой RAT, а также только CS через 20 с (`bringup.py:318,559-571`).
- `lte-gsm-wcdma` (Android NETWORK_MODE_LTE_GSM_WCDMA = 9) оставляет LTE, где у порта и pixelinux проверены регистрация и интернет на этом модеме (`MODEM-PLAN.md:250-251`; `PXL/devices/stallion/modem/README.md:11`). Android показывал у МегаФона домен CS «HOME» на LTE, т. е. совмещённую регистрацию: звонок пойдёт через CSFB, как у стокового Android с выключенным VoLTE. 2G остаётся запасным путём, если 3G в месте теста выключен.
- Чистый `gsm` (только 2G) — запасной вариант для второй загрузки (D2), если CSFB не сработает. Минус: интернет-канал на GPRS может не подняться, а сбой интернет-канала завершает запуск sitd (`bringup.py:44-46`).
- Что модем выполняет `0x070a` так, как его называет Android, **на железе не проверено** (`SIT/lib/cs.py:185-191`). Модем может сохранить тип в NV; у нас NV — копия в RAM, оверлей выключен, так что после остановки ничего не останется.

---

## 4. Порядок работ

Обозначения: **Риск** — нет / низкий / средний / высокий. **Владелец** — шаг, при котором нужен человек у телефона или его решение.

### Этап A. Только чтение, текущая загрузка (ничего не меняется)

**A1. Ядро, дерево, модули.** Риск: нет.
```sh
uname -r                                     # 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89
tr -d '\0' < /proc/device-tree/cpif/mif,name; echo     # s5400
ls -d /sys/module/{cpif,shm_ipc,pcie_gs201_cp,phy_zuma_pcie} 2>&1
cat /sys/module/pcie_gs201_cp/parameters/allow_hw 2>/dev/null   # ожидается N, если автозагрузился
cat /sys/devices/platform/cpif/modem_state 2>/dev/null          # OFFLINE (PXL README:3)
dmesg | grep -cE 'Power on CP|BOOTING|ONLINE'                   # 0: CP не включался
```
Ожидание: `cpif`, `shm_ipc`, `pcie_gs201_cp` загружены автоматически (есть rmnet*), `allow_hw` = N, CP OFFLINE. Это нормально и безопасно, но **старт в этой загрузке невозможен** (`modem-up:132-134,201-204`).
Стоп: в журнале строки «Power on CP», «link up» — модем кто-то включал. Записать и не продолжать без разбора.

**A2. Страж хранилища и разделы NV.** Риск: нет.
```sh
for p in efs efs_backup modem_userdata persist modem_a modem_b devinfo; do
  d=$(basename $(dirname $(grep -lx PARTNAME=$p /sys/class/block/*/uevent))); echo "$p $d ro=$(cat /sys/class/block/$d/ro)"; done
grep -E '^/dev/sd' /proc/mounts                 # пусто
for s in /sys/block/sd*; do echo "${s##*/} ro=$(cat $s/ro)"; done
dmesg | grep -c ufshcd_err_handler             # записать число
```
Проходит: все ro=1, ничего с UFS не смонтировано. Стоп: хоть один раздел NV ro=0.

**A3. NV против резервной копии.** Риск: нет (только чтение ~1 ГБ).
ПК (хэши не печатаются на экран):
```sh
grep -E '^[0-9a-f]{64}  (efs|efs_backup|modem_userdata|persist|modem_a|modem_b)\.img$' \
  private/nv-backup-20261221/SHA256SUMS > /tmp/claude-1000/modem-nv.sha256   # в RAM ПК
tools/pixel-ssh 'umask 077; cat > /run/modem-nv.sha256' < /tmp/claude-1000/modem-nv.sha256
```
тел. (после B1 есть `nv-check`; до него — тот же цикл вручную):
```sh
for p in efs efs_backup modem_userdata persist modem_a modem_b; do
  d=$(basename $(dirname $(grep -lx PARTNAME=$p /sys/class/block/*/uevent)))
  w=$(awk -v f=$p.img '$2==f{print $1}' /run/modem-nv.sha256)
  [ "$(sha256sum < /dev/$d | cut -d' ' -f1)" = "$w" ] && echo "$p SAME" || echo "$p DIFFERENT"; done
```
Проходит: шесть SAME. В копии `modem_a` и `modem_b` одинаковы (сверено по SHA256SUMS на ПК). Стоп: любое DIFFERENT — стоковый Android загружался после копии; нужна новая копия.

**A4. Данные загрузчика для cbd, память, часы.** Риск: нет.
```sh
grep -c '^androidboot.cdt_hwid = ' /proc/bootconfig      # 1 (значение не печатать)
grep '^androidboot.slot_suffix' /proc/bootconfig          # "_b"
ls /sys/firmware/devicetree/base/chosen/ | grep -E '^(plat|config)$'   # оба (cbd читает, modem.conf:278-291)
grep -iE '^ *(e8000000|ea400000|f6200000)-' /proc/iomem   # reserved, не System RAM (MODEM-PLAN.md:99,138)
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug
cat /sys/kernel/debug/clk/zumapro_gpio_peric0/clk_flags   # CLK_IS_CRITICAL (AGENTS.md:173)
```
Стоп: нет `cdt_hwid` (без него прошивка CP зависает после INIT_END, `PORT/packages/omamobile-modem/modem/props.conf:43-50`); нет `/chosen/plat` или `config`; `clk_flags` без CLK_IS_CRITICAL.

**A5 (по желанию). Линии модема, по одному контроллеру за команду** (`MODEM-PLAN.md:100,139-145`). Риск: низкий (чтение debugfs).
```sh
grep -E 'gpp12-[23]|gpp8-3|gpp16-[0-3]' /sys/kernel/debug/pinctrl/10840000.pinctrl/pins   # затем отдельно:
grep 'gpp21-6' /sys/kernel/debug/pinctrl/10c40000.pinctrl/pins
grep -E 'gpa7-3|gpa3-[23]' /sys/kernel/debug/pinctrl/154d0000.pinctrl/pins
grep -E 'gpa5-[0-2]' /sys/kernel/debug/pinctrl/154e0000.pinctrl/pins
```
(точные имена каталогов посмотреть `ls /sys/kernel/debug/pinctrl/`). Ожидание: выходы ap2cp в 0, gpp21-6 вход с подтяжкой вниз, gpa5-1 читает 1. Стоп: выход ap2cp в 1 — загрузчик оставил модем включённым.

**A6. Звук, службы, SIM.** Риск: нет.
```sh
cat /proc/asound/cards                # есть ли google,stallion-aoc-snd-card
lsmod | grep -E '^(aoc_core|aoc_alsa_dev|trusty_core|snd_soc_tas2781_i2c) '
systemctl is-active ModemManager NetworkManager
NetworkManager --print-config | grep -i unmanaged
ls /usr/lib/firmware/updates/aoc-stallion.bin
```
**Владелец:** SIM МегаФона — физическая карта в лотке или eSIM? Наш форк не умеет переназначать слоты (ключа `sim_slot` в `SIT/lib/*.py` нет). Лоток модем по умолчанию отдаёт логическому слоту 0 = `/dev/umts_ipc0`, с которым работает sitd (`MODEM-PLAN.md:175`; `PXL/devices/stallion/modem/README.md:7`). eSIM сидит на втором стеке: тогда этот план не годится без доработки форка. Также нужно отключить PIN на SIM: sitd не вводит PIN и при блокировке завершает запуск (`SIT/lib/bringup.py:397-400`).

### Этап B. Установка (пишет в корневую ФС на ПК, железо не трогает)

**B1. Скопировать дерево.** Риск: низкий. Ничего не включается: ни одной ссылки `wants`, модули модема — только в чёрный список.
ПК:
```sh
modem/build-stage            # если что-то менялось; иначе дерево уже готово
tar -C modem/stage --owner=0 --group=0 --numeric-owner -cf - . |
  tools/pixel-ssh 'tar -C / --no-overwrite-dir -xpf - && systemctl daemon-reload && udevadm control --reload'
```
Файлы, совпадающие по пути с пакетами Arch, отсутствуют (кроме двух файлов mmd, которые вынесены в `stage-optional/mmd-without-modemmanager`). Откат: удалить файлы по списку `modem/stage-manifest.tsv`.

**B2. Контрольные суммы NV.** Риск: низкий.
тел.: `install -D -m600 /run/modem-nv.sha256 /etc/omamobile/modem-nv.sha256 && /usr/lib/linuxonpixel/nv-check`
Проходит: шесть SAME.

**B3. Свойства этого телефона.** Риск: низкий.
тел.: `/usr/lib/linuxonpixel/modem-props` — пишет `/var/lib/omamobile-vendor/modem/props.conf` (0600): `ro.hardware=stallion`, `ro.boot.hardware.platform=zumapro`, `ro.boot.cdt_hwid` и `persist.vendor.modem.cdt_hwid` из `/proc/bootconfig`, ничего не печатая (`MODEM-PLAN.md:82`; `PXL/devices/stallion/modem/README.md:77`). Они перекрывают `gs201`/`cheetah` из общего `props.conf` пакета (`PORT/packages/omamobile-modem/modem/props.conf:10-11`; порядок чтения `omamobile-vendor-chroot:165`). Никогда не копировать файл с телефона.

**B4. Владелец: служебная платформа модема.** `touch /etc/omamobile/modem-svc-enable` включает `shared_modem_platform` — закрытый демон Google, работает от root в chroot (`PORT/.../omamobile-stallion-modem-svc.service:8-13`; `MODEM-PLAN.md:86`). Без него модем на запросы UE capability не получает ответа: у порта eSIM не регистрировалась на стеке 0, а данные пошли только с ним (`MODEM-PLAN.md:204-206,254`). pixelinux регистрировал физическую SIM тоже с ним (`PXL/devices/stallion/modem/README.md:11,15`). Рекомендация: включить. Решение — владельца.

**B5. Владелец: страж UFS при загрузке.** Риск: низкий. `systemctl enable linuxonpixel-ufs-guard` и изменение `usbroot/init` (раздел «Страж хранилища»; пересборку initramfs и boot-образов делает основной сеанс).

**B6. Звук для звонка.** Если A6 показал карту AoC — ничего не делать. Если карты нет: нужен `/usr/lib/firmware/updates/aoc-stallion.bin` (есть на ПК в `build/vendor-fw/out/usr/lib/firmware/updates/`, извлечён основным сеансом) и `stage-optional/aoc-blacklist` (запрет автозагрузки AoC, чтобы `aoc_core` не остался не привязанным: `PORT/AGENTS.md:180`). Ставить вместе, вступает в силу после перезагрузки B7. Сам старт AoC — шаг C1.

**B7. Проверка и перезагрузка. Владелец.** Риск: низкий; тратит одну попытку слота B.
тел.: `/usr/lib/linuxonpixel/modem-preflight`. Перед перезагрузкой ожидаемы только FAIL «cpif is loaded already» (и, если B4 не сделан, WARN). Записать число попыток слота B из вывода.
Перезагрузка: `systemctl reboot` (модем не запущен, останавливать нечего). Если попыток слота B меньше трёх, владелец держит Volume Down → fastboot → `fastboot --set-active=b` (даёт три попытки, `BRINGUP-M2.md:18`) → `fastboot reboot`.
После загрузки: снова `modem-preflight` — **0 FAIL**. Стоп: любой FAIL; `cpif` снова загружен (чёрный список не сработал).

### Этап C. С питанием модема, только при владельце, на зарядке

Общие условия этапа C (`MODEM-PLAN.md:15-16`; `PORT/AGENTS.md:203`): телефон на зарядке, батарея > 50 %; у слота B ≥ 2 попыток; владелец рядом и готов держать Power ~30 с при зависании; модем запускается только один раз за загрузку.

**C0. Страховки.** Риск: нет.
ПК, отдельный терминал (журнал ядра на ПК, `PORT/AGENTS.md:23`):
```sh
tools/pixel-ssh 'journalctl -kf -o short-monotonic' | tee modem/logs/phone-kmsg-$(date +%Y%m%d-%H%M).log
```
тел.: `dmesg | grep -c ufshcd_err_handler` (записать), `/usr/lib/linuxonpixel/nv-check` (шесть SAME).
Мёртвая рука на время теста (по образцу `MODEM-PLAN.md:245`; останавливает профиль, то есть выключает CP — это разрешённая остановка, а не перезапуск):
```sh
systemd-run --unit=x-modem-deadman --on-active=40min /usr/bin/systemctl stop omamobile-sitd omamobile-stallion-modem
```
Снять, если тест закончен раньше: `systemctl stop x-modem-deadman.timer`.

**C1. AoC (звук), если его ещё нет.** Риск: низкий-средний. AoC стартует раз за загрузку, модули AoC никогда не выгружать (`PORT/AGENTS.md:179-181`).
тел.: `systemctl start omamobile-stallion-aoc` (не запускать `omamobile-stallion-aoc-start` руками).
Ожидание: в журнале «did become online with 94 services», карта `google,stallion-aoc-snd-card` в `/proc/asound/cards`, усилители TAS2572 привязаны (`BRINGUP-M2.md:304`).
Стоп: метка `/var/lib/omamobile/stallion-aoc-started` осталась, oops, строка UFS. Откат: перезагрузка (AoC останется выключенным, пока не `--retry`).

**C2. Модем до ONLINE.** Риск: **средний-высокий**. **Владелец.**
тел.:
```sh
dmesg | grep -c ufshcd_err_handler
/usr/bin/omamobile-stallion-modem-up        # без --phone и --gnss: sitd стартуем руками в C3, mmd пока не нужен
```
Что делает скрипт (`modem-up:127-256`): проверки и отказы; блокировка сна; защёлка `/var/lib/omamobile/modem-bringup-started`; модули в порядке из раздела 2; `omamobile-vendor-chroot modem check` (только чтение); при наличии `/etc/omamobile/modem-svc-enable` — `omamobile-stallion-modem-svc.service` до загрузки CP; профиль `modem` как временный юнит `omamobile-stallion-modem`: RAM-копии NV (640 МБ tmpfs, `modem.conf:189`), сверка с `modem-nv.sha256`, солёные контрольные суммы NV (`modem.conf:211-212`), версия baseband из TOC (`modem.conf:259-271`), rfsd, через 2 с cbd один раз, `CBD_ATTEMPTS=1` (`modem.conf:75,378-410`); затем ждёт ONLINE 60 с.
Ожидание в журнале (как у порта, `MODEM-PLAN.md:125,171`): «RAM copy matches the backup» ×5, «baseband version g5400i-260818-261007-B-16536938», «Power on CP», «Load CP BL1», «S5400: MSI offers 1 vector(s)», boot stage 0x3FFF, затем 0xFFFF, канал вниз и снова вверх Gen3, «s5400->state changed (BOOTING -> ONLINE)» через ~2 с после включения; в выводе скрипта «modem OK: CP ONLINE». Строки «umts_ipc0/oem_ipc3 not opened» до старта sitd — норма (`MODEM-PLAN.md:171`).
Проходит: `/usr/lib/omamobile-vendor/omamobile-modem-cp state` → ONLINE; `systemctl is-active omamobile-stallion-modem omamobile-stallion-modem-svc` → active; `systemd-inhibit --list` содержит omamobile-stallion-modem; число строк `ufshcd_err_handler` не выросло; нет oops.
Стоп (и ничего не перезапускать):
- скрипт отказал до загрузки модулей (вывод назовёт причину) → исправить причину, **перезагрузка не нужна только если `cpif` ещё не загрузился** (`ls /sys/module/cpif`), иначе перезагрузка;
- «No HW config path can be found» / «BIN() open fail» — не создан каталог `radio/image` (у порта исправлено в 0.1.29, `MODEM-PLAN.md:164`);
- `-EINVAL`/`-EOPNOTSUPP` от режима загрузки, boot stage не доходит до маски, «check_boot_status fail», CRASH до ONLINE (`MODEM-PLAN.md:125`) → записать строки CPIF, перезагрузка;
- «differs from the backup» → NV изменился, новая копия.
Откат: `systemctl reboot` (Владелец). Защёлка: если старт не дошёл до ONLINE, следующая загрузка откажется, пока человек не удалит `/var/lib/omamobile/modem-bringup-started` после чтения `/var/log/omamobile/modem.log` (`modem-up:166-171`).
После шага: `dmesg | grep ufshcd_err_handler`.

**C3. sitd: SIM и регистрация.** Риск: средний (радио включается). **Владелец.**
тел.:
```sh
systemctl start --no-block omamobile-sitd
journalctl -fu omamobile-sitd
```
Юнит проверяет, что `omamobile-stallion-modem` активен и CP ONLINE (`PORT/.../omamobile-sitd.service.d/10-device-modem.conf:5-11`).
Ожидание (`SIT/lib/bringup.py:2-46`): «waiting for physical USIM ready» → «SIM card state and application type/state: (1, ((2, 5),))» (карта есть, USIM готова); APN из базы (`mobile-broadband-provider-info`) для 25002; тип сети 9 отправлен и прочитан обратно; радио включено (AT+CFUN=1); «Registration: packet registered ... RAT 14» (LTE) или «circuit-switched (home) ...»; интернет-канал CID 1; «IMS off ([network] ims = no)»; юнит active.
Проходит (a): SIM готова. Проходит (b): `omamobile-sit status` показывает домашнюю регистрацию и строку `circuit-switched: home ...` (`SIT/bin/omamobile-sit:86-90`).
Стоп:
- «No ready USIM within 120 s (no SIM card detected)» → SIM не в лотке/не на стеке 0 (см. A6), или eSIM;
- «SIM not usable: PIN» → снять PIN в Android (это загрузка Android → новая копия NV!) или на другом телефоне;
- таймаут регистрации 180 с, отказы регистрации → записать CS/PS состояние и причины (`omamobile-sit status --json`), не перезапускать sitd, перезагрузка для новой попытки;
- CRASH CP (`omamobile-modem-cp state` не ONLINE) → перезагрузка.
Откат: `systemctl stop omamobile-sitd` (CP остаётся включённым; второй старт sitd на том же CP не поддерживается).

Не включать `omamobile-sit data on` в первом тесте: маршрут через rmnet не нужен для звонка.

**C4. Первый исходящий звонок, громкая связь.** Риск: средний. **Владелец** (номер набирает или называет владелец; экстренные и короткие номера sitd не набирает, `SIT/lib/sms_codec.py:46-53`).
тел.:
```sh
omamobile-sit watch &                 # события
omamobile-sit dial 8XXXXXXXXXX        # второй телефон владельца
```
Ожидание: состояние вызова dialing → alerting → active после ответа; в журнале sitd «AoC tegu speakerphone prepared at conservative TAS gain» (громкость −20 дБ, `SIT/lib/voice_audio.py:56-58,271-304`); во время вызова модем уходит LTE → 3G/2G (CSFB), после — обратно. Голос слышен в обе стороны через громкий динамик и нижний микрофон.
`omamobile-sit hangup`.
Проходит: соединение, звук в обе стороны, отбой, маршрут звука восстановлен (журнал), CP ONLINE, без строк UFS.
Стоп: DIAL отклонён или вызов сразу завершён → `omamobile-sit status --json` (причина), не повторять больше двух раз; вызов без звука → отбой, записать сообщение `AudioRefused` из журнала; строка AoC watchdog / AoC offline → прекратить звук до перезагрузки (`PORT/AGENTS.md:188`). Все отправленные запросы — из раскладок `re/sit-cs-layouts.md`; на железе они не проверялись.

**C5. Входящий звонок.** Риск: средний.
Позвонить на телефон с другого → `omamobile-sit watch` показывает ringing-in → `omamobile-sit answer` → разговор → `omamobile-sit hangup`.
Неизвестно: подтверждает ли модем входящий сам и нужен ли режим 2 в HANGUP (`~/.memoriz/projects/linuxonpixel/tasks/calls-cs.md`, «Только телефон покажет»).

**C6. Завершение.** Риск: низкий. **Владелец.**
тел.:
```sh
systemctl stop omamobile-sitd
systemctl stop omamobile-stallion-modem       # CP -> OFFLINE, защёлка снимается (modem-up:93-112)
systemctl stop x-modem-deadman.timer
dmesg | grep -c ufshcd_err_handler            # ожидаемо +1 восстановленный проход (AGENTS.md:202)
```
Модем больше в этой загрузке не запускать. Блокировка сна держится до перезагрузки (`modem-up:44-45`) — нормально.
После следующей загрузки: `nv-check` (шесть SAME) и `modem-preflight`.
Если после зависания или сброса: прежде любой другой перезагрузки прочитать `/sys/fs/pstore/` и `/var/lib/systemd/pstore/` (`MODEM-PLAN.md:230`), затем `nv-check`. Следующая загрузка один раз сама уберёт защёлку как «unclean» и разрешит старт; вторая подряд — держит до человека (`modem-up:146-165`).

### Этап D. Потом

- **D1.** Если C4 удался: сравнить `rat = auto` (что держит модем сам) на отдельной загрузке; затем решить про `omamobile-stallion-modem-boot.service` (не включён; включение — только после того, как зависания из `MODEM-PLAN.md:222-240` поняты).
- **D2.** Если CSFB не идёт: загрузка с `rat = gsm` (только 2G) и, при сбое интернет-канала на GPRS, с явным `apn = internet`.
- **D3.** SMS: приём, отправка через `0x0100`; USSD `omamobile-sit ussd '*100#'`.
- **D4.** Приложения (GNOME Calls / Plasma Dialer): `stage-optional/mm-bridge` — ModemManager.service запускает `omamobile-mmd` вместо демона ModemManager, как у pixelinux (`PXL/devices/stallion/modem/telephony-mm.conf`; `PXL/scripts/setup-pixel-telephony:46`). Пакет `modemmanager` остаётся (его D-Bus-политика и polkit). Тогда `modem-up --phone` запустит и sitd, и мост. Plasma Dialer проверен не был: мост реализует подмножество API MM 1.24 под GNOME Calls и Chatty (`PORT/packages/omamobile-mmd/lib/main.py:5-8`).

---

## 5. Страж хранилища: предлагаемое изменение `usbroot/init` (файл не менялся)

Корень на ПК, значит на UFS нашего ничего нет: список разрешённых для записи пуст, все диски UFS целиком и все разделы — только чтение (как «NFS root» режим стража порта, `PORT/initramfs/init:181-191`). Если когда-нибудь понадобится писать один раздел (например, `boot_b` из Linux), его диск останется записываемым, но узел целого диска удаляется (`PORT/initramfs/init:48-56,192-196`), а остальные разделы — ro. Фоновый цикл держит стража до `switch_root`, потом его заменяет udev-правило `10-linuxonpixel-ufs-ro.rules` и `linuxonpixel-ufs-guard.service` в Arch. Перед `switch_root` финальная проверка: что-то записываемое вне списка — корень не подключается, остаётся telnet initramfs.

Вставить после строки 19 (`for a in $($bb --list) ...`):

```sh
# --- Страж UFS (LinuxOnPixel, modem/RUNBOOK.md раздел 5) ---
# Корень на ПК: на UFS нашего нет. Каждый диск и раздел UFS -> только чтение.
# UFS_RW: PARTNAME, которым можно остаться записываемыми (сейчас пусто). Диск
# с таким разделом остаётся rw, но его узел целого диска удаляется.
UFS_RW=""
mkdir -p /run/ufs-ro
ufs_log() { printf '<4>usbroot: ufs-ro: %s\n' "$*" > /dev/kmsg 2>/dev/null; :; }
ufs_is_ufs() { case "$(readlink -f "$1")" in */13200000.ufs/*) return 0 ;; esac; return 1; }
ufs_pname() { sed -n 's/^PARTNAME=//p' "$1/uevent" 2>/dev/null; }
ufs_allowed() { _p=$(ufs_pname "$1"); [ -n "$_p" ] && case " $UFS_RW " in *" $_p "*) return 0 ;; esac; return 1; }
ufs_rw_disk() { for _q in "$1"/"${1##*/}"*; do [ -d "$_q" ] && ufs_allowed "$_q" && return 0; done; return 1; }
ufs_pass() {
    for s in /sys/block/sd*; do
        [ -r "$s/ro" ] && ufs_is_ufs "$s" || continue
        n=${s##*/}
        if [ ! -e "/run/ufs-ro/$n" ] && [ -b "/dev/$n" ]; then
            if ufs_rw_disk "$s"; then rm -f "/dev/$n"; ufs_log "/dev/$n: whole-disk node removed"
            else blockdev --setro "/dev/$n"; ufs_log "/dev/$n set read-only"; fi
            : > "/run/ufs-ro/$n"
        fi
        for q in "$s"/"$n"*; do
            [ -r "$q/ro" ] || continue
            m=${q##*/}
            [ -e "/run/ufs-ro/$m" ] && continue
            [ -b "/dev/$m" ] || continue
            if ufs_allowed "$q"; then ufs_log "/dev/$m ($(ufs_pname "$q")) left writable (allow-list)"
            else blockdev --setro "/dev/$m"; fi
            : > "/run/ufs-ro/$m"
        done
    done
}
ufs_open() {   # печатает всё записываемое вне списка; пусто = страж держит
    for s in /sys/block/sd* /sys/block/sd*/sd*; do
        [ -r "$s/ro" ] && ufs_is_ufs "$s" || continue
        [ "$(cat "$s/ro")" = 0 ] || continue
        case "$s" in /sys/block/sd*/sd*) ufs_allowed "$s" && continue ;; *) ufs_rw_disk "$s" && continue ;; esac
        echo "${s##*/} $(ufs_pname "$s")"
    done
}
ufs_pass
( while :; do ufs_pass; sleep 1; done ) &
ufs_guard_pid=$!
ufs_log "guard running (pid $ufs_guard_pid), allow-list: ${UFS_RW:-none}"
```

И перед строкой 103 (`say 'switching to the root disk'`):

```sh
# Страж UFS: дождаться UFS (до 20 с), последний проход, проверка; что-то открыто -> не переключаться.
t=0; while [ ! -d /sys/block/sda ] && [ $t -lt 20 ]; do sleep 1; t=$((t+1)); done
ufs_pass
open=$(ufs_open)
if [ -n "$open" ]; then
    say "UFS writable outside the allow-list: $(echo $open); staying in the initramfs"
    while :; do sleep 3600; done
fi
kill "$ufs_guard_pid" 2>/dev/null   # после switch_root busybox исчезнет; дальше — udev-правило Arch
```

Проверка после загрузки: `/usr/lib/linuxonpixel/ufs-guard check` → «all read-only, none mounted»; `dmesg | grep 'usbroot: ufs-ro'`. Проверять изменение сначала в ВМ (`usbroot/init` уже различает `linux,dummy-virt`, строки 21-26, там UFS нет — `ufs_pass` ничего не найдёт и не помешает).

---

## 6. Риски и неизвестное для декабрьской сборки

Сборка на телефоне: CP4A.261205.008.B4 (vendor 16951543), загрузчик `stallion-17.0-16433847`, baseband `g5400i-260818-261007-B-16536938`.

1. **Прошивка модема та же, что у порта.** Порт проверял ноябрьскую CP4A.261105.040.A1 с тем же baseband `g5400i-260818-261007-B-16536938` и тем же загрузчиком 16433847 (`PORT/device/stallion/NOTES.md:82`; `MODEM-PLAN.md:157`). pixelinux — октябрьскую CP3A.261005.005 с более старым `g5400i-260604-260807` (`PXL/devices/stallion/modem/README.md:7`). Значит, риск со стороны прошивки CP небольшой.
2. **Демоны vendor другие.** cbd, rfsd, shared_modem_platform декабря отличаются побайтно от октябрьских (ноябрьских у нас нет). Набор читаемых ими свойств совпадает строка в строку с октябрьским (`strings`: cbd 37, rfsd 8, shared_modem_platform 13 имён).
3. **Что читает свойства конкретной сборки** (всё берётся из `build.prop` декабрьского chroot, так что согласовано само собой):
   - cbd: `ro.vendor.build.version.incremental`, `ro.vendor.cbd.modem_type` (s5100sit), `ro.boot.cdt_hwid`, `persist.vendor.modem.hw_config.*`, `vendor.modem.rf_cfg.chosen.path`, `vendor.cbd.partial_reset_enabled`;
   - rfsd: `persist.vendor.modem.baseband.version` (профиль ставит из TOC `modem_a`; при расхождении rfsd стёр бы NV-копии, `modem.conf:252-271`), `ro.boot.slot_suffix` (`_a` из общего `props.conf`: профиль копирует `modem_a`; в копии `modem_a == modem_b`);
   - shared_modem_platform: `ro.build.expect.baseband` (в декабрьском `build.prop` = `g5400i-260818-261007-B-16536938`, совпадает), `ro.build.id`, `ro.build.version.incremental`, `ro.boot.hardware.revision`, `ro.boot.hardware.sku`, `ro.hardware`, `ro.boot.cdt_hwid`. Последние два — из нашего `props.conf`. `revision` и `sku` у порта не задавались (так и было при успешных прогонах); если smp на них жалуется, их можно взять из `/proc/bootconfig` (`androidboot.hardware.revision`, `androidboot.hardware.sku`).
4. **Прокладка собрана не так, как у порта.** У них — NDK или их тулчейн; у нас clang r596125 + заголовки AOSP bionic android16-release. ABI bionic стабилен, но на телефоне не проверено. Признак беды: `omamobile-vendor-chroot modem check` проходит, а rfsd/cbd падают сразу («CANNOT LINK EXECUTABLE», SIGSEGV до первой строки). Тогда — сборка с NDK (`PORT/tools/fetch-ndk --accept-google-terms`: принять условия Google должен владелец).
5. **Раскладки звонков** (`re/sit-cs-layouts.md`) сняты с октябрьских `libsitril.so`/`vendor.radio.protocol.sit.stream.so`; декабрьские отличаются побайтно, длины функций набора, сброса, ответа и списка вызовов те же (`~/.memoriz/projects/linuxonpixel/instructions.md`). Сами SIT-сообщения обычных вызовов на 10a никто не отправлял.
6. **Состояние радио по SIT на 10a может врать:** pixelinux видел «off» в IND_RADIO_STATE_CHANGED при включённом CFUN и в своём патче читает AT+CFUN? (`PXL/devices/stallion/modem/stallion-telephony-radio.patch:19-20,31-34`). В нашем форке этого патча нет; запуск всё равно включает радио через AT+CFUN (`SIT/lib/at.py:1-15`), так что влияет только на показ статуса.
7. **Нет переназначения слотов в форке.** Работает только SIM в лотке (логический слот 0 по умолчанию). eSIM — нет.
8. **NBD-корень.** Если USB или сервер NBD на ПК прервётся, телефон «зависнет» на вводе-выводе. Модемные шаги USB не трогают, но `tools/nbd-serve` на ПК не трогать во время теста.
9. **Автообновление Android не выключено** (по записи основного сеанса) — может переписать слот B; к модему отношения не имеет, но тратит попытки и меняет NV (новая копия).

---

## 7. Зависимости на телефоне (pacman)

Нужны (большинство уже есть в базе Arch Linux ARM): `bash coreutils util-linux kmod systemd sed grep gawk findutils iproute2 iputils python python-gobject glib2 dbus polkit alsa-lib alsa-utils mobile-broadband-provider-info`. По желанию: `lpac` (eSIM), `networkmanager` уже есть (`/usr/lib/NetworkManager/conf.d/90-omamobile-rmnet.conf` из `SIT` делает rmnet* неуправляемыми). `f2fs-tools` не нужны (монтирует модуль ядра). `modemmanager` оставить установленным, если используется D4; демон ModemManager не должен владеть именем `org.freedesktop.ModemManager1`, когда запускается мост.

---

## 8. Что лежит в `modem/`

- `RUNBOOK.md` — этот файл.
- `build-stage` — пересборка `stage/` и `stage-optional/` (только ПК).
- `stage/` — дерево от `/`: 3125 файлов, 129 МБ (из них chroot `modem` 32 МБ, `modem-svc` 96 МБ; остальное < 1 МБ).
- `stage-optional/` — `aoc-blacklist/`, `mm-bridge/`, `mmd-without-modemmanager/` (два файла mmd, которые на системе с modemmanager совпадают по пути с его файлами).
- `stage-manifest.tsv` — каждый файл: дерево, путь, размер, sha256, источник.
- `files/` — наши исходники (конфиги, скрипты, генератор списка).
- `logs/` — журналы извлечения, сборки, установки.
- `work/` — заголовки AOSP bionic, собранные shim/заглушки, копии пакетов.
