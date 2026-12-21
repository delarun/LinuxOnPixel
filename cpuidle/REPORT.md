# CPU idle на Pixel 10a (stallion, zumapro): разбор и подготовка (21.12.2026)

Всё сделано на ПК, без телефона. `build/cache` и `upstream/` только читались. Пути ниже: `K/` = `build/cache/ubuntu-mobile/kernel/sources`, `O/` = `build/cache/ubuntu-mobile/kernel/out-stallion`, `OM/` = `upstream/omamobile`, `OS/` = `build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a`, `ST/` = `cpuidle/out/stock/stock-0.dts`.

## 1. Что у стока

Стоковое дерево извлечено из `factory/img-dec/vendor_kernel_boot.img` (CP4A.261205.008.B4): четыре базовых DTB (A0/A1 × FOPLP/IPOP, у нас IPOP). Узел `/cpus` во всех четырёх одинаковый. В `dtbo.img` про idle ничего нет.

- Одно состояние на кластер, все три называются `c2`, `arm,psci-suspend-param = <0x10000>` (выключение ядра, уровень ядра, StateID 0), у всех `local-timer-stop` (`ST:3114-3152`):

| Кластер | Узел стока | entry / exit / min-residency, мкс |
|---|---|---|
| cpu0-3, Cortex-A520 | `HAYES_CPU_SLEEP` | 70 / 160 / 2000 |
| cpu4-6, Cortex-A720 | `HUNTER_CPU_SLEEP` | 150 / 190 / 2500 |
| cpu7, Cortex-X4 | `HUNTERELP_CPU_SLEEP` | 235 / 220 / 3500 |

- `cpu-idle-states`: каждое ядро получает одно состояние своего кластера (`ST:3026-3112`). Нет `power-domains` у CPU и нет `domain-idle-states`: PSCI работает в режиме platform-coordinated, без OSI (`ST:3155-3159`: `arm,psci-1.0`, `smc`). На 9a прошивка отвечает PSCI v1.1 без OS-initiated (`OM/device/tegu/SLEEP-PLAN.md:411-413`).
- Выключение кластера и системный простой (`cpd_cl0/1/2`, `sicd`) это не PSCI-состояния: их выбирает вендорный драйвер `exynos-cpupm` через подсказку PMU, там же маски пробуждения PMU (`ST:3165-3236`). У mainline этого нет.
- Таймер для broadcast у стока есть: MCT `mct@10050000` с часами на фиксированном 24,576 МГц и прерываниями SPI 754-765 (`ST:13553-13571`), плюс `mct-v3@100D0000`.
- Стиль mainline повторяет gs101: `idle-states` внутри `cpus`, `entry-method = "psci"`, метки вида `ananke_cpu_sleep: cpu-ananke-sleep` (`K/arch/arm64/boot/dts/exynos/google/gs101.dtsi:182-214`). Мои оверлеи сделаны так же.

## 2. Что выяснили авторы порта на 9a и 10a

