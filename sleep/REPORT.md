# Сон и таймер MCT на Pixel 10a: разбор и подготовка (21.12.2026)

Работа без телефона: ни ssh, ни adb, ни fastboot. `build/cache`, `upstream`, `cpuidle`, `modem`, `audio`, `usbroot` только читались, `private/` не открывался. Пути ниже: `K/` = `build/cache/ubuntu-mobile/kernel/sources` (рабочая копия с патчами panel id3 и `0002-…exynos_mct-no-sched_clock`), `O/` = `…/kernel/out-stallion`, `PORT/` = `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a`, `OM/` = `upstream/omamobile` (19.12, stallion в нём нет), `ST/` = `cpuidle/out/stock/stock-0.dts`, `GS/` = драйверы Google `kernel/google-modules/soc/gs`, ветка `android-gs-caimito-6.1-android16`, `drivers/clocksource/` (скачаны только для чтения в scratch, в проект не клались).

## 0. Коротко

- **Почему «full» не загрузился.** Мы описали не тот таймер. Сток zumapro вообще не работает с классическим MCT по адресу `0x10050000`. В первой стадии он грузит `exynos_mct_v3.ko` для `mct-v3@100D0000`, а `exynos_mct.ko` там нет. У MCT v3 другая раскладка регистров. Наш драйвер при первом же обращении к блоку, в `timer_probe()`, ещё до консоли и ramoops, либо паникует («MCT hangs»), либо зависает на шине. Есть и третий вариант: блок отвечает константой, проверка проходит, а прерывание broadcast не приходит никогда, и ядра засыпают в C2 навсегда. Подробно в разделе 1.
- **Полный cpuidle с таймером для broadcast достижим, но через MCT v3.** Я написал драйвер, который берёт один компаратор v3 (№ 8, SPI 766, сток его не трогает) как устройство broadcast. Он собирается и как модуль: его можно проверить на работающем телефоне без перепрошивки. Перед ним идёт модуль-зонд, только читающий регистры. Порядок шагов в разделе 2.
- **Нормальный сон.** Всё ядерное, что порт сделал для сна на zumapro, в нашем дереве есть. Не хватает пользовательской части: хука cpuidle (обязателен, у нас уже стоит C2), отключения сторожевых таймеров служб, хуков NFC и Wi-Fi, своей блокировки сна при корне на NBD. Ещё нужны снятие маски и проверка настроек Plasma. Всё это разложено в `sleep/stage/`. Порядок тестов с остановками в разделе 5.
- **Чего сон не даст.** На 9a s2idle без кабеля потребляет около 300 мА. 10a в бодрствовании с погашенным экраном и без cpuidle потребляет 236 мА. Значит, s2idle на этом ядре даёт надёжный «сон» для пользователя и убирает пробуждения, но заметно ток не снижает. Сильные рычаги другие: MIF во сне (на 9a минус 57 мА), `pd_ignore_unused`/`clk_ignore_unused`, C2/CPD/SICD внутри сна (на 9a это и было тихое непробуждение). Раздел 4.

## 1. Часть A: почему вариант с MCT остановил ядро

### 1.1 Что делает наш драйвер с этим узлом (по коду, `K/drivers/clocksource/exynos_mct.c`)

1. `TIMER_OF_DECLARE(exynos4210, "samsung,exynos4210-mct", mct_init_spi)` (`:708`). Его вызывает `timer_probe()` из `time_init()` (`K/arch/arm64/kernel/time.c:60`). В `start_kernel` это `:1103`. Прерывания в этот момент выключены (`local_irq_enable` на `:1118`), консоль поднимается только на `:1127`, ramoops ещё позже, на `postcore_initcall` (`K/fs/pstore/ram.c:988`). Значит, всё, что случится здесь, не попадёт ни на экран, ни в pstore. `earlycon` бесполезен: UART телефона наружу не выведен.
2. `mct_init_dt()` (`:650`). `samsung,local-timers` нет, поэтому `local_idx[i] = i` (`:668-674`). `samsung,frc-shared` тоже нет.
3. `exynos4_timer_resources()` (`:518-537`): `of_iomap`, частота `fin_pll` = `oscclk` 24,576 МГц, `clk_prepare_enable(oscclk)`. Это фиксированная частота, в регистры ничего не пишется. Вентиля шины MCT в узле нет, и никто его не включает.
4. `exynos4_timer_interrupts(.., MCT_INT_SPI, ..)` (`:546-648`). «4210» означает режим SPI: индекс 0 — глобальный компаратор G0 (SPI 754), индексы 4..11 — локальные таймеры cpu0..7 (SPI 758..765). У «4412» локальный таймер один, PPI на все ядра. Восемь `request_irq` с `IRQ_NOAUTOEN` (`:598-602`), затем `cpuhp_setup_state(CPUHP_AP_EXYNOS4_MCT_TIMER_STARTING)` (`:624-627`). Он **сразу** вызывает `exynos4_mct_starting_cpu()` на загрузочном ядре.
5. **Первое обращение к блоку.** `exynos4_mct_write(TICK_BASE_CNT, L0 + TCNTB)`, то есть запись по `+0x300` (`:484`), затем опрос `+0x340` (L_WSTAT) на бит 0 (`:100-111, 146-153`). Предел опроса `loops_per_jiffy / 1000 * HZ`. В `time_init` `loops_per_jiffy` ещё начальное, `1<<12` (`K/init/main.c:235`): `lpj_fine` ставится только после `timer_probe` (`time.c:69`), калибровка идёт на `main.c:1156`. Выходит 4·250 = **1000 чтений, примерно 0,1-0,5 мс** вместо задуманной 1 мс, и затем `panic("MCT hangs after writing 1 (offset:0x300)")`. `CONFIG_PANIC_TIMEOUT=0`, а сторожевые таймеры кластеров ABL на 10a оставляет выключенными (`PORT/device/stallion/NOTES.md:73`). Телефон стоит, пока не держать кнопки.
6. Если опрос прошёл: `irq_force_affinity` + `enable_irq` локального SPI, регистрация `mct_tick0` с rating 350 (`:58-61, 482-497`). Этот rating ниже arch timer (450, `K/drivers/clocksource/arm_arch_timer.c:682`), поэтому тик остаётся на arch timer. Затем `exynos4_mct_frc_start()`: чтение `G_TCON +0x240`, запись START, опрос `G_WSTAT +0x24C` бит 16 (`:157-164`). `mct-frc` rating 350 ниже `arch_sys_counter` 400 (`:149`). sched_clock на arm64 у нас уже не регистрируется (патч 0002, в `vmlinux` нет `exynos4_read_sched_clock`). Последним идёт `mct-comp`, rating 250, cpumask cpu0, SPI 754 (`:330-365`). Он становится broadcast вместо `bc_hrtimer`.
7. Вторичные ядра при подъёме проходят то же `starting_cpu` со своими L-таймерами (`+0x400..+0xa00`).

