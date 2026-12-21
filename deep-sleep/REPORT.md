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