- **9a, C2 в бодрствовании работает.** linux-omamobile **#280** (открыт, не влит; только `zumapro.dtsi`): те же три состояния, что у стока, значение в значение. 15 часов на одной загрузке без зависаний и сбросов. Ток при выключенном экране, Wi-Fi и модеме упал с 560 до 464 мА, но в этом же PR была энергомодель. Ядра 93 % времени простаивают, 68 % простоя проводят в c2. Без MCT: одно ядро остаётся в WFI ради `bc_hrtimer`. Данные взяты из описания PR на GitHub.
- Ранняя интеграционная ветка 9a (с 28.10): cpu0 вошёл в c2 около миллиона раз, 1304 отказа (EINVAL); cpu4 1148 отказов на 46339 входов, cpu7 576 на 33173 (`OM/device/tegu/SLEEP-PLAN.md:411-413`). При UFS clock gating ядра проводят в C2 60-68 % минуты простоя (`OM/device/tegu/NOTES.md:1029-1031`).
- **9a, C2 во сне (s2idle) зависает.** С C2 внутри сна телефон иногда не просыпался: 6-135 циклов, затем тишина, не помогали ни RTC, ни кнопка (`OM/device/tegu/SLEEP-PLAN.md:32-38`). Сборки #96 (C2 выключен на время сна) и #98 (C2 только в обычном простое) дали по 300 пробуждений из 300 (`:59-68`, таблица прогонов `:92-95`). Номера #96…#100 это сборки ядра из их интеграционного дерева, не PR. Исправление в пользовательском пространстве: хук **omamobile#591**. Он перед сном пишет 1 в `state1/disable` на всех CPU, после сна пишет 0. Для 10a хук уже есть: `OS/packages/omamobile-device-stallion/vendor/systemd/system-sleep/omamobile-stallion-cpuidle`. Корень проблемы не найден: маски пробуждения PMU и отсутствие подтверждения от `pmu_cpuhp` на zuma (`:236-237`, пункт 4). Из-за этого сопровождающий держит #280 до разбора этого пункта и серии снов (обсуждение PR #280, 24.11 и 27.11).
- **Подсказки CPU_INFORM на 9a.** Выключение кластера 0 останавливает ответы ACPM, и телефон сбрасывается. Подсказки для кластеров 1 и 2 стабильны, но ничего измеримого не экономят, поэтому их убрали (`OM/device/tegu/NOTES.md:951-955`).
- **8 Pro (zuma).** Оверлей C2 вместе с оверлеем power-domain давал жёсткий сброс через 8-40 с после загрузки. Какой из двух виноват, не установлено (`OM/device/husky/NOTES.md:119-126`). Отсюда правило: после каждой прошивки ждать 3 минуты и смотреть `/proc/uptime`. Позже только C2: 521 мА против 550 мА, SoC 52 °C в обоих случаях (`:61`).
- **7 (gs201).** C2 вместе с MCT включены по умолчанию. Каждое ядро провело в C2 51-53 с из 60, отказов около 7 %. C2 можно включить только на всех ядрах сразу (`OM/device/cheetah/POWER-PLAN.md:155-177, 528-530`).
- **10a.** В дереве платы idle-состояний нет. Хук cpuidle стоит в пакете, но ему нечего выключать. 364 сна на WFI прошли чисто (`OS/device/stallion/SLEEP-PLAN.md:4,17,22`). Базовый ток экран-выкл 236 мА без cpuidle (`OM/docs/POWER-BASELINES.md:16`).

### PR linux-omamobile и наше дерево

Проверял grep по `K/`. Истории git у дерева нет: один коммит `2d2380324`.

| PR | Что делает | В нашем дереве |
|---|---|---|
| #62 | `PMU_INFORM0 = 1`: без этого TF-A отвечает на CPU_SUSPEND `INVALID_PARAMETERS` | **есть**: `K/drivers/soc/samsung/gs101-pmu.c:390-405`, PMU включён в `zumapro-stallion.dts:1723-1725` |
| #280 | idle-состояния zumapro | **нет**: в `K/.../zumapro.dtsi:64-200` нет ни `idle-states`, ни `cpu-idle-states` |
| #300 | энергомодель (`opp-microwatt`) | **нет**: `opp-microwatt` встречается 0 раз |
| #224 | состояние пинов UFS при resume | есть (`K/drivers/ufs/host/ufs-exynos.c:1892,1912`) |
| #247 | гейты HSI0 USI2/USI3 критичные | есть (`K/drivers/clk/samsung/clk-zumapro.c:668-690`, `CLK_IS_CRITICAL`) |
| #172 | гейт GPIO PERIC0 критичный | есть (`clk-zumapro.c:791-792`) |
| #236 | прерывание основного PMIC (RTC-будильник) | есть (`zumapro-stallion.dts`, s2mpg14 `GIC_SPI 74`) |
| #245 | ожидание RTC S2MPG14 | есть (`K/drivers/rtc/rtc-s5m.c:354-378`) |
| #232/#258 | защита сна при поднятом модеме (zumapro) | есть (`K/drivers/pci/controller/dwc/pcie-gs201-cp.c:254-263, 884-886`) |

## 3. Что нужно ядру кроме DT и есть ли это у нас

