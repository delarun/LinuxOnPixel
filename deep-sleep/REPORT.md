# Глубокий сон чипа (`SYS_SLEEP`) на Pixel 10a (stallion / Tensor G4 / zumapro)

Работа выполнена только на ПК по исходникам, без подключения к телефону, без `sudo`, без изменения рабочего дерева ядра `K/` и без отправки данных в сеть. Продолжение шагов 4–6 плана из [`sleep-modem/REPORT.md`](file:///home/delarun/Projects/LinuxOnPixel/sleep-modem/REPORT.md).

Обозначения: **[V]** — проверено непосредственно по исходникам (`файл:строка`); **[I]** — вывод/предположение, требующее проверки на телефоне.

Сокращения путей:
- `K/` = `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources` (ядро `7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89`)
- `O/` = `/home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/out-stallion`
- `GS/` = `/home/delarun/Projects/LinuxOnPixel/deep-sleep/ref/gs` (открытые GPL-2.0 исходники Google, `android.googlesource.com/kernel/google-modules/soc/gs`, ветка `android-gs-tegu-6.1-android16`)
- `ST/` = `/home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts` (декомпилированный базовый DTB стока)
- `DS/` = `/home/delarun/Projects/LinuxOnPixel/deep-sleep`

---

## Краткий итог

1. **Что удалось выяснить по исходникам Google для `zumapro`:** вход в `SYS_SLEEP` в стоке намного компактнее, чем кажется на первый взгляд — драйвер `exynos-pm` не шлёт ACPM IPC при засыпании, `enter_sleep[]` состоит всего из **3 операций** (`PMU_INTR_GEN` `0x15470200`/`0x1547010c` и `PMU 0x1044`), а из 559 записей `save_sleep[]` 223 являются диагностическими `PMUCAL_READ` (`DBG_NFO_*`) и не восстанавливаются — реальное сохранение/восстановление затрагивает **336 регистров** CMU/DIV/MUX/QCH/SHORTSTOP [V].
2. **Обнаружены 4 критические ловушки переноса на mainline 7.3:** (а) в mainline `pinctrl-samsung` работает на `suspend_late`/`resume_early`, а не в `syscore`, поэтому освобождение удержания пинов `TOP_OUT 0x3920` биты `7,9,11-14` в `syscore_resume` сдёрнуло бы все не-ALIVE выходы (UFS, модем, BT) до восстановления GPIO — его нужно переносить в `resume_early` после `pinctrl`; (б) `zumapro_pin_ctrl[]` не имеет `.suspend`/`.resume`, а при наивном включении `gs101_pinctrl_suspend` упадёт по NULL на `gpa11`/`gpa12` (`bank->soc_priv == NULL`) и выйдет за пределы массива `eint_wake_mask_values[3]` на `gpn0..gpn9`/`gps4` (`eint_num = 0xC0..0xC9, 0xFF`); (в) `exynos_eint_wkup_init()` считает биты динамически и сбивает карту `EINT_WAKEUP_MASK` (точная аппаратная карта из `pinctrl-gs.c`: `gpa0..10 = 0..49`, `gpa5 = 50..57`, `gpn*`/`gps4` вне маски); (г) в `flexpmu_cal_cpu_zuma.h` последовательности `coreXX_on/off` **пусты** (на `zumapro`, в отличие от `gs101`, ядра при C2/hotplug не трогают `pmu-intr-gen` — пишется только `CPU_INFORM`), а `exynos_ufs_resume()` не восстанавливает IOCC (`sysreg_ufs + 0x710`) и `HCI_IOP_ACG_DISABLE` после обесточивания `HSI2` [V].
3. **Что сделано кодом в `deep-sleep/` (всё собрано без предупреждений `LLVM=1 W=1`):**
   - **Этап 0 (только чтение, на текущем ядре без перепрошивки):** модуль [`zumapro-sys-sleep-probe.ko`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/sys-sleep-probe/zumapro-sys-sleep-probe.c) читает `PMU_ALIVE`, 26 статусов доменов питания, `PMU_INTR_GEN`, ищет `FLEXPMU_DBG` в SRAM ACPM (`0x15700000+0xa000`), декодирует биты `EINT_WAKEUP_MASK` и сверяет регистры с `pmucal_lpm_init` (ноль записей).
   - **Этапы 1–2 (патчи к ядру + DT-оверлей):** 4 патча `git am` (`0001` PMU allow-list, `0002` pinctrl `eint_num` + wake masks + NULL/OOB-защита + цифровой фильтр в s2idle, `0003` opt-in `CPU_INFORM` для `zuma`/`zumapro` с `zuma_cpu_hint=0` по умолчанию, `0004` UFS IOCC/ACG restore) и оверлей [`zumapro-sys-sleep-pdn.dtso`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/overlays/zumapro-sys-sleep-pdn.dtso) (`pmu_intr_gen@15470000` + `pin-con-pdn = PREV` для BT `ble-dbo` и 8 линий `ap2cp` модема).
   - **Этап 3 (движок `SYS_SLEEP`):** внешний модуль [`zumapro-sys-sleep.ko`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c) + автогенерируемые таблицы [`zumapro-sys-sleep-tables.h`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep-tables.h) (`tools/gen-tables.py`). По умолчанию **`enable=0`, `dry_run=1`** (активно блокирует случайный `deep` с `-EPERM`, не мешает `s2idle`).
4. **Что осталось до «андроидных» 5–20 мА:** драйвер дисплея `gs-decon` + `panel-google-tg4c` (сейчас без PM ops: после обесточивания DPU/DISP экран не восстановится без доработки или выгрузки на тест), программирование opmode (`follow PWREN`) регуляторов S2MPG14/S2MPG15 (без этого рельсы останутся под напряжением даже при падении `PWREN`, ток будет ~30–60 мА [I]), домены питания (`pd-*`) и снятие `pd_ignore_unused`/`clk_ignore_unused`, а также возможный `S2MPU CTRL0` restore после обесточивания HSI1/HSI2. **Ни один код на телефоне не запускался.**

---

## 1. Карта входа в `SYS_SLEEP` и выхода из него в ядре Google (`zumapro`)

Вся последовательность проверена по исходникам `GS/` (ветка `android-gs-tegu-6.1-android16`) и стоковому DTB `ST/` **[V]**.

### 1.1 Участники цепочки и порядок вызова

| Фаза Linux PM | Компонент Google (`GS/`) | Точное действие | Файл и строки **[V]** |
|---|---|---|---|
| `PM_SUSPEND_PREPARE` | `exynos-pm`, `cpif` (`s5100_pm_notifier`) | Лог-маркер UTC; CPIF выставляет `pcie_pm_suspended = true`, переводит будущие `cp2ap_wakeup` в отложенный режим | `GS/drivers/soc/google/exynos-pm.c:366-380`; `sleep-modem/REPORT.md` §1.1 |
| `suspend` устройств | UFS (`spm_lvl=5`), USB dwc3, Wi-Fi/BT, дисплей/DPU, PMIC/RTC | UFS выключает линк и питание устройства; PCIe модема уже опущен в покое; DPU/DISP и неиспользуемые домены выключены `exynos-pd` (`cal_pd_control`) | `GS/drivers/soc/google/exynos-pd.c:218-281` |
| `suspend_late` | `exynos-pd` | Снимает `GENPD_FLAG_ALWAYS_ON` у доменов с `always_on` (`dev->power.must_resume = true`) | `GS/drivers/soc/google/exynos-pd.c:364-380` |
| `suspend_noirq` | `exynos-cpupm`, `cpif` (`suspend_cp`), `pcie-exynos-rc` | `exynos_cpupm_suspend_noirq()` выставляет `system_suspended = 1`, отключая per-CPU `CPU_PM_ENTER` подсказки (`CPU_INFORM_C2`); CPIF опускает `ap2cp_pda_active = 0`; PCIe RC подтверждает изоляцию PHY (`PMU 0x3ec4`) | `GS/drivers/soc/google/exynos-cpupm.c:1461-1470, 991-993` |
| `disable_nonboot_cpus` | CPU hotplug → `exynos-cpupm` | Выводятся CPUs 1..7; `cpuhp_cpupm_offline()` вызывает `cal_cpu_disable(cpu)` (`CPU_INFORM(cpu)=1`, т.к. `coreXX_off[]` на zuma пуст) и `cal_cluster_disable()` (`CPU_INFORM=2` на последнем ядре кластеров 1/2). Остаётся только **CPU 0** | `GS/drivers/soc/google/exynos-cpupm.c:1172-1197`; `GS/drivers/soc/google/cal-if/pmucal_cpu.c:54-83`; `GS/drivers/soc/google/cal-if/zuma/flexpmu_cal_cpu_zuma.h:22-91` |
| `syscore_suspend` (1-м) | `exynos-pm` (`arch_initcall`) | Вызывается **раньше** `pinctrl` (обратный порядок регистрации в `syscore_suspend()`): пишет `EINT_WAKEUP_MASK`, `WAKEUP_STAT=0`, `WAKEUP_INT_EN`, вызывает `cal_pm_enter(SYS_SLEEP=8)`, снимает снимки счётчиков `FLEXPMU_DBG` | `GS/drivers/soc/google/exynos-pm.c:191-235, 578` |
| `syscore_suspend` (2-м) | `pinctrl-samsung` (`postcore_initcall`) | Сохраняет `CON`/`DAT`/`PUD`/`DRV`/`CON_PDN`/`PUD_PDN` не-ALIVE банков, сохраняет `ECON`/`EFLTCON`/`EMASK` GPIO-EINT, переводит ALIVE/FAR_ALIVE EINT-фильтры в аналоговый режим | `GS/drivers/pinctrl/gs/pinctrl-samsung.c:1372-1381, 1477-1481`; `GS/drivers/pinctrl/gs/pinctrl-exynos.c:756-779` |
| `suspend_ops->enter` | Стандартный ARM64 **PSCI `SYSTEM_SUSPEND`** | `cpu_suspend(0, psci_system_suspend)` → `SMC 0xC400000E` (`PSCI_FN_NATIVE(1_0, SYSTEM_SUSPEND)`), `arg1 = __pa_symbol(cpu_resume)`, `arg2 = 0` (без вендорного PSCI) | `K/drivers/firmware/psci/psci.c:530-544` |
| EL3 TF-A + APM/FlexPMU | Прошивка (закрытая, видна по секвенсорам `flexpmu_cal_system_zuma.h`) | TF-A видит `CPU_INFORM(0) == 4` (`CPU_INFORM_SLEEP`) и настроенный `CLUSTER0_CPU0_INT_EN`, передаёт управление APM/FlexPMU. Прошивка запускает `soc_sequencer_sleep_down`, `mif_sequencer_sleep_down`, `slc_sequencer_sleep_down`: переводит DRAM в self-refresh, гасит AP SoC/MIF, опускает `PWREN` к S2MPG14/S2MPG15, инкрементирует `DID_AP_COUNT_SLEEP` и `DID_MIF_COUNT_SLEEP` | `GS/drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h:1999-2075` |

### 1.2 Точные регистры PMU/CMU/PMU_INTR_GEN при входе и выходе (`SYS_SLEEP`, индекс `8`)

1. **Однократная инициализация при загрузке (`pmucal_lpm_init[]`, 99 записей, `GS/drivers/soc/google/cal-if/zuma/flexpmu_cal_system_zuma.h:8-107` [V]):**
   - 7 регистров длительности в `PMU_ALIVE` (`0x15460000`):
     - `0x3cb0` `EXT_REGULATOR_MIF_DURATION` = `0x244`
     - `0x3cb4` `EXT_REGULATOR_TOP_DURATION` = `0xa0`
     - `0x3cb8` `EXT_REGULATOR_CPUCL2_DURATION` = `0xa0`
     - `0x3cbc` `EXT_REGULATOR_CPUCL1_DURATION` = `0xa0`
     - `0x3cc0` `EXT_REGULATOR_G3D_DURATION` = `0xbe`
     - `0x3cc4` `EXT_REGULATOR_TPU_DURATION` = `0xa0`
     - `0x3cc8` `TCXO_DURATION` = `0x66c` (маска `0xfffff`)
   - `CPUCL0/1/2` `HCHGEN_CLKMUX`, `CLKDIVSTEP*`, `SHORTSTOP`; `CMU_HCHGEN_CLKMUX`, `MIF/NOCL* HCHGEN/SHORTSTOP`; `PWRMGMT_BUNDLE_PwrMgmtMode2` (`0x27[c-f]40000 + 0xf240` бит 31 = `0`); `BUS_COMPONENT_DRCG_EN` = `0xffffffff` по системным и IP-шинам; `EARLY_WAKEUP_{DPU,ISPFE,GSE}_{CTRL,DEST}` (`0x26040000 + 0x0880..0x08a0`).

2. **Программирование масок пробуждения (`exynos_set_wakeupmask()`, `GS/drivers/soc/google/exynos-pm.c:150-166`, `ST:14846-14850` [V]):**
   - `0x15463a80`, `0x15463a84`, `0x15463a88` (`EINT_WAKEUP_MASK` 0..2) ← `exynos_eint_wake_mask_array[0..2]` (`0` = пробуждение разрешено, `1` = замаскировано).
   - `0x15463950` (`WAKEUP_STAT`) ← `0`; `0x15463944` (`WAKEUP_INT_EN`) ← `0x0001d0bf` (`RTC_ALARM` b0, `RTC_TICK` b1, `TRTC_ALARM` b2, `TRTC_TICK` b3, `EINT` b4, `EINT_FAR` b5, `RESERVED7` b7, `EXT_PCIE_GEN3_2L/1L0/1L1` b12/14, `USB_REWA` b16 — проверено по `ST:14848, 14854`).
   - `0x15463970` (`WAKEUP2_STAT`) ← `0`; `0x15463964` (`WAKEUP2_INT_EN`) ← `0x000001f0` (`MAILBOX_APM2AP` b4, `MAILBOX_AOCA322AP` b5, `MAILBOX_AOCF12AP` b6, `MAILBOX_AOCP62AP` b7, `MAILBOX_DBGCORE2AP` b8 — `ST:14848, 14858`).

3. **Подсказка и сохранение (`pmucal_system_enter(SYS_SLEEP)`, `GS/drivers/soc/google/cal-if/pmucal_system.c:27-79` [V]):**
   - Опционально (только если кто-то вызвал `pmucal_tcxo_demand(false)`, по умолчанию `tcxo_req == true`): `exynos_acpm_set_rate(ACPM_DVFS_HSI0_TCXO, 0)` (`pmucal_system.c:35-36`). В обычном сценарии **никаких ACPM IPC сообщений при входе в `SYS_SLEEP` не отправляется**.
   - `pmucal_powermode_hint(CPU_INFORM_SLEEP = 4)` → SMC `0x82000504` (`PRIV_REG_OPTION_WRITE = 1`), адрес `0x15460860 + 4 * cpu` (`pmucal_powermode.c:15-20`, `exynos-pd_el3.c:40-49`, `flexpmu_cal_define_zuma.h:10`).
   - `pmucal_rae_save_seq(save_sleep, 559)` (`flexpmu_cal_system_zuma.h:134-694`):
     - **324** `PMUCAL_SAVE_RESTORE` + **12** `PMUCAL_COND_SAVE_RESTORE` (итого **336 активных регистров** в 13 блоках: `CMU_MISC 0x10010000` [59], `CMU_PERIC0 0x10800000` [50], `CMU_PERIC1 0x10c00000` [38], `CMU_HSI2 0x13000000` [52], `CMU_APM 0x15400000` [87], `CMU_TOP 0x26040000` [11], `CMU_MIF0..3 0x27[c-f]00000` [15], `CMU_CPUCL0 0x29c00000` [12], `CMU_CPUCL1 0x29d00000` [6, условие `PMU 0x1504` бит 0 == 1], `CMU_CPUCL2 0x29d80000` [6, условие `PMU 0x1704` бит 0 == 1]).
     - Оставшиеся **223** записи — `PMUCAL_READ` (`DBG_NFO_*`, `need_restore = false`), только чтение для ramdump.
   - `pmucal_rae_handle_seq(enter_sleep, 3)` (`flexpmu_cal_system_zuma.h:129-133`):
     1. `PMU_INTR_GEN 0x15470000 + 0x0200` (`GRP2_INTR_BID_ENABLE`): бит 0 ← `1` (MMIO).
     2. `PMU_INTR_GEN 0x15470000 + 0x010c` (`GRP1_INTR_BID_CLEAR`): очистить бит 0, если поднят в `0x0108` (`GRP1_INTR_BID_UPEND`) (MMIO).
     3. `PMU_ALIVE 0x15460000 + 0x1044` (`CLUSTER0_CPU0_INT_EN`): бит 3 ← `1` (SMC `0x82000504`).

4. **Счётчики `FLEXPMU_DBG` в SRAM ACPM (`GS/drivers/soc/google/acpm/acpm_flexpmu_dbg.c:60-147, 459-468`; `framework.h:304-370` [V]):**
   - В SRAM APM (`0x15700000`, размер `0x58000`, `initdata_base = 0xa000`) заголовок `struct acpm_framework` указывает на массив `struct plugin`, чьи `plugin_ops->buffers` образуют связный список `struct plugin_buffer` (`name[12]`, `address`, `size`, `next`).
   - Буфер с именем `"FLEXPMU_DBG"` состоит из строк по `DATA_LINE = 16` байт (полезная нагрузка со смещения `DATA_IDX = 8`):
     - `DID_SW_FLAG (10)` + `0x0c`: биты `[23:16]` = `mif_req_master` (кто заблокировал выключение MIF);
     - `DID_MIF_ALWAYS_ON (21)` + `0x0c`: флаг принудительного удержания MIF (не обнулять руками!);
     - `DID_AP_COUNT_SLEEP (22)`: `+0x08` = `early_wakeup_count`, `+0x0c` = `apsocdn_count`;
     - `DID_MIF_COUNT_SLEEP (23)`: `+0x0c` = `mifdn_count`.

5. **Пробуждение (`exynos_pm_syscore_resume()`, `GS/drivers/soc/google/exynos-pm.c:237-281` [V]):**
   - В стоке **сначала** выполняется `samsung_pinctrl_resume` (`syscore_resume` в прямом порядке: `postcore_initcall` раньше `arch_initcall`), восстанавливая регистры GPIO пока удержание пинов ещё активно (`GS/drivers/pinctrl/gs/pinctrl-samsung.c:1388-1395, 1471-1477`).
   - Затем `exynos_pm_syscore_resume()` читает `apsocdn_count`, `mifdn_count`, `early_wakeup_count`:
     - **Если `apsocdn_count == apsocdn_count_prev` (раннее пробуждение / отказ TF-A или APM):** выполняется `early_sleep[]` (9 записей, `flexpmu_cal_system_zuma.h:731-741`: сброс `WAKEUP_INT_EN`/`WAKEUP2_INT_EN`, очистка `GRP27`/`GRP31`/`GRP1`/`GRP4`, выключение `GRP2` b0, сброс `CLUSTER0_CPU0_INT_EN` b3 и `SYSTEM_CTRL 0x3a10` b14), восстановление `save_sleep[]`, сброс `CPU_INFORM(cpu) = 0`.
     - **Если `apsocdn_count > apsocdn_count_prev` (настоящий `SYS_SLEEP`):** выполняется `exit_sleep[]` (34 записи, `flexpmu_cal_system_zuma.h:695-730`):
       - сброс `WAKEUP_INT_EN`/`WAKEUP2_INT_EN`, очистка `GRP27`/`GRP31`/`GRP2`, сброс `GRP2` b0 и `CLUSTER0_CPU0_INT_EN` b3;
       - сброс бита 31 `PWRMGMT_BUNDLE_PwrMgmtMode2` (`0x27[c-f]40000 + 0xf240`);
       - включение `BUS_COMPONENT_DRCG_EN = 0xffffffff` в 17 блоках (11 безусловных + 6 условных по статусу PMU `G3D 0x1a84`, `NOCL0..2AB 0x2804..0x2a04`);
       - **6 атомарных записей `PMUCAL_SET_BIT_ATOMIC` в `TOP_OUT` (`0x15460000 + 0x3920 | 0xc000`) с индексами битов `7, 9, 11, 12, 13, 14`** — снятие удержания (pad retention release) с пинов периферии;
       - восстановление 336 регистров `save_sleep[]`.
   - Печатает причину пробуждения по `WAKEUP_STAT` (`0x3950`) и `WAKEUP2_STAT` (`0x3970`) (`exynos-pm.c:106-148`).

### 1.3 Аппаратная карта `EINT_WAKEUP_MASK` на `zumapro` (`GS/drivers/pinctrl/gs/pinctrl-gs.c:415-483` [V])

| Контроллер | Банк | Пины | Аппаратный `eint_num` | Регистр PMU и биты | Важные линии на Pixel 10a (`K/.../zumapro-stallion.dts`) |
|---|---|---:|---:|---|---|
| `ALIVE` (`0x154d0000`) | `gpa0`..`gpa3` | 4, 6, 4, 4 | 0, 4, 10, 14 | `0x3a80` b0..17 | `gpa0-1` NFC chip enable |
| `ALIVE` | `gpa4` | 2 | **18** | `0x3a80` b18..19 | **`gpa4-0` Power (b18)**, `gpa4-1` VolDown (b19) |
| `ALIVE` | `gpa6` | 6 | **20** | `0x3a80` b20..25 | `gpa6-2` VolUp (b22) |
| `ALIVE` | `gpa7` | 8 | **26** | `0x3a80` b26..31, `0x3a84` b0..1 | `gpa7-5` NFC (b31), `gpa7-6` FP (b32) |
| `ALIVE` | `gpa8` | 4 | **34** | `0x3a84` b2..5 | `gpa8-3` USB-C TCPCI (b37) |
| `ALIVE` | `gpa9` | 7 | **38** | `0x3a84` b6..12 | — |
| `ALIVE` | `gpa10` | 5 | **45** | `0x3a84` b13..17 | — |
| `ALIVE` | `gpa11`, `gpa12` | 1, 2 | не WKUP (`EINT_TYPE_GPIO`) | — | — |
| `CUSTOM_ALIVE` (`0x15060000`) | `gpn0`..`gpn9` | 1 × 10 | **`0xC0`..`0xC9`** (≥ 96) | **не попадают в `0x3a80..0x3a88`** | `gpn0-0` touch IRQ, `gpn8-0`/`gpn9-0` BT |
| `FAR_ALIVE` (`0x154e0000`) | `gpa5` | 8 | **50** | `0x3a84` b18..25 | **`gpa5-1` `cp2ap_wakeup` (b51 = `0x3a84` b19)**, `gpa5-4` GNSS, **`gpa5-6` BT host wake (b56 = `0x3a84` b24)** |
| `GSACTRL` (`0x16140000`) | `gps4` | 4 | **`0xFF`** (≥ 96) | **не попадают в `0x3a80..0x3a88`** | — |

---

## 2. Разрыв: что уже есть в нашем ядре, чего нет и как обойтись меньшим

| Подсистема | Что уже есть в `K/` **[V]** | Чего не хватает для `SYS_SLEEP` **[V]** | Можно ли обойтись меньшим / как делаем |
|---|---|---|---|
| **PSCI `SYSTEM_SUSPEND`** | Полностью готов: `psci_suspend_ops` (`K/drivers/firmware/psci/psci.c:530-593`), регистрирует `deep` в `/sys/power/mem_sleep` | Ничего в PSCI; нужен лишь защищённый вход со стороны PMU/syscore | Используем mainline `psci_system_suspend()` 1-в-1 |
| **SMC-интерфейс PMU (`exynos-pmu` / `gs101-pmu`)** | `tensor_sec_reg_write/read/update_bits` с атомарными битами (`offset \| 0xc000`/`0x8000`, `K/drivers/soc/samsung/gs101-pmu.c:430-529`); `PMU_INFORM0 = 1` (`:396`); `sys_insuspend` в `exynos-pmu.c:563-582` | В `zuma_pmu_registers[]` отсутствуют `CPU_INFORM`, `CLUSTER0_CPU0_INT_EN`, `TOP_OUT`, `WAKEUP_*`, `EINT_WAKEUP_MASK*`, `SYSTEM_CTRL`, `EXT_REGULATOR_*_DURATION`, статусы 26 доменов (`-EIO`); нет `CPU_INFORM` cpuhp для `zuma` | **Не нужен `exynos-pmu-if`/`exynos-pd_el3`:** достаточно расширить allow-list в `gs101-pmu.c` (**Патч 0001**) и добавить лёгкий hint-only путь в `exynos-pmu.c` (**Патч 0003**, т.к. `coreXX_on/off` на `zuma` пусты) |
| **PMUCAL + `exynos-pm` + счётчики `FLEXPMU_DBG`** | В `K/` отсутствует; `apm_sram: sram@15700000` есть в `zumapro.dtsi:1753` | Нет `enter_sleep`/`save_sleep`/`exit_sleep`/`early_sleep`, `WAKEUP_INT_EN`, `TOP_OUT` pad release, чтения `FLEXPMU_DBG` | **Не переносим `cal-if`/`pmucal_rae`/`acpm_ipc` целиком (~15 тыс. строк):** берём только автогенерируемые таблицы (`tools/gen-tables.py`) + компактный regmap/MMIO-исполнитель в модуле **`zumapro-sys-sleep.ko`** (~450 строк C), а `FLEXPMU_DBG` читаем напрямую из `apm_sram` |
| **Pinctrl (EINT маски + сохранение банков + pad retention)** | `samsung_pinctrl_suspend/resume` (`SET_LATE_SYSTEM_SLEEP_PM_OPS`, `pinctrl-samsung.c:1357-1461`) уже сохраняет `CON/DAT/PUD/DRV/CON_PDN/PUD_PDN` всех не-ALIVE банков | `zumapro_pin_ctrl[]` не вызывает `.suspend`/`.resume` (`pinctrl-exynos-arm64.c:2565-2630`); `zumapro_wkup_irq_chip` не пишет `0x3a80..0x3a88`; сломана нумерация `eint_num`; NULL-краш в `gs101_pinctrl_suspend` на `gpa11/12`; OOB на `gpn*`/`gps4`; конфликт порядка с `TOP_OUT` | **Патч 0002** (~120 строк) чинит все 4 бага pinctrl и оставляет цифровой фильтр в `s2idle`; **`zumapro-sys-sleep.ko`** откладывает снятие `TOP_OUT` pad retention в `resume_early` (после `samsung_pinctrl_resume`)! + DT-оверлей `pin-con-pdn = PREV` |
| **CMU (тактовые генераторы)** | `clk-zumapro.c` использует `samsung_clk_syscore` для `top`, `hsi2`, `hsi0`, `peric0` (`clk-zumapro.c:247, 339, 742, 842`) | `cmu_apm`, `cmu_misc`, `cmu_peric1`, `cmu_mif0..3`, `cmu_cpucl0..2` и все `QCH_CON_*`/`SHORTSTOP`/`HCHGEN` не покрыты `clk-zumapro.c` | Все 336 критических регистров (включая `CMU_APM`, `MISC`, `PERIC0/1`, `HSI2`, `TOP`, `MIF0..3`, `CPUCL0..2`) сохраняются и восстанавливаются таблицей `zumapro_save_sleep_seq[]` в `zumapro-sys-sleep.ko` |
| **GICv3** | `gic_cpu_pm_notifier` (`K/drivers/irqchip/irq-gic-v3.c:1480-1495`) восстанавливает redistributor и системные регистры CPU-интерфейса при `CPU_PM_EXIT` | **Открытый вопрос для железа [I]:** в mainline `irq-gic-v3.c` нет `syscore_ops` для сохранения Distributor (GICD); на Pixel/Tensor сохранение/восстановление GICD обычно выполняет EL3 TF-A при `PSCI SYSTEM_SUSPEND`, но если GICD теряет SPI-конфигурацию, потребуется GICD save/restore (проверяется на Этапе 3B) | Не пишем лишний код до проверки поведения TF-A на Этапе 3B |
| **UFS (`ufs-exynos`)** | `spm_lvl = 5`, `pinctrl_pm_select_default_state`, `phy_power_off/on` (PMU `0x3ec0`), `exynos_ufs_config_smu`, `exynos_ufs_fmp_resume` (`SMC 0xC2001810`/`0xC2001860`) (`ufs-exynos.c:270, 1898-1918`) | После обесточивания `HSI2` в `SYS_SLEEP` теряются `exynos_ufs_shareability` (`sysreg_ufs + 0x710`) и `HCI_IOP_ACG_DISABLE` (писались только в `drv_init`) | **Патч 0004** (9 строк в `exynos_ufs_resume`) |
| **USI / I2C / UART** | `exynos-usi.c:340` (`resume_noirq`), `samsung_tty.c:2165-2166` (`suspend`/`resume`/`resume_noirq`), `i2c-exynos5` (`resume_noirq`) | Все базовые PM ops уже есть [V] | Проверить восстановление BT UART (`uart18`) и `i2c` после Этапа 3B |
| **Модем S5400 / PCIe** | `cpif` `suspend_noirq`/`resume_noirq`, `pcie-gs201-cp` `sleep_guard` (#232/#258), `cp2ap_wakeup` (`gpa5-1`, SPI 61) | Для `SYS_SLEEP`: `pin-con-pdn = PREV` на 8 линиях `ap2cp` (чтобы отключение PERIC0/1 не сбросило модем); в `pcie-gs201-cp.c` изоляция PHY (`0x3ec4`) и `S2MPU` после обесточивания HSI1 [I] | **Оверлей `zumapro-sys-sleep-pdn.dtso`** задаёт `pin-con-pdn = PREV`; первые тесты `SYS_SLEEP` проводить **без модема**, модем подключать на Этапе 4 |
| **Wi-Fi (`pcie-gs201` + `brcmfmac`)** | Выгружается хуком `omamobile-stallion-wifi` на время сна | `pcie-gs201` не имеет PM ops для полного обесточивания HSI1/HSI2 | На Этапе 3 Wi-Fi выгружен (как и сейчас по умолчанию); возвращать на Этапе 4 |
| **Дисплей (`gs-decon` + `panel-google-tg4c`)** | Работает в `s2idle` при `screen_off=2` (DPU/DISP не обесточиваются) | **`gs-decon.c` не имеет PM ops [V]:** при обесточивании `DPUB`/`DPUF0` в `SYS_SLEEP` регистры DECON/DSIM сбрасываются | На Этапе 3B тест с погашенным экраном / без `gs-decon` (или ожидая тёмный экран после пробуждения при живом SSH); PM ops для `gs-decon` — **Этап 4A** |
| **PMIC S2MPG14 / S2MPG15 (opmodes `follow PWREN`)** | `sec-acpm.c` + `rtc-s5m.c` (RTC-будильник) + `s2mps11.c` (регуляторы, только 11 описанных в DT) | В `s2mps11.c` и `zumapro-stallion.dts` **не программируются opmode-биты `follow PWREN`** для ~30 рельсов SoC (как на стоке): ABL оставляет часть рельсов `always-on` [V] | **Этап 4B:** без opmode `SYS_SLEEP` подтвердит выключение AP+MIF и даст ~30–60 мА, но не 5–20 мА [I] |
| **Power-domains (`exynos-pd`) + cmdline** | `CONFIG_EXYNOS_PM_DOMAINS=y`, но в `zumapro.dtsi` нет узлов `power-domain`, а в `vendor_boot` стоят `clk_ignore_unused pd_ignore_unused` | Без выключения лишних доменов (например `DPUB`/`G3D`/`ISPFE`/`TPU`) APM может блокировать `SYS_SLEEP` или держать лишний ток [I] | Сначала проверяем на Этапе 0 (`zumapro-sys-sleep-probe.ko`), какие из 26 доменов реально `ON` после ABL! |

---

## 3. Поэтапный план переноса (от безопасных к рискованным)

Принцип: **каждый этап проверяется отдельно и имеет мгновенный откат**. Вход в `SYS_SLEEP` по умолчанию **выключен** (`enable=0`, `dry_run=1`, `mem_sleep=s2idle`).

| Этап | Что меняется | Перепрошивка? | Риск «не проснулся» | Цель и ожидаемый результат |
|---|---|---|---|---|
| **Этап 0 (Read-only зонд)** | Загрузка [`zumapro-sys-sleep-probe.ko`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/out/zumapro-sys-sleep-probe.ko) на текущем ядре (сначала по умолчанию, затем с `probe_cmu=1`). Ноль записей в железо. | **Нет** (`insmod`/`rmmod`) | **Нулевой** (только чтение ALIVE/SRAM; при `probe_cmu=1` — только домены со статусом `ON`) | Увидеть на живом 10a: какие из 26 доменов `ON`/`OFF`, найден ли `FLEXPMU_DBG` в SRAM, совпадают ли `EXT_REGULATOR_*_DURATION`/`TCXO_DURATION`/`DRCG`/`PwrMgmtMode2` с `pmucal_lpm_init`, какие биты стоят в `EINT_WAKEUP_MASK`. Зафиксировать базовый ток в `s2idle` без кабеля. |
| **Этап 1A (PMU allow-list + Pinctrl EINT маски, тест в `s2idle`)** | Патчи `0001` + `0002` в `Image` (`boot_b`). Тест строго в **`s2idle`** (не `deep`!). | `boot_b` | **Низкий** (цифровой фильтр в `s2idle` не меняется, `deep` не трогается) | Все `PMU` регистры открыты в regmap (`zumapro-sys-sleep-probe` показывает `OK` вместо `BLOCKED`). После 1 цикла `s2idle` в `0x3a80..0x3a88` прописана корректная маска EINT (в частности, бит 18 = `gpa4-0` Power = `0`, а при модеме бит 51 = `gpa5-1` = `0`). 10/10 снов `s2idle` без регрессий. |
| **Этап 1B (Opt-in `CPU_INFORM` для C2, тест в `s2idle`)** | Патч `0003` (`exynos_pmu.zuma_cpu_hint=0` по умолчанию). Включать в runtime (`echo 1 > .../zuma_cpu_hint`) только при проверке C2-в-s2idle (шаг 4 из `sleep-modem/REPORT.md`). | `boot_b` (вместе с 1A) | **Средний** (при `zuma_cpu_hint=1` и снятом C2-хуке возможен баг 9a; при `0` риск нулевой) | Проверить, убирает ли пара «`EINT_WAKEUP_MASK` (0002) + `CPU_INFORM` (0003)» тихое непробуждение C2 внутри `s2idle`. Откат: `echo 0` без перепрошивки. |
| **Этап 2 (UFS IOCC/ACG + DT-оверлей PDN и `pmu_intr_gen`)** | Патч `0004` + оверлей [`zumapro-sys-sleep-pdn.dtbo`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/out/zumapro-sys-sleep-pdn.dtbo) в `vendor_kernel_boot_b`. Тест в **`s2idle`** (10 циклов). | `boot_b` + `vendor_kernel_boot_b` | **Низкий** (в `s2idle` `pin-con-pdn` не активируется, UFS restore идемпотентен) | Проверить, что UFS и все пины чисто переживают 10 циклов `s2idle` с новым DTB и патчем `0004`. |
| **Этап 3A (`zumapro-sys-sleep.ko` в режиме `enable=0` и `dry_run=1`)** | Загрузить [`zumapro-sys-sleep.ko`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/out/zumapro-sys-sleep.ko) (по умолчанию `enable=0, dry_run=1`). Проверить: (1) `s2idle` работает штатно; (2) `deep` при `enable=0` отвергается `-EPERM`; (3) `deep` при `enable=1, dry_run=1` сохраняет все 336 регистров CMU без зависания шины и чисто прерывается `-ECANCELED` ДО `PSCI SYSTEM_SUSPEND`. | **Нет** (`insmod`) | **Низкий–средний** (читает все 336 регистров `save_sleep[]` из 13 блоков CMU; если какой-то блок не затактирован, может зависнуть на чтении — до вызова PSCI!) | Гарантированно убедиться, что все 336 адресов `save_sleep[]` читаются без SError/bus hang, `FLEXPMU_DBG` читается, `pmureg_ready=1`, а путь отказа `syscore_suspend` возвращает систему в живое состояние. |
| **Этап 3B (Первый живой `SYS_SLEEP`, строго без модема/Wi-Fi, на 45 с по RTC)** | **Обязательно до начала:** `slot-successful:b` или 3 попытки слота B, `console_suspend=N`, без `brcmfmac`/`cpif`, желательно выгрузить `gs-decon` или быть готовым к тёмному экрану. Включить `enable=1, dry_run=0`, узкую маску (`wakeup_int_en0=0x31` = RTC+EINT+EINT_FAR, `wakeup_int_en1=0x10` = APM2AP), `rtcwake -m no -s 45`, `echo deep > mem_sleep && echo mem > state`. | **Нет** (`insmod` + sysfs) | **ВЫСОКИЙ** (главная точка возможного непробуждения: TF-A/APM, GICD, DPU, UFS, pinctrl) | Получить `apsocdn_cnt +1`, `mifdn_cnt +1`, `wakeup_stat` с `RTC_ALARM` (или `EINT` от Power), живой SSH и живой UFS (`ufs_err=0, ext4_err=0`). Затем замерить ток батареи на 15 мин без кабеля. Откат: перезагрузка (модуль не загружен, `mem_sleep=s2idle`). |
| **Этап 4 (Доводка до 5–20 мА и повседневного сна)** | 4A: PM ops для `gs-decon`/`panel-google-tg4c` (восстановление экрана после DPU off). 4B: `follow PWREN` opmodes для S2MPG14/S2MPG15. 4C: выключение неиспользуемых доменов (`pd-*`) и снятие `pd_ignore_unused`/`clk_ignore_unused`. 4D: возврат Wi-Fi и модема S5400 (с проверкой `S2MPU CTRL0` и пробуждения от звонка/SMS). | `boot_b` + `vendor_kernel_boot_b` (+ `vendor_boot_b` для 4C) | **Средний–высокий** (по одному компоненту за раз) | Рабочий экран, Wi-Fi и модем после `SYS_SLEEP`; падение тока до целевых ~5–20 мА [I]. |

---

## 4. Реализованный код и проверка сборки

Все файлы лежат в `/home/delarun/Projects/LinuxOnPixel/deep-sleep/`. Сборка и проверка выполняются единым скриптом [`deep-sleep/build.sh`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/build.sh) тулчейном `clang-r596125` (`ARCH=arm64 LLVM=1 W=1`) против готовой сборки `O/` (`out-stallion`) без изменения `K/`.

| Файл | Назначение и происхождение (GPL-2.0) | Результат проверки `build.sh` **[V]** |
|---|---|---|
| [`modules/sys-sleep-probe/zumapro-sys-sleep-probe.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/sys-sleep-probe/zumapro-sys-sleep-probe.c), [`Kbuild`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/sys-sleep-probe/Kbuild) → `out/zumapro-sys-sleep-probe.ko` | **Этап 0.** Read-only зонд PMU, 26 доменов питания, `PMU_INTR_GEN`, `FLEXPMU_DBG` в SRAM ACPM, `EINT_WAKEUP_MASK` (с декодером пинов `zumapro`), проверка allow-list regmap и (при `probe_cmu=1`) сверка CMU/MIF/DRCG с `pmucal_lpm_init`. | Собран `LLVM=1 W=1`, **0 предупреждений**; `vermagic: 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89 SMP preempt mod_unload aarch64`; sha256 `624e9bab…608f` |
| [`tools/gen-tables.py`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/tools/gen-tables.py) → [`modules/zumapro-sys-sleep/zumapro-sys-sleep-tables.h`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep-tables.h) | Автогенератор таблиц из `GS/.../flexpmu_cal_system_zuma.h` и `flexpmu_cal_local_zuma.h`: `enter_sleep` (3), `save_sleep` (336 активных, без 223 `PMUCAL_READ`), `exit_sleep` (28 + 6 бит `TOP_OUT`), `early_sleep` (9), `lpm_init` (99, все не-always-on домены переведены в `COND_WRITE` по PMU `*_STATUS`), `ws-name` из `ST:14854-14860`. | `py_compile` OK; генерация воспроизводима без ошибок |
| [`modules/zumapro-sys-sleep/zumapro-sys-sleep.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c), [`Kbuild`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/Kbuild) → `out/zumapro-sys-sleep.ko` | **Этап 3.** Полный syscore/PMUCAL движок `SYS_SLEEP` (API `register_syscore` ядра 7.3) поверх `exynos_get_pmu_regmap()`, с `enable=0`, `dry_run=1`, отложенным `TOP_OUT` pad release в `resume_early` (после `samsung_pinctrl_resume`), чтением `FLEXPMU_DBG` и debugfs `/sys/kernel/debug/zumapro-sys-sleep/status`. | Собран `LLVM=1 W=1`, **0 предупреждений**; `vermagic` совпадает; все 6 внешних символов проверены в `O/Module.symvers`; sha256 `77116187…be90` |
| [`patches/0001-soc-samsung-gs101-pmu-expose-zuma-SYS_SLEEP-and-stat.patch`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0001-soc-samsung-gs101-pmu-expose-zuma-SYS_SLEEP-and-stat.patch) | **Этап 1A.** Открывает все проверенные регистры `SYS_SLEEP`/`SICD`/`CPU_INFORM`/`TOP_OUT`/`WAKEUP_*`/`EINT_WAKEUP_MASK`/`DURATION` и 26 RO-статусов доменов в `zuma_pmu_registers[]` (`gs101-pmu.c`). | `git apply --check` OK; компиляция `gs101-pmu.c` с флагами `.o.cmd` без предупреждений |
| [`patches/0002-pinctrl-samsung-zumapro-wire-hardware-eint_num-wake-.patch`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0002-pinctrl-samsung-zumapro-wire-hardware-eint_num-wake-.patch) | **Этап 1A.** Копирует `bdata->eint_num`, задаёт точную карту `zumapro` (`pinctrl-gs.c`), добавляет защиту от OOB (`bit >= 96`) и NULL (`!save \|\| !bank->irq_chip`), сохраняет цифровой фильтр в `s2idle`, включает запись `0x3a80..0x3a88` и `.suspend`/`.resume` на всех не-GSA контроллерах `zumapro`. | `git apply --check` OK; компиляция `pinctrl-samsung.c`, `pinctrl-exynos.c`, `pinctrl-exynos-arm64.c` без предупреждений |
| [`patches/0003-soc-samsung-exynos-pmu-add-zuma-CPU_INFORM-cpuhp-and.patch`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0003-soc-samsung-exynos-pmu-add-zuma-CPU_INFORM-cpuhp-and.patch) | **Этап 1B.** Hint-only `CPU_INFORM` cpuhp/cpuidle для `zuma`/`zumapro` (`pmu_cpuhp_hint_only`), выключен по умолчанию параметром `exynos_pmu.zuma_cpu_hint=0` (переключается на лету в sysfs), с уважением `sys_insuspend`. | `git apply --check` OK (и отдельно, и поверх `0001`); компиляция `exynos-pmu.c` и `gs101-pmu.c` без предупреждений |
| [`patches/0004-scsi-ufs-exynos-restore-IOCC-shareability-and-ACG-on.patch`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0004-scsi-ufs-exynos-restore-IOCC-shareability-and-ACG-on.patch) | **Этап 2.** Восстанавливает `exynos_ufs_shareability()` (`sysreg_ufs + 0x710`) и `HCI_IOP_ACG_DISABLE` в `exynos_ufs_resume()` при выходе из `link-off`. | `git apply --check` OK; компиляция `ufs-exynos.c` без предупреждений |
| [`overlays/zumapro-sys-sleep-pdn.dtso`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/overlays/zumapro-sys-sleep-pdn.dtso) → `out/zumapro-sys-sleep-pdn.dtbo` | **Этап 2.** Добавляет `pmu_intr_gen: syscon@15470000` и `pin-con-pdn = PREV` для BT `ble-dbo` (`gpp24-3`) и 8 линий `ap2cp` модема (заменяет `sleep-modem/overlays/modem-pdn-pins.dtso`, не применять оба одновременно). | `cpp` + `dtc -@` + `fdtoverlay` на копию `stallion-overlaid.dtb` OK; узлы проверены в декомпилированном `.dts`; sha256 `7ae2d02b…7188` |
| [`tools/sys-sleep-check.sh`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/tools/sys-sleep-check.sh) | Скрипт пошаговых проверок на телефоне (`--stage 0`, `1`, `3-dryrun`, `3-live`): проверяет корень != NBD, `spm_lvl=5`, ток батареи, `suspend_stats`, `FLEXPMU_DBG`, здоровье UFS/ext4/oops. | `bash -n` OK |

---

## 5. Проверки на телефоне

### Обязательные правила безопасности для всех этапов
- **Хранилище и второй слот Android:** корень Linux лежит на `dm-linear` (`/dev/mapper/linuxroot`) поверх UFS-раздела `userdata`, с тем же UFS работает Android в слоте A. **Ни один этап не пишет в разделы UFS, кроме штатных образов слота B (`boot_b`, `vendor_kernel_boot_b`) через fastboot и логов в `/var/log/linuxonpixel/`.** Перед любым тестом проверять `findmnt -n -o SOURCE /` (строго `/dev/mapper/linuxroot`, никогда `/dev/nbd*`) и `spm_lvl == 5`.
- **Счётчик попыток слота B:** пока слот B не помечен `slot-successful:b=yes`, каждый принудительный сброс кнопками тратит **одну из 3 попыток** ABL; на 0 ABL загрузит Android со слота A (что перепишет NV и рискует тронуть `userdata`). Перед этапами 1–3 в fastboot проверить `fastboot getvar slot-retry-count:b`; если < 3, восстановить `fastboot --set-active=b`. После любого зависания перед следующим тестом снова `fastboot --set-active=b` и первым делом снять `/sys/fs/pstore/console-ramoops-0` (или сырую область ramoops `0xfd3ff000`, 4 МиБ, если заголовок побился).
- **Принудительный сброс и восстановление:** сначала одно короткое нажатие Power + 10 с ожидания. Если тишина — держать Power ~30–40 с (или Power + Vol+ ~20–30 с) → вход в fastboot (Vol−) → `fastboot --set-active=b` (или откат `boot_b`/`vendor_kernel_boot_b` на эталонные образы).
- **Поток журнала на ПК:** держать в отдельном терминале `ssh phone 'journalctl -kf -o short-monotonic' | tee deep-sleep-$(date +%Y%m%d-%H%M).log`.

### Этап 0 — Read-only зонд на текущем ядре (без перепрошивки)

```sh
# С ПК: скопировать модуль и скрипт в /run (только в ОЗУ)
scp deep-sleep/out/zumapro-sys-sleep-probe.ko deep-sleep/tools/sys-sleep-check.sh phone:/run/

# На телефоне (первый прогон — только ALIVE + PMU_INTR_GEN + ACPM SRAM):
insmod /run/zumapro-sys-sleep-probe.ko
bash /run/sys-sleep-check.sh --stage 0

# Второй прогон — добавить чтение always-on и ON CMU/MIF/SYSREG регистров:
rmmod zumapro-sys-sleep-probe
insmod /run/zumapro-sys-sleep-probe.ko probe_cmu=1
cat /sys/kernel/debug/zumapro-sys-sleep-probe/report
rmmod zumapro-sys-sleep-probe
```

- **Ожидаемый вывод:** `INFORM0=0x1`, `CPU_INFORM0..7=0x0`, `FLEXPMU_DBG=FOUND`, видны `apsocdn_cnt`/`mifdn_cnt` (вероятно `0` после загрузки Linux), список 26 доменов питания (`ON`/`OFF`), на текущем ядре в секции 1 `CPU_INFORM0`..`EXT_REG_MIF_DUR` покажут `BLOCKED (-5)` (ожидаемо до Патча 0001). В секции 2 и 6 будет видно, какие из `EXT_REG_*_DURATION`, `TCXO_DURATION`, `PwrMgmtMode2`, `DRCG` уже совпадают (`MATCH`) с `pmucal_lpm_init`, а какие отличаются (`DIFF`).
- **Замер базового тока (без кабеля, 15 мин в `s2idle`):** записать `current_now` (мкА) и `charge_now`/`voltage_now` из `/sys/class/power_supply/*battery*/` до и после 15-минутного `s2idle` (или усреднять `current_now` через `rtcwake -m no -s 900` + `systemctl suspend` без кабеля).
- **Признак остановки:** SError / зависание на `probe_cmu=1` (значит один из `always-on` блоков на самом деле не затактирован — смотреть последнюю строку в `dmesg`/pstore). Если `FLEXPMU_DBG NOT_FOUND` — сохранить сырые 64 байта `acpm_fw_hdr` для уточнения смещения буфера.
- **Восстановление:** `rmmod zumapro-sys-sleep-probe` (или перезагрузка, если завис `probe_cmu=1`).

### Этап 1A + 1B + 2 — Сборка `boot_b` / `vendor_kernel_boot_b` и проверка в `s2idle`

Применить патчи `0001..0004` к рабочей сборочной копии ядра, собрать `Image` (`boot_b`), собрать `vendor_kernel_boot_b` с оверлеем `zumapro-sys-sleep-pdn.dtbo` (по схеме `cpuidle/make-vkb.sh`, не объединяя с `sleep-modem/overlays/modem-pdn-pins.dtbo`), прошить слот B.

```sh
# Проверка Этапа 1A + 2 в s2idle (модем выключен, Wi-Fi по штатному хуку):
insmod /run/zumapro-sys-sleep-probe.ko
bash /run/sys-sleep-check.sh --stage 1 --sec 45
# Ожидается: в секции 1 все регистры PMU = OK; после s2idle в EINT_WAKEUP_MASK
# размаскирован gpa4-0 (b18, Power), suspend_stats/success +1, ufs_err=0, ext4_err=0, oops=0.

# Опционально (Этап 1B, только отдельно от остальных тестов!):
# Проверить runtime-включение CPU_INFORM hints (по умолчанию 0):
cat /sys/module/exynos_pmu/parameters/zuma_cpu_hint     # N
echo 1 > /sys/module/exynos_pmu/parameters/zuma_cpu_hint
# Далее серия 10 снов s2idle (сначала с C2-хуком, потом без него — по плану sleep/REPORT.md)
# Откат: echo 0 > /sys/module/exynos_pmu/parameters/zuma_cpu_hint
```

- **Признак остановки:** любой `oops`/NULL-deref в `pinctrl`, `ufs_err > 0`, `ext4_err > 0`, непробуждение в `s2idle`.
- **Восстановление:** прошить прежние `boot_b` и `vendor_kernel_boot_b` через fastboot.

### Этап 3A — `zumapro-sys-sleep.ko` в режиме `enable=0` и `dry_run=1` (без входа в PSCI)

```sh
scp deep-sleep/out/zumapro-sys-sleep.ko phone:/run/
# На телефоне (после успешного Этапа 2):
insmod /run/zumapro-sys-sleep.ko
cat /sys/kernel/debug/zumapro-sys-sleep/status
# Ожидается: enable=0 dry_run=1 pmureg_ready=1 flexpmu_dbg=FOUND

# 1. Проверить, что enable=0 безопасно блокирует случайный deep:
echo deep > /sys/power/mem_sleep
echo mem > /sys/power/state || true     # должно вернуть EPERM ("Operation not permitted")
echo s2idle > /sys/power/mem_sleep
grep deep_blocked /sys/kernel/debug/zumapro-sys-sleep/status   # deep_blocked=1

# 2. Проверить dry_run=1 (читает все 336 регистров save_sleep и чисто отменяет сон):
bash /run/sys-sleep-check.sh --stage 3-dryrun
```

- **Ожидаемый вывод:** в `dmesg` строка `zumapro-sys-sleep: dry_run: cpu0 saved 336/336 CMU regs ... aborting before PSCI SYSTEM_SUSPEND`; в `status` `dry_run=1`; система остаётся полностью живой, `ufs_err=0`, `ext4_err=0`.
- **Признак остановки:** зависание или SError при чтении одного из 336 регистров `save_sleep[]` (смотреть, какой именно индекс/адрес в `dmesg`/ramoops — значит соответствующий CMU не затактирован и его надо перевести в `COND_SAVE_RESTORE`).
- **Восстановление:** `rmmod zumapro-sys-sleep`.

### Этап 3B — Первый живой вход в `SYS_SLEEP` (высокий риск, строго под наблюдением)

```sh
# Предусловия: slot-retry-count:b == 3, модем НЕ запускался, Wi-Fi выгружен (rmmod brcmfmac_wcc brcmfmac),
# экран погашен (лучше без активного вывода DRM; при возможности rmmod gs_decon для первого теста).
# Сначала узкая маска пробуждения: только RTC_ALARM(b0) + EINT(b4) + EINT_FAR(b5) = 0x31,
# и MAILBOX_APM2AP(b4) = 0x10:
echo 0x31 > /sys/module/zumapro_sys_sleep/parameters/wakeup_int_en0
echo 0x10 > /sys/module/zumapro_sys_sleep/parameters/wakeup_int_en1

# Запуск отвязанно (USB SSH порвётся на время сна!):
systemd-run --unit=sys-sleep-live bash /run/sys-sleep-check.sh --stage 3-live --sec 45
```

- **Ожидаемый вывод (после пробуждения через ~45 с, SSH возвращается):**
  - В `dmesg`: `entering SYS_SLEEP on cpu0`, затем **`SYS_SLEEP wake! apdn=...( +1 ) mifdn=...( +1 )`**, `released TOP_OUT pad retention in resume_early (after pinctrl)`, `wake0[0]: RTC_ALARM`, `ufs_err=0 ext4_err=0 oops=0`.
  - Допустимый промежуточный результат: **`SYS_SLEEP early wakeup!`** (`apdn_delta=0`) — это ценнейший диагностический сигнал! Он означает, что система жива и проснулась через `early_sleep[]`, а TF-A/APM отказали во входе (смотреть `mif_req`, активные `ON` домены питания из Этапа 0 и пробуждающие прерывания). Если `mifdn_delta == 0`, но `apdn_delta == 1`, значит AP уснул, а MIF удержал мастер `mif_req` (например AoC или USB).
- **Замер тока (только после 5 чистых пробуждений на кабеле):** на батарее без кабеля, 15-минутный `SYS_SLEEP` с записью `/sys/class/power_supply/*battery*/{current_now,charge_now,voltage_now}` до и после; считать средний ток `Δcharge_now / Δt` (т.к. `current_now` сразу после пробуждения уже показывает ток проснувшегося AP!).
- **Признак остановки:** нет пробуждения 2 мин (кнопки → fastboot → `--set-active=b` → снять `console-ramoops-0`); `ufs_err > 0` / `ext4_err > 0` (`echo b > /proc/sysrq-trigger`); `oops`.
- **Восстановление:** обычная перезагрузка (`zumapro-sys-sleep.ko` не в автозагрузке, `mem_sleep` снова `s2idle`).

---

## 6. Честная оценка

### Сколько удалось сделать кодом
- **Ядро входа/выхода `SYS_SLEEP` (AP-сторона) реализовано ~80–85% кодом [V]:**
  - Полностью готовы и собраны `W=1`: read-only зонд (Этап 0), расширение PMU regmap (Патч 0001), починка pinctrl `eint_num`/масок/NULL/OOB/suspend-resume (Патч 0002), opt-in `CPU_INFORM` для `zuma`/`zumapro` (Патч 0003), UFS IOCC/ACG restore (Патч 0004), DT-оверлей `pmu_intr_gen` + `pin-con-pdn` (Этап 2) и полный табличный движок `zumapro-sys-sleep.ko` со всеми 336 сохраняемыми регистрами, `enter_sleep`/`exit_sleep`/`early_sleep`, отложенным `TOP_OUT` pad release и чтением `FLEXPMU_DBG` (Этап 3).
- **До полного «андроидного» сна с 5–20 мА, экраном, Wi-Fi и модемом — это ~50–60% всей задачи [I]:** оставшаяся часть — это системная интеграция периферии вокруг `SYS_SLEEP` (Этап 4: PM ops для `gs-decon` + `panel-google-tg4c`, программирование `follow PWREN` opmodes для ~30 рельсов S2MPG14/S2MPG15, домены питания `exynos-pd` + снятие `pd_ignore_unused`/`clk_ignore_unused`, восстановление Wi-Fi PCIe и модема S5400 с проверкой `S2MPU`).

### Где наибольшая вероятность, что телефон не проснётся (по убыванию риска)
1. **Незакрытые домены питания (`DPUB`/`DPUF0`/`G3D`/`HSI0`) при `pd_ignore_unused` [I]:** на Pixel 7 Pro в сторонних тестах активный домен дисплея `DPU` при выключении рельсов по `PWREN` приводил к зависанию при пробуждении (`upstream/omamobile/device/cheetah/SUSPEND-PLAN.md:273`). Если на `zumapro` ABL оставил `DPUB`/`DPUF0` или другие домены `ON`, APM может либо отказаться входить (`early_wakeup`), либо зависнуть на секвенсоре `soc_sequencer_sleep_up`. **Этап 0 покажет список `ON`-доменов до первого риска.**
2. **Восстановление GICv3 Distributor (GICD) после полного выключения `MISC`/`TOP` [I]:** в mainline `irq-gic-v3.c` есть только `gic_cpu_pm_notifier` (redistributor/CPU interface), а `syscore` для GICD нет. Если TF-A на `zumapro` сохраняет/восстанавливает GICD сам — всё пройдёт чисто; если нет — после выхода из `SYS_SLEEP` перестанут приходить SPI-прерывания (UFS, PMIC, USB) и система зависнет на первом I/O.
3. **Зависание на одном из 336 регистров `save_sleep[]` или на `pmucal_lpm_init` [I]:** если один из CMU-блоков (`CMU_MISC`, `CMU_PERIC1`, `CMU_MIF0..3`) не затактирован или защищён TZPC/EL3, чтение даст SError/bus hang. **Этап 3A (`dry_run=1`) ловит это до вызова `PSCI SYSTEM_SUSPEND`.**
4. **S2MPU `CTRL0` для UFS (`HSI2`) и PCIe (`HSI1`) [I]:** после обесточивания `HSI2` в `SYS_SLEEP` регистры S2MPU могут сброситься в режим блокировки DMA (как отмечалось для gs201 в `cheetah/SUSPEND-PLAN.md:330`), что даст зависание DMA UFS на `resume` (может выглядеть как `link startup failed` / `I/O error`).
5. **Окно освобождения `TOP_OUT` pad retention (`0x3920`) [I]:** мы перенесли его в `resume_early` после `samsung_pinctrl_resume()`, чтобы не сдёрнуть выходы. Однако если какой-то драйвер на `resume_noirq` (`exynos-usi`, `s3c24xx_serial`) требует уже снятого удержания пинов до `resume_early`, ему может понадобиться `defer_pad_release=0` (предусмотрено параметром модуля для быстрой проверки!).

### Чего принципиально нельзя узнать без железа
- Жив ли и по какому смещению в SRAM APM (`0x15700000`) лежит буфер `FLEXPMU_DBG` в конкретной прошивке ABL/ACPM нашего Pixel 10a (`CP3A`/`CP4A`).
- Какие из 26 доменов питания ABL оставляет включёнными при загрузке Linux и совпадают ли `EXT_REGULATOR_*_DURATION`/`TCXO_DURATION`/`PwrMgmtMode2`/`DRCG` с таблицей `pmucal_lpm_init` (узнаем на безопасном Этапе 0).
- Примет ли EL3 TF-A на Pixel 10a вызов `PSCI SYSTEM_SUSPEND` при текущей конфигурации `MIF_ALWAYS_ON` и включённых доменах питания, или вернёт `early_wakeup` / повиснет.
- Сохраняет ли EL3 TF-A регистры GICv3 Distributor и S2MPU `HSI2` через `SYS_SLEEP`.
- Какое реальное потребление даст `SYS_SLEEP` без программирования opmode `follow PWREN` на S2MPG14/S2MPG15 (ориентир 30–60 мА против 5–20 мА с opmode [I]) и держит ли AoC MIF от засыпания (`mif_req`).
- Работает ли пробуждение кнопкой Power (`gpa4-0`, b18) и `cp2ap_wakeup` (`gpa5-1`, b51) по `EINT_WAKEUP_MASK` в железе `zumapro` (в т.ч. снимает ли связка Патчей `0002` + `0003` зависание C2 внутри `s2idle`).


---

## 7. Разбор первого живого входа в `SYS_SLEEP` (21.12.2026) и диагностика, переживающая сброс

### 7.1 Почему `/sys/fs/pstore/console-ramoops-0` оказался пустым (и почему обнулились регистры)

Проверено непосредственно по логу [`phone/3b-first/console-ramoops-0`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b-first/console-ramoops-0), `.config` (`O/.config`) и DT `K/arch/arm64/boot/dts/exynos/google/zumapro-reserved-memory.dtsi` **[V]**:

1. **Настройка `ramoops` в ядре и DT исправна [V]:**
   - `O/.config`: `CONFIG_PSTORE=y`, `CONFIG_PSTORE_RAM=y`, `CONFIG_PSTORE_CONSOLE=y`, `CONFIG_PSTORE_PMSG=y`.
   - `zumapro-reserved-memory.dtsi:184-190`: `ramoops@fd3ff000`, размер `0x400000` (4 МиБ = `console-size 0x200000` + `pmsg-size 0x200000`, `no-map`) — **1-в-1 совпадает** со стоком (`ST:1317-1322`).
2. **Причина потери логов — не баг pstore, а аппаратный `PO_RESET` (`MASTER DISCONNECT`) от удержания кнопки Power [V]:**
   - В [`phone/3b-first/console-ramoops-0:131-135`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b-first/console-ramoops-0#L131-L135):
     - `RST_STAT: 0x180000 - PIN_RESET | PO_RESET`
     - `GSA_RESET_STATUS: 0x1 - GSA_PINRESET`
     - `Reboot reason: 0xcccc - Long Press Power Key Reboot (MASTER DISCONNECT)`
   - В строках 17–18 и 242 того же файла ABL сообщает: `[E] [LNXDBG] magic_number must be 0xcceeddff but 0x00000000` и `[E] [PSTORE] unable to get a real pram. create a dummy pram buffer`, после чего пишет заглушку `/* No kernel logs */` + собственный лог загрузчика в `0xfd3ff000`.
   - Удержание Power (~10–15 с) на Tensor G4/S2MPG14 вызывает `MASTER DISCONNECT` — полное снятие питания с **DRAM**, **`PMU_ALIVE`** и **APM SRAM**, поэтому одновременно стираются `ramoops@fd3ff000`, `debug_kinfo@fd3fe000`, `INFORM*`/`SYSIP_DAT*`, `WAKEUP_STAT`, `CPU_INFORM*` и `FLEXPMU_DBG`.
   - По комментарию `zumapro-reserved-memory.dtsi:180-182` и опыту на `tegu` (тот же чип `zumapro`, `upstream/omamobile/device/tegu/SLEEP-PLAN.md:29-31, 559-560`) **[V]**: **`ramoops` (и вся DRAM) НЕ переживает сброс кнопкой Power (`PO_RESET`), но переживает тёплый сброс сторожевым таймером (`WDT_RESET`)**.
   - **Где искать сырой буфер:** при `PO_RESET` сырого буфера прошлой загрузки в DRAM нет физически (питание памяти снималось). При тёплом `WDT_RESET` журнал ядра сохраняется штатно в `/sys/fs/pstore/console-ramoops-0` (физически `0xfd3ff000`, первые ~10–15 КиБ занимает префикс ABL, затем кольцевой буфер `ramoops_console`).

### 7.2 Реализованный механизм диагностики, переживающий тёплый сброс

Чтобы **никогда больше не гадать вслепую**, в [`modules/zumapro-sys-sleep/zumapro-sys-sleep.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c) реализована связка из двух независимых механизмов:

1. **Некешируемый буфер хлебных крошек в `debug-tail@fd7ff000` (`+0x800`, 2 КиБ) [V]:**
   - Почему **не** `PMU_INFORM*` / `SYSIP_DAT*`: (а) ни один из них всё равно не переживает `PO_RESET` (`MASTER DISCONNECT`); (б) `PMU_ALIVE` закрыт EL3 (лишние смещения дают `-EIO`/SMC `-22`); (в) `INFORM0` занят C2-флагом, `SYSIP_DAT0` — режимом перезагрузки, `SYSIP_DAT1..2` — загрузчиком/ramdump (`K/drivers/soc/samsung/gs101-pmu.c:28`).
   - Почему `debug-tail@fd7ff000` (`zumapro-reserved-memory.dtsi:193-196`, 4 КиБ `no-map` сразу после `ramoops`, не трогается ни ABL, ни ядром): отображается через `ioremap(0xfd7ff000, 0x1000)` (память `Device-nGnRnE`), каждая запись `writel()` + `wmb()` уходит прямо в DRAM без кэша, без SMC и безопасно при выключенных IRQ и одном активном ядре.
   - Записывается структура `struct zss_trace_rec` (magic `"ZSS1"`, номер цикла, `stage` 0x10..0x3f/0xe0..0xe2, точный индекс `substep` каждого шага `save_sleep`/`enter_sleep`/`early_sleep`/`exit_sleep`/`restore_sleep`, снимки `FLEXPMU_DBG` до и после, `WAKEUP_STAT`, `EINT_WAKEUP_MASK` и кольцевой буфер последних 16 переходов `ring[16]`).
   - При загрузке модуля (`insmod`) запись читается (не затираясь до следующего сна) и печатается в `dmesg` строками `zumapro-sys-sleep: last progress: ...` и `last progress ring[...]: ...`, а также отображается в `/sys/kernel/debug/zumapro-sys-sleep/status` (`prev_trace` / `cur_trace`).
2. **Аппаратный сторожевой таймер Кластера 0 (`watchdog_cl0 @ 0x10060000`) в окне `PSCI SYSTEM_SUSPEND` (параметр `wdt_timeout=0..80` с, по умолчанию `0`) [V]:**
   - Проверено по `K/drivers/watchdog/s3c2410_wdt.c:32-54, 355-366, 925-955` и `zumapro.dtsi:201-204, 633-642`: `s3c2410wdt_suspend()` НЕ выключает тактирование `watchdog_cl0`, а лишь останавливает `WTCON` и сбрасывает биты маршрутизации в PMU (`0x1244` бит 2 и `0x1220` бит 4 — оба **уже открыты** в `zuma_pmu_registers[]`). При `oscclk = 24,576 МГц`, `prescale = 255`, `DIV128` частота счёта ровно `750 Гц` (16-битный максимум 87,38 с → ограничено `80 с`).
   - `zss_wdt_arm()` взводит `watchdog_cl0` в конце `zss_syscore_suspend()` (перед `SUSP_TO_PSCI = 0x1f`), а `zss_wdt_disarm()` гасит его **первой строкой** `zss_syscore_resume()` (сразу после метки `RES_ENTRY = 0x20`).
   - **Двойная диагностическая ценность:**
     - **Если `WDT` сработал** (телефон сам перезагрузился через `wdt_timeout` с) → `BLK_MISC` **оставался под питанием** (зависание до выключения AP, внутри TF-A/APM, либо на выходе), а тёплый `WDT_RESET` **сохраняет и `console-ramoops-0`, и `prev_trace` в `debug-tail@fd7ff000`** с точным кодом `stage:substep`!
     - **Если `WDT` НЕ сработал** (тишина дольше `wdt_timeout + 15 с`, пришлось держать Power) → **`BLK_MISC` действительно обесточился**, т.е. чип **реально вошёл в `SYS_SLEEP`**, но не смог проснуться по RTC/кнопке (проблема в маске пробуждения / `TCXO_DURATION` / `soc_sequencer_sleep_up`).

### 7.3 Пересмотр последовательности входа и вероятных точек зависания

С учётом показаний [`phone/probe-report-20261221-default.txt`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/probe-report-20261221-default.txt) и лога [`phone/3b-first/script.log`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b-first/script.log):

1. **Главный подозреваемый №1 — `TCXO_DURATION = 0` (`apply_lpm_init = 0` в первом тесте) [V + I]:**
   - В `probe-report-20261221-default.txt:56` зафиксировано: `TCXO_DURATION +0x3cc8 = 0x00000000 [expected 0x0000066c & 0x000fffff -> DIFF]` [V].
   - В стоке `pmucal_system_init()` (`GS/drivers/soc/google/cal-if/pmucal_system.c:282`) **всегда** выполняет `pmucal_lpm_init[]` (99 записей: `TCXO_DURATION = 0x66c` ≈ 50 мс, `EARLY_WAKEUP_*`, `HCHGEN_CLKMUX`, `SHORTSTOP`, `BUS_COMPONENT_DRCG_EN`).
   - В тесте `3b-first` модуль грузился без `apply_lpm_init=1`, поэтому `TCXO_DURATION` остался нулём: если APM отключает TCXO при входе в `SYS_SLEEP`, то на выходе при `TCXO_DURATION = 0` он не ждёт стабилизации генератора → зависание PLL/выхода [I].
2. **Главный подозреваемый №2 — все 26 доменов питания включены (`pd_ignore_unused`) + `gs-decon` без PM ops [V + I]:**
   - В `probe-report-20261221-default.txt:65-93` все 26 доменов (`DPUB`, `DPUF0`, `DPUF1`, `G3D`, `TPU`, `ISPFE`, `MFC` и др.) имеют `STATUS=1 (ON)` [V].
   - В стоке `exynos-pd.c:218-281, 364-395` неиспользуемые домены выключены заранее, а на `suspend_late` снимается `GENPD_FLAG_ALWAYS_ON` [V].
   - На Pixel 7 Pro (Tensor `gs201`) в сторонних тестах (`upstream/omamobile/device/cheetah/SUSPEND-PLAN.md:254`) было прямо зафиксировано: *«with stock's PWREN rails off a powered display domain stopped the wake»* [V]. При `screen_off=2` + DPMS off в `gs-decon` скан-аут остановлен, но домены `DPUB`/`DPUF0`/`DPUF1` аппаратно остаются `ON`.
3. **Главный подозреваемый №3 — непроверенный возврат `PSCI SYSTEM_SUSPEND` на ядре с `CONFIG_KVM=y` + порядок `syscore` + `GRP1_INTR_BID_UPEND=0x17f` [V + I]:**
   - Вызов `PSCI SYSTEM_SUSPEND` (`0xC400000E`) + восстановление EL2/KVM (`cpu_resume`, `CONFIG_KVM=y` в `O/.config`) на нашем ядре **ни разу ещё не проверялся** даже на простом отказе (`CPU_INFORM0 = 0`).
   - В `drivers/base/syscore.c:62, 106` `syscore_suspend()` идёт в обратном порядке (наш модуль, загруженный последним, выполняется **первым**), а `syscore_resume()` — в прямом (наш модуль выполняется **последним**, уже после `timekeeping_resume` и `irq_gc_resume`) [V].
   - В `probe-report:96` `GRP1_INTR_BID_UPEND = 0x17f` (взведены биты всех 8 CPU; `enter_sleep` чистит только бит 0) [V].
4. **Проверено и снято с подозрений (как сток работает с MIF, AoC, GSA, Trusty) [V]:**
   - **`mif_req_master = 0x03` (`raw=0x02030000`) и `mif_always_on = 1`:** по `GS/drivers/soc/google/acpm/power_stats.c:30` имена битов `mif_req_master` = `{"AOC", "GSA", "TPU", "AUR"}`, поэтому `0x03` = **`AOC` (бит 0) + `GSA` (бит 1)** (`mif_req_count = 2`). По `GS/drivers/soc/google/exynos-pm.c:244-262` активный `mif_req` и `mif_always_on = 1` **не мешают AP уйти в `SYS_SLEEP`** (`apsocdn_cnt` растёт), а лишь удерживают MIF (`mifdn_cnt` остаётся 0) [V]. **Никогда не обнулять `mif_always_on`** (`cheetah/SUSPEND-PLAN.md:334`: сторонняя попытка давала мгновенный сброс).
   - **Что делает APM при невыполнении условий входа:** по `exynos-pm.c:244-262` и `flexpmu_cal_system_zuma.h:731-741` при ожидаемой блокировке (активное пробуждающее прерывание / отказ мастера) APM делает **ранний выход (`early_wakeup`)** с инкрементом `DID_AP_COUNT_SLEEP+0` и возвратом из PSCI (`early_sleep[]`) [V]. Тихое зависание без возврата возникает при аппаратном конфликте на последовательности (`TCXO_DURATION=0`, включённый `DPU`, ошибка возврата TF-A/EL2/GICD или незамаскированное отсутствие источника пробуждения) [I].
   - **AoC:** в нашем ядре `K/drivers/soc/google/aoc/aoc_channel_dev.c:868-885` уже шлёт `AOCC_CMD_SUSPEND_PREPARE` / `WAKEUP_COMPELTE` в `com.google.usf`, а `aoc_core_suspend/resume` (`aoc.c`) лишь считает wake-слоты [V].
   - **GSA:** в `K/drivers/soc/google/gsa.c` нет Linux PM ops — управляется прошивкой самостоятельно [V].
   - **Trusty:** при `disable_nonboot_cpus()` паркует `nop_thread` на CPUs 1..7; на CPU0 переключение через `SYSTEM_SUSPEND` ведёт EL3 TF-A [V].

### 7.4 Безопасные следующие шаги (с оценкой риска)

| Шаг | Команда на телефоне (отвязанно через `systemd-run`) | Что проверяет | Ожидаемый исход и диагностика | Риск |
|---|---|---|---|---|
| **3B-1 (рекомендуется первым):** проба возврата `PSCI SYSTEM_SUSPEND` с `CPU_INFORM=0` и WDT | `insmod /run/zumapro-sys-sleep.ko` → `systemd-run --unit=sys-sleep-3b1 /bin/bash /run/sys-sleep-check.sh --stage 3-psci-probe --sec 15 --wdt 45` | Проверяет, возвращается ли вообще `SMC 0xC400000E` + `cpu_resume` + `KVM` на нашем ядре **без** входа в `SYS_SLEEP` (`cpu_inform_val=0`, `skip_enter_seq=1`, `skip_save_restore=1`). | **Успех:** мгновенный возврат (`early_wakeup` / отказ TF-A), `stage=0x3f COMPLETE` — значит PSCI/EL2/KVM исправны, ищем проблему в `SYS_SLEEP`. **Зависание:** `watchdog_cl0` через 45 с сделает **тёплый `WDT_RESET`**, сохранив и `console-ramoops-0`, и `prev_trace`! | **Низкий–средний** (питание SoC не снимается; WDT гарантирует тёплый сброс и логи; максимум 1 попытка слота при сбое) |
| **3B-2 (после успешного 3B-1):** живой `SYS_SLEEP` с **`apply_lpm_init=1`**, стоковой маской **`--wake stock`** и **`--wdt 65`** | `rmmod zumapro-sys-sleep; insmod /run/zumapro-sys-sleep.ko apply_lpm_init=1` → `systemd-run --unit=sys-sleep-3b2 /bin/bash /run/sys-sleep-check.sh --stage 3-live --sec 30 --wake stock --wdt 65` | Устраняет `TCXO_DURATION=0` (`0x66c` + `EARLY_WAKEUP_*` + `DRCG`), открывает стоковую маску `0x1d0bf / 0x401f0` (+ `VGPIO2PMU_EINT` для `s2mpg14-rtc`) и ставит бинарный тест WDT (`65 с > 30 с + 15 с`). | **Успех:** возврат через 30 с с `apsocdn +1` или `early_wakeup`. **WDT сработал на 65 с:** `BLK_MISC` не гасился → читаем `console-ramoops-0` + `prev_trace` (`--stage pstore`). **WDT НЕ сработал за 85 с:** `BLK_MISC` обесточился → чип реально уснул, но не проснулся (главная причина — 26 `ON`-доменов / `DPUB`). | **Средний–высокий** (питание AP может сняться; при зависании до выключения AP WDT сохранит полные логи, при непробуждении из сна — сброс Power, 1 попытка слота) |
| **Альтернатива: `SICD` (`CPU_INFORM=3`)** — **НЕ рекомендуется до 3B-1/3B-2** | — | Хотя в `flexpmu_cal_system_zuma.h:111-128` таблицы `enter_sicd[]`/`save_sicd[]` пусты, `SICD` входит через `PSCI CPU_SUSPEND` (не `SYSTEM_SUSPEND`), требует `cpuidle` C2 + `exynos-cpupm` last-CPU + широковещательный таймер `MCT v3` (`tegu/SLEEP-PLAN.md` уже ловил тихое непробуждение в C2). | Большой объём нового кода (`cpupm` + `MCT v3`) и высокий риск тихого зависания без проверки `SYSTEM_SUSPEND`. К `SICD` имеет смысл возвращаться только после 3B-1/3B-2. | **Высокий** (много неизвестных и нет быстрого выигрыша по диагностике) |


---

## 8. Разбор пробы 3B-1 (21.12.2026): PSCI Breadcrumbs `0x4a0f`/`0x460f`, WDT и исправление трассы

### 8.1 Расшифровка PSCI Breadcrumbs и где остановился BL31

По сохранившемуся логу [`phone/3b1/console-ramoops-0`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b1/console-ramoops-0) **[V]**:
- Последняя строка ядра до PSCI (`строка 1557`): `zumapro-sys-sleep: entering SYS_SLEEP on cpu0: seq=1 saved=0 inform=0 skip_enter=1 wdt=45s wake_en=0x00000000/0x00000000 eint=0xfffbffff/0x02ffffdf pre apdn=0 mifdn=0`.
- Через ~45 с сработал наш сторожевой таймер `watchdog_cl0`: `[PRE] RST_STAT: 0x1 - CLUSTER0_NONCPU_WDTRESET`, `Reboot reason: 0xcbea - APC Watchdog Early` (`строки 1704–1706`).
- В `[DSS]`-снимке (`строки 1765–1775, 1822–1831`):
  - `Core reg status and PC`: `core# 0..7: -___ N/A` (`-` = `Power state: Off`);
  - **`APC cpu contexts: Core0 is off`** (`строка 1775`);
  - `PSCI Breadcrumbs(v2.0)`: **`Core0: 00004a0f / 00000000`**, **`Core1..7: 0000460f / 00000000`** (на предыдущей штатной программной перезагрузке в строках 231–238 все 8 ядер имели `000049f6 / 00000000`);
  - `APC Breadcrumbs(v2.4)`: `stages(S): 0000406F / 00004030` (против `0000404F / 00004030` на обычной перезагрузке).

**Вывод по BL31 [I, жёстко опирается на 3 наблюдаемых кода и `Core0 is off`]:**
- Исходники BL31 для `zumapro` закрыты, но структура 16-битного кода `[4][op][step]` согласуется с `APC Bootmetrics` (`MT:1 ENTRY .. MT:F EXIT`) и `APC Breadcrumbs` (`4xxx` = EL3/Secure, `5xxx` = NS/ABL):
  - `4` — домен EL3/BL31;
  - `6` (`Core1..7: 0000460f`, сразу после `psci: CPU7..1 killed`) — **`PSCI CPU_OFF`** (`0x84000002`);
  - `a` (`Core0: 00004a0f`, единственное ядро, вызвавшее `psci_system_suspend`) — **`PSCI SYSTEM_SUSPEND`** (`0xC400000E`);
  - `9` (`Core0..7: 000049f6` при обычной перезагрузке) — активное ядро / путь возврата (`CPU_ON`/warm boot);
  - младший байт **`0x0f`** одинаков у `0x460f` и `0x4a0f` — финальная точка входа BL31 перед выключением ядра (`WFI`/power-down).
- **Главный вывод (подтверждён напрямую `Core0 is off` [V]):** **BL31 НЕ отказывает в `PSCI SYSTEM_SUSPEND` при `CPU_INFORM(0) == 0`!** Он полностью отработал путь `SYSTEM_SUSPEND` (`0x4a0f`) и **физически выключил Core 0**. При этом **`BLK_MISC` (`watchdog_cl0 @ 0x10060000`) оставался под питанием все 45 с** и выдал `CLUSTER0_NONCPU_WDTRESET`.

### 8.2 Почему затёрся `debug-tail@fd7ff000` и как исправлена трасса прогресса

- **Причина затирания `debug-tail@fd7ff000` [V]:** в стоковом DTB (`ST:1317-1328`) области `debug-tail@fd7ff000` не существует — там описаны только `ramoops_mem@fd3ff000` (`0xfd3ff000..0xfd7fefff`, 4 МиБ = 2 МиБ `console` + 2 МиБ `pmsg`) и сразу за 4-КиБ зазором `bldr_log_reserved@fd800000`. После `CLUSTER0_NONCPU_WDTRESET` ABL запускает сбор `[DSS]` и далее загружает систему через `PIN_RESET | PO_RESET` (`строка 1848`, `BL2: MT:6 6.8 с`), **явно сохраняя только известную ему область `ramoops` (`0xfd3ff000..0xfd7fefff`)** и обнуляя остальную DRAM (включая `debug-tail@fd7ff000`).
- **Исправление в [`zumapro-sys-sleep.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c) (двойной канал внутри `ramoops@fd3ff000`):**
  1. **Канал 1 (100% доказан в `3b1/console-ramoops-0:1557`):** параметр `trace_console=1` (по умолчанию включён) — на каждом фазовом переходе (`0x10..0x1f`, `0x20..0x2f`, `0x30..0x3f`) пишется компактная строка `pr_notice("trace: seq=%u st=0x%02x(%s) sub=%u err=%d")`. При `console_suspend=N` она напрямую уходит через `ramoops-1` console в `0xfd3ff000..0xfd5fefff` и гарантированно попадает в `/sys/fs/pstore/console-ramoops-0`.
  2. **Канал 2 (бинарный, с точностью до регистра `0..335`):** `struct zss_trace_rec` (`magic="ZSS2"`) перенесён из `debug-tail@fd7ff000` в **хвост `ramoops@fd3ff000` — `0xfd7fe000 + 0x800`** (последние 4 КиБ зоны `pmsg`), отображённый через `ioremap_wc()` (совпадает с `MEM_TYPE_WCOMBINE` в `K/fs/pstore/ram.c:66`, без конфликта атрибутов памяти ARM64). Проверено по `K/fs/pstore/ram_core.c:411-416`: `persistent_ram_zap()` сбрасывает только 12-байтный заголовок в начале `pmsg` (`0xfd5ff000`) и не трогает `0xfd7fe000`.
- Кроме того, в `zss_syscore_suspend()` добавлено чтение и логирование **`CL1_NONCPU_STATUS (0x1504)`** и **`CL2_NONCPU_STATUS (0x1704)`** (`cl1=%u cl2=%u`), чтобы сразу видеть, погасли ли кластеры 1 и 2 после `psci: CPU7..1 killed` без Патча `0003`.

### 8.3 Что сопоставление 3B-first и 3B-1 говорит о состоянии SoC

- **В 3B-1 (`inform=0`, `skip_enter=1`, `wake_en=0/0`, `wdt=45s`) доказано [V]:**
  - Все 8 ядер CPU выключены (`Core0: 0x4a0f`, `Core1..7: 0x460f`, `Core0 is off`), **но `BLK_MISC` (`watchdog_cl0`) остался ON** (APM не запускал `soc_sequencer_sleep_down` при `inform=0` и без `enter_sleep[]`).
  - Разбудить Core 0 было физически нечем из-за `wake_en=0x0/0x0` (и `CLUSTER0_CPU0_INT_EN b3 = 0`).
  - В модуле теперь разделены `skip_enter_seq` и `skip_wake_masks` (по умолчанию `0`), а `--stage 3-psci-probe` всегда ставит живые маски `0x0011d0bf / 0x000401f0` (сток + `CLUSTER0_CPU0_GIC_WAKEUP` b20 + `VGPIO2PMU_EINT` b18).
- **В 3B-first (`inform=4`, `enter_sleep` выполнен, `wake_en=0x11/0x40010`, `apply_lpm_init=0`, без WDT) остаются ровно два варианта [I]:**
  - **Сценарий А (наиболее вероятный):** SoC и в 3B-first **не погасил `BLK_MISC`** (Core 0 выключился через `0x4a0f`, но APM не запустил `soc_sequencer_sleep_down` из-за `CPU_INFORM(1..7)=0` без Патча `0003` либо из-за всех 26 `ON`-доменов), и при выключенном Core 0 ни RTC, ни Power не смогли его поднять.
  - **Сценарий Б:** SoC в 3B-first действительно погасил питание, но завис на пробуждении из-за **`TCXO_DURATION=0`** (`apply_lpm_init=0`), 26 `ON`-доменов (`DPUB`) или узкой маски `0x11/0x40010`.

### 8.4 Следующий шаг (с учётом лимита 3 попыток слота B)

> [!WARNING]
> В [`3b1/console-ramoops-0:1934`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b1/console-ramoops-0#L1934) видно `[A/B] slot data b: 0x00001401` — счётчик попыток слота B уменьшается на **каждом** WDT-сбросе (`AB Decision: decrement active slot boot retry`). Перед следующим живым тестом **обязательно проверить/восстановить `slot-retry-count:b = 3`** через `fastboot --set-active=b`!

- **Рекомендуемый единственный следующий тест — Этап 3B-2 (полный `SYS_SLEEP` с `apply_lpm_init=1`, `--wake stock`, `trace_console=1`, `--wdt 65`):**
  ```sh
  insmod /run/zumapro-sys-sleep.ko apply_lpm_init=1
  systemd-run --unit=sys-sleep-3b2 \
    /bin/bash /run/sys-sleep-check.sh --stage 3-live --sec 30 --wake stock --wdt 65
  ```
  - **Почему сразу 3B-2, а не повтор 3B-1b (`inform=0`):** комбинация `PSCI SYSTEM_SUSPEND` + `CPU_INFORM=0` невалидна для стока (BL31 всё равно гасит Core 0, но APM не входит в `SYS_SLEEP`), поэтому 3B-1b рискует потратить попытку слота B без ответа на главный вопрос. Один прогон **3B-2** использует валидную стоковую комбинацию (`inform=4`, `enter_sleep`, `TCXO_DURATION=0x66c`, стоковые маски + `VGPIO2PMU_EINT`) и за одну попытку даёт исчерпывающий результат:
    1. **Проснулся через 30 с** (или сразу `early_wakeup`) → 0 потерянных попыток, видны `apsocdn_delta`, `cl1/cl2`, `wakeup_stat`.
    2. **WDT сработал через ~65 с** → **`BLK_MISC` оставался ON** (подтверждён Сценарий А!), а в `console-ramoops-0` сохранятся все строки `trace: st=...`, `cl1=%u cl2=%u` и `PSCI Breadcrumbs`: если последняя точка `st=0x1f(SUSP_TO_PSCI)` → дальше подключаем Патч `0003` (`CPU_INFORM(1..7)`) и/или выключаем лишние домены; если есть `st=0x20(RES_ENTRY)` → PSCI вернулся, чиним конкретную фазу выхода.
    3. **WDT НЕ сработал за 85 с** (пришлось держать Power) → **`BLK_MISC` реально обесточился** (подтверждён Сценарий Б: чип **вошёл в `SYS_SLEEP`**, проблема строго в пробуждении/выходе).
  - **Риск:** **средний–высокий** (1 попытка слота B при неуспехе; `console-ramoops-0` сохраняется при любом зависании до выключения `BLK_MISC` или после его возврата).
- **Альтернатива (если хочется проверить возврат из `0x4a0f` строго без обесточивания `BLK_MISC`):** обновлённый `--stage 3-psci-probe --sec 15 --wdt 45` (уже с живой маской `0x0011d0bf / 0x000401f0`), риск **низкий–средний**, но тоже стоит 1 попытку слота B при сбое WDT.


### 8.5 Итог 21.12 (вечер): кластеры CL1/CL2 погашены, APM дошёл до `ent_soc` и упёрся в `NOCL2AA` (`pdn_err 23`)

Дальнейшие тесты 21.12 (`3b2b`, [`phone/3b2b/acpm-log.txt`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b2b/acpm-log.txt)) и проверка на телефоне полностью подтвердили цепочку **[V]**:

1. **Кластеры CL1/CL2 (`CPD`):** при выводе ядер 4–6 и 7 с пометкой `CPU_INFORM(cpu) = 2` (`CPD`) на последнем ядре кластера (`1` = `C2` на остальных, `0` = `C1` при включении; как в `GS/drivers/soc/google/exynos-cpupm.c:1171-1192`), `CL1_NONCPU_STATUS (0x1504)` и `CL2_NONCPU_STATUS (0x1704)` переходят `1 -> 0` и обратно. Логика встроена прямо в [`zumapro-sys-sleep.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c) (`cpu_inform_hotplug=1`, активна при `enable=1`).
2. **Прорыв в `3b2b` (`cl1=0 cl2=0`, `apply_lpm_init=1`, `--wake stock`, `--wdt 65`):**
   - `pcie_gs201` **нельзя выгружать** (его выгрузка роняет ядро в `irq_migrate_all_off_this_cpu` при отключении ядер; выгружать только `brcmfmac_wcc brcmfmac`).
   - Модуль дошёл до `SUSP_TO_PSCI` с `cl1=0 cl2=0`, BL31 отработал `Core0: 0x4a0f`, **APM выключил кластеры, AP SoC и MIF** (`SEQ_STAT - APSOC_SEQ_down, MIF_SEQ_down, CL0_off, CL1_off, CL2_off`), но на шаге `ent_soc` получил таймаут рукопожатия PMLINK домена `NOCL2AA`: `pdn_err 23`, `wait_val 0 bit 6 addr 154629a4` ([`acpm-log.txt:30-31`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/3b2b/acpm-log.txt#L30-L31)).
3. **Почему завис `NOCL2AA` и что сделано кодом:**
   - Через `NOCL2AA` ходят `HSI2/UFS` (простаивал), **`DPUF0`**, **`ISPFE`**, **`MFC`**, **`RGBP`** — последние три на стоке выключены до сна, а у нас оставались `ON`.
   - **Патч [`0006-soc-samsung-gs101-pmu-expose-unused-PD-CONFIGURATION.patch`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/patches/0006-soc-samsung-gs101-pmu-expose-unused-PD-CONFIGURATION.patch)** (к текущему `K/drivers/soc/samsung/gs101-pmu.c`, проверен `git apply --check`): открывает на запись `<PD>_CONFIGURATION` для `ISPFE (0x2480)`, `MFC (0x2080)`, `RGBP (0x2100)` и отдельной группой для `G2D (0x1e80)`, `GDC (0x1f00)`, `GSE (0x1f80)`, `MCSC (0x2000)`, `TNR (0x2180)`, `YUVP (0x2200)`, `AUR (0x2300)`, `BW (0x2380)`, `EH (0x2400)`, `TPU (0x2500)` (все смещения и базы CMU сверены с `GS/drivers/soc/google/cal-if/zuma/flexpmu_cal_local_zuma.h` [V]), а также RO-регистры диагностики `NOCL2AA`: `0x2988` (`STATES`), `0x29a0`, `0x29a4`. Для `DPUB`/`DPUF*`, `G3D*`, `AOC`, `HSI*`, `NOCL*`, `MISC`, `PERIC`, `CPUCL*`, `MIF` запись `CONFIGURATION` **не открывается**.
   - **В [`zumapro-sys-sleep.c`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/modules/zumapro-sys-sleep/zumapro-sys-sleep.c):** добавлен параметр `pd_off` (по умолчанию `"ispfe,mfc,rgbp"`, `pd_off=none` для read-only загрузки) и `/sys/kernel/debug/zumapro-sys-sleep/pd_off`. Последовательность выключения: (а) `CMU(base)+0x800 &= ~BIT(24)` через `ioremap`, (б) `regmap_write(<PD>_CONFIGURATION, cfg & ~BIT(0))`, (в) ожидание `<PD>_STATUS` бит 0 == 0 (таймаут 100 мс), без обратного включения (с предупреждением в лог). Перед выключением проверяется `bus_for_each_dev(&platform_bus_type, ...)`: если в адресном окне блока привязан драйвер — выключение блокируется с `-EBUSY`. Перед `SUSP_TO_PSCI` печатаются `STATUS` всех запрошенных доменов и `NOCL2AA` (`status`/`states`/`pmlink`).
   - **Важная находка по `ISPFE` [V]:** в `3b2b/console-ramoops-0:957-997` и `zumapro-stallion.dts:905-947` на `stallion` в окне `ISPFE` (`0x1c000000..0x1c3fffff`) привязаны модули камеры **`gs201_csis`** (`1c040000/1c050000/1c0a0000.csis`) и **`phy_gs201_mipi_dcphy_rx`** (`1c100000.phy`). Перед `pd_off=ispfe,mfc,rgbp` их нужно выгрузить (`modprobe -r gs201_csis phy_gs201_mipi_dcphy_rx`), иначе модуль безопасно откажет выключать `ispfe` (`-EBUSY`).
4. **Проверка экрана (`gs-decon.c`) [V]:**
   - Проверено по [`K/drivers/gpu/drm/google/gs-decon.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/gpu/drm/google/gs-decon.c#L805-L928): при переходе CRTC в DPMS OFF (`gs_decon_crtc_atomic_disable`) с `screen_off=1` или `2` драйвер сначала дожидается `gs_decon_wait_frame_done()`, затем вызывает `gs_decon_set_trigger(dc, false)`, выставляя бит 4 **`TRIG_CON_HW_TRIG_MASK_DECON`** в `DECON_TRIG_CON (+0x30)` (`dc->trigger_masked = true`), а при `screen_off=2` ещё и усыпляет панель (`dc->panel_asleep = true`). При замаскированном триггере DECON не шлёт кадры и DMA `DPUF0` не обращается к памяти.
   - **Тонкость:** параметр `screen_off` читается **только в момент перехода DPMS ON → OFF** (`gs-decon.c:910`). Поэтому [`tools/sys-sleep-check.sh`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/tools/sys-sleep-check.sh) в стадии `3-live` ставит `screen_off=2` и **проверяет `/sys/devices/platform/soc*/19470000.display-controller/stats`**: `trigger_masked == 1` и неизменность `frame_count` за 0,25 с (плюс предупреждение, если `panel_asleep != 1`).

### 8.6 Порядок следующей попытки (Этап 3B-3, после пересборки ядра с Патчем 0006)

```sh
# 0. Убедиться, что у слота B есть попытки (fastboot --set-active=b -> 3) и прошит Image с Патчем 0006.
# 1. На телефоне (чистая загрузка без модема): выгрузить Wi-Fi (pcie_gs201 НЕ трогать!) и камеру (ISPFE):
modprobe -r brcmfmac_wcc brcmfmac
modprobe -r gs201_csis phy_gs201_mipi_dcphy_rx

# 2. Задать screen_off=2 ДО выключения экрана, затем погасить экран (DPMS off):
echo 2 > /sys/module/gs_decon/parameters/screen_off
# (убедиться: grep -E 'trigger_masked|panel_asleep' /sys/devices/platform/soc*/19470000.display-controller/stats -> 1 / 1)

# 3. Запустить Этап 3B-3 отвязанно (скрипт сам загрузит модуль с apply_lpm_init=1 pd_off=ispfe,mfc,rgbp):
systemd-run --unit=sys-sleep-3b3 \
  /bin/bash /run/sys-sleep-check.sh --stage 3-live --sec 30 --wake stock --wdt 65 \
    --pd-off ispfe,mfc,rgbp --mod /run/zumapro-sys-sleep.ko
```

Если `NOCL2AA` снова даст `pdn_err 23` при `ispfe=0 mfc=0 rgbp=0` и `trigger_masked=1`, значит на `NOCL2AA` держит `DPUF0` (или другой домен из группы 2 — для быстрой проверки в `--pd-off` можно передать расширенный список `ispfe,mfc,rgbp,g2d,gdc,gse,mcsc,tnr,yuvp,eh,tpu,aur,bw`).

## Попытки 6 и 7, сравнение со стоковым Android и остановка проекта (22.12.2026)

- **3B-6:** контроллер PCIe Wi-Fi не загружался вовсе (`blacklist pcie_gs201`). Перед PSCI снят снимок CMU_HSI2: OPTION `0xf11ff03f`, все 46 `QCH_CON` = `0x2`. Результат прежний: `pdn_err 27` (HSI2), PCIe исключён.
- **3B-7:** ядро с `kernel-patches/0010` (`ufs_exynos.stock_clkstop_en=1`: в `HCI_MISC` дополнительно биты 8, 10, 11, как у драйвера Google). UFS с ним проверен: 512 МиБ запись/чтение со сверкой, 4,4 ГиБ чтения, два цикла s2idle, ошибок нет. Результат прежний: `pdn_err 27`.
- **Стоковый Android (рут Magisk):** на кабеле, с модемом и Wi-Fi, доходит до SYS_SLEEP (`SOC seq down`, `MIF seq down`). Модуль `modules/hsi2-snap` (собирается и для ядра Android 6.1, и для mainline) снимает состояние HSI2 в syscore suspend. Снимок Android: `phone/android-stock/hsi2-snap-suspend.txt`.
- **Отличие от нашего Linux перед PSCI:** PMU (HSI2/NOCL2AA IN/OUT, изоляция PHY UFS `0xc0`), OPTION, Q-каналы и мультиплексоры совпадают. Различаются только 22 вентиля CMU_HSI2: у Android все `0x00200000` (бит 21, без ручного режима и без бита 28). У mainline они в ручном режиме, наша подготовка 3B-5…7 ставила бит 28. В `zumapro-sys-sleep` добавлен режим `hsi2_prep=7` (вентили как у Android); **он собран, но не испытан**.
- **Проект остановлен** по решению владельца: до телефона на каждый день слишком далеко (уведомления, камера, функции Pixel). Следующий шаг для того, кто продолжит: попытка с `hsi2_prep=7`, затем снимок `hsi2-snap` в Linux и сравнение построчно с Android.