### 1.2 Что на самом деле у стока zumapro

- `factory/img-dec/vendor_kernel_boot.img`, первая стадия: в `lib/modules/modules.load` строка 133 — `exynos_mct_v3.ko`, строка 17 — `clk_exynos_gs.ko`. **`exynos_mct.ko` в первой стадии нет.** Распаковка делалась в scratch. vendor_dlkm (внутри super) не смотрел.
- В стоковом DT есть оба узла (`ST:13553-13593`):
  - `mct@10050000`, `samsung,exynos4210-mct`: часы — фиксированный генератор дважды, прерывания через `mct-map`, индексы 0..11 → SPI 754..765;
  - `mct-v3@100D0000`, `samsung,exynos-mct-v3`: настоящие часы `<clock 0x1>` и вентиль `<clock 0x4e4>`, `div = <1>`, `use-clockevent-only`, `mct-v3-map` с индексами 0..8 → **SPI 758..766**.
- Восемь прерываний `exynos-mct` GICv3 790-797, которые видны на Android, — это SPI 758-765. Их одинаково называют оба драйвера Google (`GS/exynos_mct.c` и `GS/exynos_mct_v3.c` оба делают `request_irq(..., "exynos-mct", ...)`), и номера SPI у обоих одни и те же. Поэтому вывод «это локальные таймеры `mct@10050000`» был неоднозначен. Работающий v1 Google ещё и запросил бы глобальный `mct_comp_irq` на SPI 754 (hwirq 786), а его, судя по наблюдению, нет. С учётом списка модулей это компараторы 0..7 блока **v3**.
- Раскладка v3 (`GS/exynos_mct_v3.h`): `0x000` MCT_CFG (бит 8 DIV_REQ, [7:0] div-1), `0x004` INCR_RTCCLK, `0x100` FRC_ENABLE, `0x110/0x114` CNT_L/U, `0x124` COMPENSATE, `0x128` VER. Двенадцать одинаковых компараторов по `0x200 + 0x100·i`: PERIOD `+0xC`, MODE `+0x8`, ENABLE `+0x10`, INT_ENB `+0x14`, INT_CSTAT `+0x18`. **Регистров WSTAT нет.** Запись ENABLE подтверждается чтением того же значения обратно. Счётчик продолжает считать от RTC 32 кГц через INCR/COMPENSATE, когда осциллятор стоит.

| | mainline v1 (наш) | Google v1 (`GS/exynos_mct.c`) | Google v3 (`GS/exynos_mct_v3.c`) |
|---|---|---|---|
| Блок | 0x10050000 | 0x10050000 (на zumapro не грузится) | **0x100D0000** |
| Когда стартует | `timer_probe`, irq off, lpj=4096 | модуль, после калибровки (опрос ≈24500 чтений) | модуль, после `clk_exynos_gs` |
| Подтверждение записи | WSTAT, иначе `panic` | то же | чтение ENABLE обратно, иначе `panic` |
| Глобальный компаратор | `mct-comp`, broadcast | `mct-comp` | нет: только 8 per-CPU |
| Локальные таймеры | rating 350 на arm64 | rating **500**: берут тик у arch timer | rating 350 на arm64 |
| sched_clock | 32 бит (у нас выключен патчем 0002) | нет | нет |
| Часы | что в DT | что в DT | `clk_prepare_enable` настоящего вентиля |

### 1.3 Сравнение с gs201 (Pixel 7)

