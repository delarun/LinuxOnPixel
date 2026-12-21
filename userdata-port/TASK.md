# Задание: перенести в наше ядро драйверы для доступа к зашифрованной userdata Android (Pixel 10a)

Работай только в папке `/home/delarun/Projects/LinuxOnPixel/userdata-port/` (сюда можно писать). Всё остальное только читать.
К телефону не подключаться: никаких adb, fastboot, ssh, последовательного порта. Без sudo. Ничего никуда не выгружать и не публиковать.
Папку `/home/delarun/Projects/LinuxOnPixel/private/` не читать вообще (там личные данные телефона).

## Контекст

Телефон Google Pixel 10a (stallion, SoC zumapro / Tensor G4, UFS, Titan M2). В слоте A стоковый Android 17 (сборка CP4A.261205.008.B4), в слоте B наш Linux на ядре mainline 7.3-rc6 с патчами проекта omamobile:

- исходники ядра: `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources` (не менять);
- конфигурация и результат сборки: `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/out-stallion` (`.config`);
- дерево устройства: `arch/arm64/boot/dts/exynos/google/zumapro.dtsi`, `zumapro-stallion.dts`.

Владелец хочет двойную загрузку и в перспективе доступ Linux к разделу данных Android. Раздел зашифрован так (стоковый fstab): `fileencryption=:aes-256-hctr2:inlinecrypt_optimized+wrappedkey_v0`, `metadata_encryption=:wrappedkey_v0`, `keydirectory=/metadata/vold/metadata_encryption`. То есть dm-default-key на весь раздел, под ним FBE v2, все ключи аппаратно обёрнуты: их разворачивает KDN внутри сопроцессора GSA по команде Trusty KeyMint; шифрование на лету делает контроллер UFS (Exynos FMP).

Все материалы для чтения скопированы и в твою папку, в `ref/`: отчёт `ref/REPORT.md`, исходники Google, ACK, OrangeFox, vold и keymint в `ref/src/`, нужные части нашего ядра в `ref/kernel-sources/`, конфигурация `ref/kernel.config`, стоковое дерево устройства `ref/stock-0.dts`.

Телефон сейчас подключён к этому ПК кабелем. Команды `adb`, `fastboot`, `ssh`, `scp`, запись в `/dev/*` и любые сетевые отправки тебе запрещены без исключений, даже для проверки.

Уже сделан разбор: прочитай целиком `/home/delarun/Projects/LinuxOnPixel/dualboot/REPORT.md` (разделы A и B). Там же собраны исходники:

- `/home/delarun/Projects/LinuxOnPixel/dualboot/src/google-modules-soc-gs` — открытые (GPL) модули Google для Tensor: GSA, KDN, FMP, gsc;
- `/home/delarun/Projects/LinuxOnPixel/dualboot/src/ack-android16-6.12` — Android Common Kernel, там dm-default-key и поддержка обёрнутых ключей в blk-crypto;
- `/home/delarun/Projects/LinuxOnPixel/dualboot/src/twrp_device_google_pixels`, `vold`, `keymint` — как этим пользуется userspace.

По отчёту нашему ядру не хватает четырёх вещей:

1. команд KDN в драйвере GSA (наш `gsa.c` умеет только то, что нужно звуковому процессору AoC);
2. режима аппаратно обёрнутых ключей в `ufs-exynos` (сейчас FMP работает только с сырыми ключами) с привязкой к blk-crypto;
3. устройства `/dev/gsc0` (канал к Titan M2 через почтовый ящик GSA);
4. цели device-mapper `dm-default-key`, причём с пропуском запросов, которые уже зашифрованы FBE (без этого запись портит файлы Android).

Плюс опции конфигурации: `FS_ENCRYPTION`, `UNICODE` (casefold), сжатие F2FS, HCTR2.

## Что сделать

Перенеси эти четыре части на наше ядро 7.3. Результат складывай в `userdata-port/`:

- `patches/` — серия патчей в формате `git format-patch` против дерева `build/cache/ubuntu-mobile/kernel/sources` (само дерево не трогай: если нужна рабочая копия, скопируй только нужные файлы в `userdata-port/work/`). Один патч на одну часть, в стиле ядра: префикс подсистемы, объяснение зачем, откуда взят код (файл и коммит/путь в исходниках Google). Не добавляй строку `Signed-off-by`.
- Там, где возможно, оформи часть как отдельный модуль вне дерева в `modules/<имя>/` с `Kbuild`, чтобы его можно было собрать командой `make -C <out-stallion> M=<папка> ARCH=arm64 LLVM=1 modules` без пересборки всего ядра. Что обязательно требует правки встроенного кода (blk-crypto, ufs-exynos, если он встроен), оставь патчем и напиши об этом.
- `dts/` — оверлей дерева устройства с нужными узлами (если нужны), с проверкой по стоковому дереву: декомпилированные стоковые DTS лежат в `/home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts`.
- `config.fragment` — нужные опции конфигурации.
- `PORT.md` на русском: что перенесено, из каких файлов, что изменено при переносе и почему (разница API между ядром Google 6.x и нашим 7.3), что не удалось и почему, как собрать, порядок загрузки модулей, и план проверки на телефоне по шагам от безопасных (только чтение) к рискованным, с условиями остановки.

## Правила безопасности, которые должны быть в коде и в PORT.md

- Никакого кода, который сам пишет в раздел данных Android: первый рабочий режим только чтение.
- Никогда не сохранять обновлённый ключ (key upgrade): из отчёта, раздел B.3, это лишает Android всей userdata. Если KeyMint просит обновление ключа, отказывать.
- Не трогать защищённое хранилище Trusty (RPMB, TD) и счётчики попыток Weaver.
- Не читать и не писать регистры PMU и блоков, про которые неизвестно, что они запитаны и тактируются (чтение незапитанного блока на этом SoC останавливает систему).

## Как проверять без телефона

Собирать можно в контейнере Docker (sudo не нужен):

```
cd /home/delarun/Projects/LinuxOnPixel
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:$PWD" -w "$PWD" -e HOME="$PWD/build/home" linuxonpixel-kbuild bash -c '
  k=build/cache/ubuntu-mobile/kernel
  export PATH="$PWD/$k/toolchain/clang-r596125/bin:$PATH"
  make -C $k/out-stallion M=$PWD/userdata-port/modules/ИМЯ ARCH=arm64 LLVM=1 modules'
```

Каждый модуль должен собираться без предупреждений. Патчи проверь `git -C build/cache/ubuntu-mobile/kernel/sources apply --check` (только проверка, без применения). Если команду запустить не можешь, так и напиши в PORT.md, не выдавай непроверенное за проверенное.

## Формат ответа

Коротко, по-русски, списком: что готово (файлы), что собрано и чем проверено, что не сделано и почему, три главных риска. Подробности в `PORT.md`.