- **cpuidle-psci и dt_idle_states**: есть. Конфиг `CPU_IDLE`, `ARM_PSCI_CPUIDLE`, `DT_IDLE_STATES`, `CPU_PM` равны `y` (`O/.config`). Драйвер регистрируется только если состояния есть у **всех** CPU: `psci_idle_init_cpu()` возвращает -ENODEV, и probe откатывается (`K/drivers/cpuidle/cpuidle-psci.c:350-401, 437-440`). Поэтому вариант «только малые ядра» через DT невозможен, только через `disable` в runtime.
- **Разрешение C2 в PMU**: есть (#62, см. выше). Если запись не прошла, в dmesg будет `failed to allow C2 in PMU_INFORM0`, а `rejected` будет близок к `usage`.
- **Подсказка CPU_INFORM на каждое ядро и подтверждение от pmu-intr-gen** (`pmu_cpuhp` у gs101: `K/drivers/soc/samsung/exynos-pmu.c:226-385, 414-474`): **для zuma нет** (`gs101-pmu.c:407-416`, «no CPU hotplug hooks yet»). На 9a C2 в бодрствовании работает и без этого. Это открытый вопрос только для C2 внутри s2idle.
- **Таймер broadcast**: MCT в `zumapro.dtsi` не описан. С `local-timer-stop` ядро возьмёт `bc_hrtimer` (`GENERIC_CLOCKEVENTS_BROADCAST=y`), одно ядро будет оставаться в WFI. Драйвер MCT встроен (`CLKSRC_EXYNOS_MCT=y`, `K/drivers/clocksource/exynos_mct.c:699`). Узел добавлен только в `cpuidle-full.dtso`. Подвох: MCT регистрирует 32-битный sched_clock на той же частоте 24,576 МГц (`exynos_mct.c:258`). При равной частоте `sched_clock_register()` заменяет sched_clock arch timer (`K/kernel/time/sched_clock.c:185`), и он становится чтением MMIO. Патч ниже это закрывает.
- **CPU PM notifiers для выключения ядра**: есть и общие. GICv3 (`K/drivers/irqchip/irq-gic-v3.c:1500`), arch timer (`arm_arch_timer.c:991`), PMU perf (`drivers/perf/arm_pmu.c:821`), FPSIMD (`arch/arm64/kernel/fpsimd.c:2073`). Notifiers в clk, pinctrl и прерываниях SoC, а также сохранение распределителя GIC нужны только для состояний кластера или системы (CPD, SICD, suspend). Для C2 одного ядра (уровень 0, кластер остаётся включённым) они не требуются.
- **Маски пробуждения PMU** (`ST:3204-3235`): не программируются. Это важно, только когда все ядра выключены во время s2idle, и это и есть зависание 9a. Отсюда правило: C2 не пускать в сон.

## 4. Рекомендация: первый шаг

Шить **`cpuidle-c1`**: стоковые c2 на всех восьми ядрах, без MCT, broadcast через `bc_hrtimer`. Ядро (`boot_b`) не трогается, меняется только `vendor_kernel_boot_b`. Это ровно та конфигурация, которую #280 гонял на 9a 15 часов. Мельче c2 у стока ничего нет, а «только малые ядра» через DT невозможно. Поэтому сужать теста будем в runtime (`c2ctl little-only`), без перепрошивки.

Чего ждать честно: по 8 Pro C2 сам по себе дал −29 мА (−5 %) без изменения температуры; на 9a −96 мА, но вместе с энергомоделью. Основной нагрев 55 °C, скорее всего, ещё и от `clk_ignore_unused pd_ignore_unused` и MIF на 2028 МГц (на 9a MIF 421 МГц вместо 2028 дал −43 мА в бодрствовании и −60…−75 мА во сне, `OM/device/tegu/NOTES.md:1039-1041`, `OM/device/tegu/SLEEP-PLAN.md:529`). Это оценка, не измерение на 10a.

Второй шаг, только после суток без проблем на c1: `cpuidle-full` (+MCT) вместе с Image с патчем 0001. Перешиваются `boot_b` и `vendor_kernel_boot_b`.

### Перед прошивкой

1. Сон должен быть невозможен, либо хук должен стоять. Корень идёт по NBD через USB, так что сон, скорее всего, вообще не используется. Проверить: `systemctl is-enabled sleep.target suspend.target`, `cat /sys/power/suspend_stats/success`, настройки автосна оболочки. На время теста: `systemctl mask sleep.target suspend.target hibernate.target hybrid-sleep.target suspend-then-hibernate.target`. Если сон нужен, поставить хук из `OS/packages/omamobile-device-stallion/vendor/systemd/system-sleep/omamobile-stallion-cpuidle` в `/usr/lib/systemd/system-sleep/`. `rtcwake -m` и запись в `/sys/power/state` хук обходят.
2. Записать исходные значения: `uptime`; температуры `grep . /sys/class/thermal/thermal_zone*/temp`; медиану `current_now` за 5 минут при выключенном экране на батарее (`/sys/class/power_supply/*battery*/current_now`); скорость чтения NBD (`echo 3 > /proc/sys/vm/drop_caches; dd if=<большой файл> of=/dev/null bs=1M`).
3. Сверить, что на телефоне сейчас `build/usbroot/vendor_kernel_boot.img` (sha256 `9f27e386…fdc3`). Это откатный образ.

### Прошивка и проверка

```
# телефон в fastboot (Power + Volume Down)
fastboot flash vendor_kernel_boot_b cpuidle/out/vendor_kernel_boot-cpuidle-c1.img
fastboot reboot
```

Проверить через 3 минуты (урок 8 Pro):

- `cat /proc/uptime` (не перезагружался);
- `phone/c2ctl stat`: driver `psci_idle`, `state1` с именем `c2` на cpu0-7, broadcast `bc_hrtimer`;
- `dmesg | grep -i -E 'psci|cpuidle|INFORM0|rcu.*stall|watchdog|SError'`: пусто или безвредно.

Дальше:

- `c2ctl watch 60` при выключенном экране: у семи ядер c2 больше половины минуты, у одного может быть мало (держит broadcast);
- `rejected` малая доля от `usage` (на 9a 0,1-2,5 %);
- 1 час простоя, затем обычное использование, затем ночь на зарядке без сна.

A/B без перепрошивки в одной загрузке: `c2ctl off` и `c2ctl on`, по 5 минут на каждое, ток и температура.

**Pass:**

- сутки без сброса, зависания или RCU stall;
- `rejected` меньше 10 % от `usage`;
- скорость NBD, USB-сеть, звук, тач и модем как до прошивки;
- ток с c2 не выше, чем без него.

**Stop:**

| Признак | Действие |
|---|---|
| сброс или зависание в первые минуты | откат прошивкой |
| `rejected` ≈ `usage` | `c2ctl off`, снять dmesg |
| RCU stall, `CPU n stuck`, NBD I/O error | `c2ctl off` и откат |
| сбой только при модеме или звуке | `c2ctl little-only` для сужения, потом решение |

**Откат**, по порядку:

1. Сразу в runtime: `c2ctl off`, все ядра в WFI.
2. Power + Volume Down → fastboot → `fastboot flash vendor_kernel_boot_b build/usbroot/vendor_kernel_boot.img` → `fastboot reboot`.
3. После `full` дополнительно `boot_b` прошлым образом. Сборка usbroot сверяет его с `build/cache/ubuntu-mobile/kernel/compact-stallion/CP3A.261005.005/latest/boot.img`.

Если слот B не помечен успешным (так было у omamobile, `OS/device/stallion/SLEEP-PLAN.md:31`), каждая загрузка тратит попытку. После принудительного перезапуска сначала перепрошить: прошивка возвращает счётчик к 3. Как это устроено в нашей установке, я не проверял.

### Шаг 2 (`full`)

Собрать Image с патчем 0001 и `boot.img`; `vendor_kernel_boot-cpuidle-full.img`.

Проверить:

- broadcast `mct-comp`;
- clocksource `arch_sys_counter`;
- в dmesg ровно одна строка `sched_clock: 56 bits at 24MHz`, без `32 bits`;
- в `/proc/interrupts` есть `mct_comp_irq` и `mct_tick*`;
- c2 у всех восьми ядер.

Риск: если шину MCT загрузчик оставил незатактированной, загрузка встанет на первом же чтении в `timer_probe` (до USB). Откат тот же.

## 5. Патч ядра

Для `c1` патч не нужен. Для `full`: `cpuidle/0001-clocksource-exynos_mct-no-sched_clock-on-arm64.patch` оставляет регистрацию sched_clock в MCT только для 32-битного ARM.

- `git apply --check` на `K/` проходит; к `build/cache` не применён.
- Файл скомпилирован теми же флагами clang, что и в сборке (из `O/drivers/clocksource/.exynos_mct.o.cmd`), объект ушёл в scratch: без предупреждений, ссылок на sched_clock нет.
- Драйвер встроенный, поэтому пересобирается Image (`boot.img`), модули прежние.

Не сделано (на 9a не дало выигрыша или не требуется для C2 в бодрствовании): подсказки CPU_INFORM и `pmu_cpuhp` для zuma, CPD, SICD, маски пробуждения.

## 6. Runtime-ручки на телефоне

Короткий путь: `cpuidle/phone/c2ctl` (stat / off / on / little-only / watch N).

- `/sys/devices/system/cpu/cpuidle/current_driver` (ожидается `psci_idle`), `current_governor_ro` (`menu`).
- `/sys/devices/system/cpu/cpuN/cpuidle/state1/{name,usage,rejected,time,above,below,latency,residency,disable,s2idle/usage,s2idle/time}`. `state0` это WFI.
- Выключить c2 на ядре: `echo 1 > /sys/devices/system/cpu/cpuN/cpuidle/state1/disable`, включить: `echo 0`.
- `/sys/devices/system/clockevents/broadcast/current_device` (`bc_hrtimer` или `mct-comp`), `/proc/timer_list` (Broadcast device).
- `/dev/cpu_dma_latency`: держать открытым со значением 0, и C2 запрещён всем ядрам, пока файл открыт (временная заглушка без sysfs).
- Командная строка (не менял): `cpuidle.off=1` выключает cpuidle целиком, `cpuidle.governor=teo` (TEO не собран, `CONFIG_CPU_IDLE_GOV_TEO` не задан). Наша строка `console=tty0 clk_ignore_unused pd_ignore_unused printk.devkmsg=on bootconfig` лежит в **vendor_boot** (`VENDOR_CMDLINE` в `device.conf` набора `build/cache/ubuntu-mobile/kernel/compact-stallion/CP3A.261005.005/latest/`; проверка в `build/usbroot/inspection.log:63`), а не в vendor_kernel_boot. Чтобы добавить параметр, надо поменять `VENDOR_CMDLINE` и перешить `vendor_boot_b`; usbroot-сборка сейчас требует, чтобы vendor_boot совпадал с проверенным.
- В постоянную сборку оверлей встраивается так: положить `cpuidle-c1.dtbo` рядом с `O/stallion/modem-cpif.dtbo` и прописать `DTB_OVERLAYS="modem-cpif cpuidle-c1"` в дескриптор. Не делал.

## 7. Команды (выполнены, результат проверен)

```
python3 -I cpuidle/tools/extract-vkb-dtb.py factory/img-dec/vendor_kernel_boot.img cpuidle/out/stock   # 4 стоковых DTB
O/scripts/dtc/dtc -I dtb -O dts -o cpuidle/out/stock/stock-0.dts cpuidle/out/stock/stock-0.dtb
python3 -I cpuidle/tools/extract-vkb-dtb.py build/usbroot/vendor_kernel_boot.img cpuidle/out/flashed-vkb
#   DTB внутри = O/stallion/stallion-overlaid.dtb (sha256 e84994fd…), в нём есть __symbols__ (метки cpu0..7, soc, gic, oscclk)
cpuidle/build.sh       # cpp ядра -> dtc -@ -> .dtbo; fdtoverlay -i копия stallion-overlaid.dtb; dtc -I dtb -O dts
python3 -I cpuidle/verify.py cpuidle/out/stallion-cpuidle-c1.dts          # RESULT: all checks passed
python3 -I cpuidle/verify.py cpuidle/out/stallion-cpuidle-full.dts --mct  # RESULT: all checks passed
cpuidle/make-vkb.sh    # пересборка исходного vkb байт в байт = build/usbroot/vendor_kernel_boot.img, затем c1 и full
```

`verify.py` проверяет:

- латентности, параметр PSCI и `local-timer-stop` каждого состояния;
- что фандл `cpu-idle-states` каждого CPU указывает на узел своего кластера (0x113 hayes для cpu0-3, 0x114 hunter для cpu4-6, 0x115 hunterelp для cpu7);
- для `full` дополнительно узел MCT.

Предупреждения: dtc на `full`-оверлее предупреждает об `#address-cells` во фрагменте. Это обычное для оверлея, в собранном дереве предупреждений 0.

## 8. Что не проверено

- Ничего не запускалось на телефоне. Все данные о поведении взяты с 9a, 8 Pro и 7.
- Работает ли c2 на 10a так же, как на 9a: та же SoC, но другая плата и другие PMIC и модем.
- Что именно сейчас стоит в `vendor_kernel_boot_b`: принято, что `build/usbroot/vendor_kernel_boot.img`.
- Помечен ли слот B успешным в нашей установке.
- MCT на zumapro mainline никто не запускал. Затактирован ли его APB-гейт после загрузчика, неизвестно.
- Используется ли сон в нашем пространстве пользователя.