- Сток gs201 действительно работает с v1 на `0x10050000`: на нём считают прерывания `exynos-mct`, SPI 785-796 (`OM/device/cheetah/POWER-PLAN.md:70-72`).
- В нашем дереве у gs201 `CMU_MISC` регистрируется рано через `CLK_OF_DECLARE`, «as MCT depends on it» (`K/drivers/clk/samsung/clk-gs201.c:2214-2215`). Есть и вентиль `CLK_GOUT_MISC_MCT_PCLK` (`:2056-2058`), а узел MCT ссылается на него (`K/arch/arm64/boot/dts/exynos/google/gs201.dtsi:1825-1842`). Совместимость `google,gs201-mct` в драйвере ничего не меняет: драйвер знает только `4210`/`4412` (`exynos_mct.c:708-709`).
- У zumapro в нашем дереве `CMU_MISC` — платформенный драйвер на `core_initcall`, то есть после `time_init`. Он содержит только два вентиля watchdog, и те read-only (`K/drivers/clk/samsung/clk-zumapro.c:847-940`). Узел `cmu_misc` выключен (`zumapro.dtsi:624-631`). Вентиля MCT нет ни для v1, ни для v3.
- `clk_ignore_unused` здесь ни при чём. Он действует на `late_initcall`, через секунды после `time_init`, и только на смоделированные часы. Состояние вентилей MCT такое, каким его оставил загрузчик.
- GIC zumapro трёхъячеечный (`zumapro.dtsi:657-665`), так что запись `interrupts` в оверлее разбиралась правильно. Ошибки формата узла нет.

### 1.4 Причины по убыванию вероятности

1. **Мы обратились к блоку, с которым сток не работает** (основная). Дальше один из трёх исходов, все до консоли:
   - a) слот `0x10050000` не затактирован, выключен или не декодируется. Тогда первое чтение `+0x340` вешает ядро на шине или даёт SError → тишина;
   - b) блок отвечает нулями. Тогда 1000 опросов, `panic("MCT hangs …")`, при `PANIC_TIMEOUT=0` телефон стоит;
   - c) блок отвечает `0xffffffff`. Все биты WSTAT «готовы», инициализация проходит, но `mct-comp` никогда не срабатывает. Как только cpuidle регистрирует C2 (`local-timer-stop`, broadcast `mct-comp`), ядра засыпают и не просыпаются. Это раньше 0,5 с, то есть раньше USB.

   Все три варианта дают ровно то, что видели: USB не появился, лога нет, нужны были кнопки, каждая загрузка тратила попытку слота B.
2. **Даже живой v1 у нас инициализировался бы с укороченным в 25 раз таймаутом** (1000 чтений при lpj=4096) против модуля Google. На gs201 это работает, но для блока на медленном домене это граница. Как самостоятельную причину считаю маловероятной.
3. **Не MCT** (маловероятно). Образ ядра тот же, что сейчас работает с c1 (sha `ea045d8e…`, в `build/usbroot/inspection.log` и `O/arch/arm64/boot/Image`). DTB «full» проверен `cpuidle/verify.py`. c1 из того же конвейера грузится.

Различить 1a/1b/1c можно только зондом (шаг A5 ниже). Для исправления это не нужно: v1 трогать больше незачем.

## 2. Часть A: эксперимент и исправление

### 2.1 Файлы (всё собрано и проверено, `sleep/build.sh`)

- `sleep/mctprobe/mctprobe.c` + `Kbuild` → `mctprobe.ko`. Только чтение, ни одной записи. Регистры читает kthread на заданном ядре (по умолчанию cpu3). Перед каждым чтением печатает в лог адрес, ждёт с таймаутом. При зависании пишет `NO ANSWER … stuck reading <адрес>` и остаётся загруженным, чтобы не выгрузить код из-под зависшего ядра. Пресеты `which=v3` (VER, CFG, FRC, CNT, компараторы 0..8) и `which=v1`; свой список через `base=`/`offs=`; `rate_off` дважды читает счётчик и считает частоту.
- `sleep/mct-v3/zumapro-mct-v3.c` + `Kbuild` → `zumapro-mct-v3.ko`. Один компаратор v3 (по умолчанию 8 → SPI 766) как `clock_event_device` `mct-v3-bc`: rating 250, ONESHOT|PERIODIC, без C3STOP и без PERCPU. Ядро само ставит его broadcast вместо `bc_hrtimer` (rating 0, `K/kernel/time/tick-broadcast.c:88-100, 166-204`). Ни clocksource, ни sched_clock, ни per-CPU таймеров. Последовательность регистров как у `GS/exynos_mct_v3.c`, но вместо `panic` таймауты с `pr_warn`. Счётчик запускается так же, как у стока, только если он ещё не идёт с div 1. Перед регистрацией selftest: однократное событие через 1 мс должно дать ровно одно прерывание. При включённых прерываниях его считает ISR, во встроенном варианте (прерывания выключены) проверяется защёлка CSTAT. Если компаратор уже кем-то включён, драйвер отказывается (`-EBUSY`, обход параметром `force=1`). Параметры модуля: `comp`, `spi`, `base`, `rate`, `selftest_only=1`. После установки broadcast ядро держит ссылку на модуль: выгрузить нельзя, только перезагрузка.
- `sleep/0003-clocksource-add-zumapro-mct-v3-broadcast.patch` — тот же файл встроенным драйвером (`TIMER_OF_DECLARE "google,zumapro-mct-v3-bc"`) + Kconfig `CLKSRC_ZUMAPRO_MCT_V3` + Makefile. `patch --dry-run -p1` на `K/` проходит. Встроенный путь компилируется `W=1` без предупреждений (проверка через `#undef MODULE`).
- `sleep/mct-v3-node.dtso` — узел `timer@100d0000`, `reg 0x1000`: сток трогает регистры до `+0x918`, хотя в его DT размер 0x800. Ещё в узле SPI 766, `clocks = <&oscclk>`, `google,comparator = <8>`. На сегодняшнем ядре узел ни с чем не совпадает, то есть инертен.
- `sleep/out/stallion-c1-mctv3.dtb` = база + `cpuidle-c1.dtbo` + `mct-v3-node.dtbo`; `sleep/out/vendor_kernel_boot-c1-mctv3.img` (sha256 `8bfb82ea…5d`). `build.sh` сначала собирает только c1 и сравнивает с `cpuidle/out/stallion-cpuidle-c1.dtb` и с прошитым `build/cpuidle-full/vendor_kernel_boot-c1.img`: совпадение байт в байт. Значит, новый образ отличается только узлом MCT v3.
- sha256: `mctprobe.ko` `520c7fe3…`, `zumapro-mct-v3.ko` `0138a27b…`. vermagic `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89 SMP preempt mod_unload aarch64`; подписи модулей ядро не требует.

### 2.2 Рекомендуемый порядок (на работающем c1, без прошивки)

Перед всем: журнал ядра льётся на ПК (`ssh phone dmesg -w | tee …`), владелец рядом, сон замаскирован, модуль копируется в `/run`. Каждый шаг — отдельный `insmod`, после него `rmmod` (кроме A4).

| Шаг | Команда на телефоне | Ожидание / Pass | Stop | Риск |
|---|---|---|---|---|
| A1 | `insmod /run/mctprobe.ko which=v3 offs=0x128 rate_off=-2` | одна строка `+0x128 = …` (VER) и `done` | `NO ANSWER` или SError: блок v3 не затактирован загрузчиком → дальше не идти, телефон кнопками, затем pstore | средний: зависшее чтение = принудительный перезапуск = попытка слота B |
| A2 | `rmmod mctprobe; insmod /run/mctprobe.ko which=v3` | все регистры прочитаны; `CNT` считает, около 24,576 МГц; COMP 8 `ENABLE=0, INT_ENB=0` | то же; COMP 8 занят → в A3 другой компаратор (по стоку 0..7 per-CPU, их на нашем ядре никто не держит) | низкий после A1 |
| A3 | `insmod /run/zumapro-mct-v3.ko selftest_only=1` | `selftest comp8: … 1 interrupt(s): ok`, затем insmod вернёт `-EAGAIN`, так и задумано | 0 или больше 1 прерывания, `not acknowledged` | низкий |
| A4 | `c2ctl off`; `insmod /run/zumapro-mct-v3.ko`; `cat /sys/devices/system/clockevents/broadcast/current_device`; `c2ctl on`; `c2ctl watch 60` | broadcast `mct-v3-bc`; `/proc/interrupts` строка `mct-v3-bc` растёт; у **всех восьми** ядер c2 больше половины минуты; `dmesg` без `not acknowledged` | RCU stall, `CPU n stuck`, рывки USB/звука → `c2ctl off`, перезагрузка (модуль не выгружается) | средний |
| A5 (по желанию) | `insmod /run/mctprobe.ko which=v1 offs=0x100 rate_off=-2`, затем полный `which=v1` | объясняет 1a/1b/1c: `NO ANSWER`/SError = 1a, нули = 1b, `0xffffffff` = 1c | — | **высокий**: при 1a телефон зависнет (кнопки, попытка слота). Нужен только для отчёта, на исправление не влияет |

Если A4 держится сутки: собрать ядро с `0003` (`CONFIG_CLKSRC_ZUMAPRO_MCT_V3=y`), прошить `boot_b` + `vendor_kernel_boot_b` = `sleep/out/vendor_kernel_boot-c1-mctv3.img`. Откат: `build/cpuidle-full/vendor_kernel_boot-c1.img` + текущий `boot.img`. Встроенный вариант при сбое selftest просто не регистрируется, и broadcast остаётся `bc_hrtimer`. При зависании на шине он, как и v1, умрёт до консоли. Поэтому только после A1-A4.

Риски v3: регистры не проверены на нашем железе. Компаратор 8 у стока не используется, но не исключено, что его держит прошивка: A2 это покажет. После перезагрузки из Linux счётчик может стоять, тогда модуль запускает его так же, как сток. Как вентиль `0x4e4` ведёт себя в нашем состоянии, неизвестно: это и проверяет A1.

Что даст: ядро, которое сейчас держит `bc_hrtimer`, тоже сможет уходить в C2. Это одно ядро из восьми, выигрыш в токе небольшой: на 8 Pro весь C2 дал −29 мА. Внутри s2idle C2 всё равно выключается хуком (раздел 3). MCT нужен для бодрствования, сна он не решает.

### 2.3 Командная строка (если понадобится)

Строка лежит в **vendor_boot**: `VENDOR_CMDLINE` в `build/cache/ubuntu-mobile/kernel/compact-stallion/CP3A.261005.005/latest/device.conf:26`. Образ собирается как в `PORT/packages/omamobile-boot-update/lib/omamobile-boot-images:214,224-225`: `mkbootimg.py --header_version 4 --pagesize 0x800 --vendor_cmdline "<строка>" --ramdisk_type 1 --ramdisk_name '' --vendor_ramdisk_fragment <пустой newc cpio> --vendor_boot vendor_boot.img` и шьётся в `vendor_boot_b`. usbroot-сборка сверяет vendor_boot с эталоном (`build/usbroot/inspection.log`, раздел vendor_boot), так что это отдельное решение. Для MCT пользы нет: паника была до ramoops, UART не выведен. Для сна всё нужное ставится в рантайме: `sysctl kernel.panic=10`, `kernel.sysrq=1`, `console_suspend`. Образ я не собирал.

## 3. Часть B: что нужно для нормального сна

### 3.1 Ядро: исправления порта для zumapro в нашем дереве

| Что | PR порта | У нас |
|---|---|---|
| Только s2idle: `mem_sleep` offers `deep`, его нельзя | правило AGENTS | `sleep.conf.d` (`SuspendState=freeze`, `MemorySleepMode=s2idle`) — в `modem/stage` |
| UFS `spm_lvl` 5 | (gs101 #188; zumapro — в драйвере) | есть: `K/drivers/ufs/host/ufs-exynos.c:270`, zumapro через `:277-286` |
| UFS: пины заново при resume (мёртвое хранилище) | #224 | есть: `ufs-exynos.c:1905-1913` |
| HSI0 USI2/USI3 вентили критичны (тихое зависание CPU7) | #247 | есть: `clk-zumapro.c:677-688` (`CLK_IS_CRITICAL`) |
| GPIO PERIC0 критичен | #172 | есть: `clk-zumapro.c:791-792` |
| Прерывание PMIC → RTC-будильник | #236 | есть: `zumapro-stallion.dts:756-759` (`GIC_SPI 74`, `wakeup-source`) |
| RTC S2MPG14 | #245 | есть: `K/drivers/rtc/rtc-s5m.c:263-266, 359-365` |
| Кнопка Power как источник пробуждения | — | есть: `zumapro-stallion.dts:105-109`; при пробуждении gpio_keys сам вставляет нажатие (`K/drivers/input/keyboard/gpio_keys.c:424-428`) |
| Ранний отказ сна при поднятом канале модема + страж для zumapro | #232, #258 | есть: `K/drivers/pci/controller/dwc/pcie-gs201-cp.c:2250-2262, 2405, 2520-2525` (`sleep_guard = true` для zumapro) |
| C2 разрешён в PMU (INFORM0) | #62 | есть: `K/drivers/soc/samsung/gs101-pmu.c:339, 369` |
| Маски пробуждения PMU, CPU_INFORM/`pmu_cpuhp` для zuma | открыт | **нет** → C2 внутри s2idle запрещён хуком |
| SoC SYS_SLEEP/SICD, MIF во сне | нет | **нет** |

Конфиг: `CONFIG_SUSPEND=y`, `PM_SLEEP=y`, `PM_DEBUG=y`, `RTC_DRV_S5M=y`, `KEYBOARD_GPIO=y`, `PSTORE_RAM=y`, `PANIC_TIMEOUT=0` (`O/.config`).

### 3.2 Пространство пользователя: что поставить (`sleep/stage/`, `sleep/stage-manifest.tsv`)

Копии из `PORT/packages/omamobile-device-stallion` (0.1.15) с режимами, как их ставит `install`. Тест порта `test/sleep-hooks` на этих файлах проходит (запуск в копии пакета в scratch).

| Путь | Зачем | Обязательно |
|---|---|---|
| `/usr/lib/systemd/system-sleep/omamobile-stallion-cpuidle` | выключает state1 (c2) на всех CPU на время сна и включает обратно. У нас C2 уже стоит (c1), без хука сон = C2 в s2idle = тихое непробуждение 9a | **да** |
| `/usr/lib/systemd/system/service.d/10-omamobile-stallion-sleep-watchdog.conf` | `WatchdogSec=0` для всех служб. С хуком ядра во сне в WFI, CLOCK_MONOTONIC идёт, и после сна дольше 3 мин systemd убил бы journald/logind/udevd (#765). Действует только с загрузки | **да** |
| `/usr/lib/systemd/system-sleep/omamobile-stallion-nfc` | останавливает опрос neard на время сна (на 9a опрос в s2idle давал сброс). Без neard ничего не делает | да, если ставится neard |
| `/usr/lib/systemd/system-sleep/omamobile-stallion-wifi` | выгружает brcmfmac на время сна и возвращает. **Делает `systemctl stop/start iwd`**: если iwd установлен, а NetworkManager работает через wpa_supplicant, ставить вместо него `sleep/proposed/omamobile-stallion-wifi.networkmanager` (iwd трогается, только если работал; diff рядом). Тест порта на варианте падает только из-за лишнего вызова `is-active` в точном сравнении журнала | да, если есть Wi-Fi |
| `/etc/UPower/UPower.conf.d/50-omamobile-critical.conf` | на 3 % выключение, а не сон, который разрядит батарею в ноль | желательно |
| `/usr/lib/systemd/system/linuxonpixel-nbd-nosleep.service` (**наш**) | блокирует сон, если `/` на `/dev/nbd*` (запасной путь `usbroot/init:146-166`): сон рвёт USB, корень пропадает. При корне на `/dev/mapper/linuxroot` пропускается (`ExecCondition`) | да; включить `systemctl enable` |

Пересечения: `sleep/stage` не повторяет ни одного пути из `modem/stage-manifest.tsv` и `audio/stage-manifest.tsv` (проверено скриптом). В `modem/stage` уже лежат и нужны сну: `sleep.conf.d/10-omamobile.conf`, `system.conf.d/10-omamobile-reboot-watchdog.conf`, `system-sleep/omamobile-modem-sit` (безвреден без sitd), `omamobile-modem-sleep-policy` и `omamobile-modem-inhibit.service`. Они записаны в манифест строками `ref`. Если `modem/stage` на телефон ещё не ставили, `sleep.conf.d` нужно поставить оттуда.

Не берём: `omamobile-fprintd-resume` (отпечатка у нас нет), Omarchy/`omamobile-sleepd` (у нас Plasma), `NetworkManager/conf.d/zz-omamobile-wifi-powersave.conf` (ко сну не относится).

`sleep/tools/sleep-series-plasma.sh` — серия сна порта (`PORT/device/stallion/bringup/sleep-series.sh`) для Plasma:
- экран через `kscreen-doctor --dpms`;
- узел UFS ищется по маске;
- добавлены отказы «корень на NBD» и «C2 есть, а хука нет»;
- «модем поднят» считается и по `cpif`/`pcie_gs201_cp`/`shm_ipc`, и по блокировке `omamobile-modem`.

Остальное, все остановки в том числе, как у порта. `bash -n` проходит; на телефоне не запускалась.

### 3.3 Как засыпает Plasma Mobile и что настроить

- Сон запрашивает PowerDevil через logind (`Suspend`), и тогда хуки `system-sleep` выполняются. Три пути: простой без ввода (`AutoSuspendAction`/`AutoSuspendIdleTimeoutSec` в группах `[Battery]`/`[AC]` → `[SuspendAndShutdown]` в `~/.config/powerdevilrc`, в интерфейсе это «Настройки → Питание»), действие кнопки питания (`PowerButtonAction`) и пункт «Сон» в меню.
- Пока `sleep.target` замаскирован, logind отвечает `CanSuspend=na`, и PowerDevil не пытается. Сейчас кнопка только гасит экран. **После снятия маски PowerDevil начнёт усыплять по своим умолчаниям**, какими бы они ни были у этой версии Plasma Mobile. До снятия маски прочитать: `kreadconfig6 --file powerdevilrc --group Battery --group SuspendAndShutdown --key AutoSuspendAction` (и `…IdleTimeoutSec`, `PowerButtonAction`; то же для `AC`). Значения я не проверял.
- Кнопку питания в сеансе забирает PowerDevil (блокировка `handle-power-key`), и `HandlePowerKey` logind в этот момент не действует. Вне сеанса (SDDM перезапускает сеанс, `Relogin=true`) logind по умолчанию на нажатие **выключает телефон**. По желанию: `/etc/systemd/logind.conf.d/…` с `HandlePowerKey=ignore`. В stage не клал: это решение владельца.
- Пробуждение кнопкой: gpio_keys вставляет нажатие Power, PowerDevil должен включить экран. На Plasma не проверено: если экран после пробуждения остаётся тёмным, второе нажатие. Это проверяет шаг T3.
- Порог `rtcwake`: будильник не короче 30 с (задержки logind), как в скрипте порта.

### 3.4 Корень на dm-linear в userdata

- Для PM ничего не меняется. У dm-linear нет своих PM-обработчиков, весь resume — это UFS-хост (`spm_lvl` 5, полный ре-инит канала) под `sda`. ext4 на `/dev/mapper/linuxroot` к моменту заморозки синхронизирована, задачи заморожены.
- После пробуждения `sda` не переподключается, поэтому udev-страж `ro` повторно не срабатывает. Обработчик ошибок UFS (`ufshcd_err_handler`) диски тоже не пересоздаёт.
- «Мёртвое хранилище» на этом пути выглядит так же, как у порта: `link startup failed`, `Host init failed`, `I/O error, dev sda`, ext4 `emergency_ro` (`OM/AGENTS.md:196`). Его прячет dm: строки будут про `dm-0`/`sda`.
- Опасен только запасной корень на **NBD**: отсюда `linuxonpixel-nbd-nosleep.service` и отказ в скрипте серии.

### 3.5 Модем

- `omamobile-modem-sleep-policy` (`modem/stage`) пропускает сон с поднятым модемом только при `/usr/lib/omamobile-modem/suspend-verified` от пакета устройства. У stallion (и tegu) его нет. Значит, с поднятым модемом держится блокировка `omamobile-modem` (`--mode=block`), PowerDevil тихо не усыпляет, телефон бодрствует с погашенным экраном. Так и надо. Обходить её нельзя: ни `systemctl suspend -i`, ни `rtcwake -m`, ни `/sys/power/state` (`OM/AGENTS.md:203`, `modem/RUNBOOK.md:42`).
- Сон с зарегистрированным модемом и пробуждение входящим звонком:
  - **на 7 Pro решено** (по умолчанию с #232, `cp2ap_wakeup` будит, sitd восстанавливает данные);
  - **на 9a не выпущено**: тестовое ядро с #258 дало 299/300, но на нём же было зависание канала в бодрствовании; правило «нет» стоит, декларации для 9a нет (`OM/AGENTS.md:203`, `OM/device/tegu/SLEEP-PLAN.md:4,112`);
  - **на 10a не пробовали вообще**: в `PORT/device/stallion/MODEM-PLAN.md:129` прямо написано «Sleep with the modem up is not part of this plan».
- Ядро для этого у нас готово (#232/#258 есть, `cp2ap-wakeup-gpios` в DT `zumapro-stallion.dts:1491`). Нужны своя серия тестов с поднятым модемом и декларация `suspend-verified`, а звонки на 10a пока вообще не работают (IMS). Сейчас «нормальный сон» = сон **без** модема.
- Отдельно: `cpif` у нас грузится автоматически (`modem/RUNBOOK.md`, строка про `linuxonpixel-modem.conf`). Для тестов сна загрузка должна идти без `cpif`/`pcie_gs201_cp`/`shm_ipc`. Поставить `modem/stage/usr/lib/modprobe.d/linuxonpixel-modem.conf` и перезагрузиться, иначе скрипт серии откажется.

## 4. Чего ждать от сна по току

- 10a в бодрствовании, экран выключен, без cpuidle, `clk_ignore_unused pd_ignore_unused`: медиана 236 мА (`OM/docs/POWER-BASELINES.md:16`).
- 9a в s2idle без кабеля: около 300 мА. С кабелем: 371-373 мА при MIF 2028 МГц и 314 мА при 421 МГц (`OM/device/tegu/SLEEP-PLAN.md:341-349`).

Вывод: на этом ядре s2idle (ядра в WFI, SoC не уходит в SICD/SYS_SLEEP, MIF на максимуме) **ток почти не снижает**. Он даёт честный «сон»: заморожены программы, нет фоновых пробуждений, кнопка будит. Чтобы ток пошёл вниз:

1. MIF вниз на время сна (на 9a −57 мА; модуль-нотификатор порта `tegu-mif-sleep` на 9a под подозрением в одном зависании).
2. Убрать `pd_ignore_unused`/`clk_ignore_unused`, когда драйверы позволят.
3. C2 и выключение кластера внутри s2idle: нужны маски пробуждения PMU и рукопожатие CPU_INFORM для zuma (на 9a без них тихое непробуждение).
4. Энергомодель (#300) — для бодрствования.

Ничего из этого здесь не делалось.

## 5. План тестов (ничего не включено мной)

Условия каждого шага: владелец сказал «да», телефон на кабеле (USB-сеть, зарядка), журнал ядра льётся на ПК, загрузка без модема. **Перед T1 обязательно в fastboot** `fastboot getvar slot-retry-count:b` и `slot-successful:b`. Если попыток меньше трёх, `fastboot --set-active=b` (возвращает три). Слот B не помечен успешным, поэтому каждое принудительное восстановление тратит попытку. При нуле ABL грузит сток со слота A, и тот перепишет `persist`/`efs` (`modem/RUNBOOK.md`, раздел про счётчик). После любого зависания перед следующим тестом сначала снова `--set-active=b`.

### T0. Только чтение

```
uname -r; findmnt -n -o SOURCE /                      # /dev/mapper/linuxroot, не nbd
cat /sys/power/mem_sleep                              # [s2idle] deep
cat /sys/devices/platform/soc*/13200000.ufs/spm_lvl   # 5
ls /sys/class/rtc/rtc0/wakealarm
grep . /sys/devices/system/cpu/cpu*/cpuidle/state1/{name,disable}
ls /usr/lib/systemd/system-sleep /usr/lib/systemd/sleep.conf.d
systemctl list-unit-files | grep -E 'sleep|suspend|hibernate'
systemd-inhibit --list
lsmod | grep -E '^(cpif|pcie_gs201_cp|shm_ipc|brcmfmac|nxp_nci)'
systemctl show -p WatchdogUSec systemd-logind systemd-journald
cat /sys/power/suspend_stats/success /sys/power/suspend_stats/fail
sysctl kernel.panic kernel.sysrq
kreadconfig6 --file powerdevilrc --group Battery --group SuspendAndShutdown --key AutoSuspendAction   # от alarm
```

### Установка (одна перезагрузка, это попытка слота)

```
# с ПК: tar -C sleep/stage -c . | ssh phone 'tar -C / -x --no-same-owner'
#   (при Wi-Fi через NetworkManager без iwd или с неработающим iwd: заменить хук wifi на sleep/proposed/…networkmanager)
# если modem/stage не стоял: поставить оттуда sleep.conf.d/10-omamobile.conf и modprobe.d/linuxonpixel-modem.conf
systemctl daemon-reload
systemctl enable linuxonpixel-nbd-nosleep.service
systemctl unmask sleep.target suspend.target systemd-suspend.service   # только то, что замаскировано; hibernate/hybrid оставить
# до перезагрузки отключить автосон PowerDevil (AutoSuspendAction=0 для Battery и AC), чтобы первые сны были только наши
systemctl reboot
```

После загрузки: `WatchdogUSec=0` у logind/journald, `cpif` не загружен, `findmnt /` как в T0. Ещё `sysctl -w kernel.sysrq=1 kernel.panic=10` (до перезагрузки, не постоянно).

Откат установки: `systemctl mask sleep.target suspend.target` (сон сразу невозможен). Удаление файлов из `sleep/stage-manifest.tsv` — по желанию.

### Шаги

| Шаг | Что | Pass | Stop |
|---|---|---|---|
| T1 | `systemd-run --unit=sleep-series -E N=1 -E S=30 bash /run/sleep-series.sh` (скрипт из `sleep/tools/`), владелец смотрит | экран гаснет и сам загорается через ~30 с; в логе `asleep to woken 30-40 s`, `wake irq` PMIC, `ufs 0, oops 0, ext4 0`, `suspend ok +1`; ssh отвечает; `/var/log/omamobile/cpuidle-sleep.log`: «8 deeper idle states disabled» и «8 … enabled again» | нет пробуждения за 2 мин → см. «Диагностика» |
| T2 | `N=10 S=60` | 10/10; Wi-Fi вернулся; `journalctl -b \| grep 'Watchdog timeout'` пусто | любой `ufs`/`ext4` > 0 |
| T3 | `N=1 S=180`, владелец нажимает Power на середине | `wake irq` = gpio-keys Power, экран загорается, экран блокировки Plasma | экран тёмный, но ssh жив: одно нажатие, журнал PowerDevil/KWin |
| T4 | `N=50 S=60`, владелец рядом | 50/50 (ранние пробуждения от тача считать, не ошибка) | как T2 |
| T5 | путь Plasma: вернуть `AutoSuspendAction`, вечер обычного использования | засыпает после простоя, будится кнопкой; после каждого раза звук, Wi-Fi, тач | как T3 |
| T6 | `N=300 S=60 DARK=1` на ночь, только после T1-T4 | 300/300 | остановки скрипта |

`rtcwake` vs `systemctl suspend`: будильник ставится только `rtcwake -m no -s N`, сон — только `systemctl suspend` (через logind выполняются хуки). Никогда `rtcwake -m freeze|mem` и запись в `/sys/power/state`: хуки обходятся, C2 уходит в s2idle, а это тихое непробуждение 9a.

### Диагностика: «проснулся с мёртвым хранилищем» или «не проснулся»

- **Ssh по USB отвечает**, а телефон тёмный или кнопка не будит: он **проснулся**. Первым делом `dmesg | grep -E "link startup failed|Host init failed|I/O error|EXT4-fs error|emergency_ro"`.
  - Есть совпадения → хранилище мёртвое: `echo b > /proc/sysrq-trigger` (нужен `kernel.sysrq=1`; бинарники могут не грузиться). Затем проверить восстановление ext4 при загрузке.
  - Совпадений нет → проверить `systemd-inhibit --list` и PowerDevil.
- **Ssh молчит, USB-устройство на ПК не появляется, короткое нажатие Power ничего не даёт:** тихое непробуждение (или ядро с зависшим CPU7, как на 9a). Принудительный перезапуск: Power (или Power + Vol−) держать 30-40 с (`PORT/device/stallion/BRINGUP-M2.md:227`; под полной системой Vol−+Power однажды не сработал, `:267,276`). Затем fastboot, `--set-active=b`, загрузка. **Сначала** `cat /sys/fs/pstore/console-ramoops-0` и `dmesg-ramoops-*`. Если pstore отверг заголовок, читать сырую область ramoops (`0xfd3ff000`, 4 МиБ), как у порта (`OM/AGENTS.md:195`). Скрипт серии держит `console_suspend=N`, так что последние строки сна туда попадут.
- Перед тем как объявить зависание, всегда сначала одно короткое нажатие Power и журнал (`OM/AGENTS.md:195`).

## 6. Чего я не смог проверить

- Ничего не запускалось на телефоне: ни модули, ни хуки, ни скрипт.
- Работает ли вообще блок v3 в состоянии после нашего загрузчика: затактирован ли, идёт ли счётчик, свободен ли компаратор 8, приходит ли SPI 766. Это шаги A1-A3.
- Что лежит по `0x10050000` на zumapro (A5, рискованно).
- vendor_dlkm стока (есть ли там `exynos_mct.ko`); есть ли на Android прерывание `mct_comp_irq`. При следующем Android: `grep -i mct /proc/interrupts; lsmod | grep mct`.
- Умолчания PowerDevil этой Plasma Mobile, бэкенд Wi-Fi (iwd или wpa_supplicant), стоит ли на телефоне уже `modem/stage` и что именно замаскировано.
- Счётчик попыток слота B сейчас.
- Ток в s2idle на 10a: оценка по 9a.
- Карточку задачи в memoriz я не трогал (по условиям — только `sleep/`).
