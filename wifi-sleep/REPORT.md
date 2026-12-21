# Wi-Fi на связи во время сна (s2idle) на Google Pixel 10a (`stallion` / `zumapro` / BCM4383)

> **Обозначения в отчёте:** **`[V]`** — факт, проверенный напрямую по исходникам/конфигам/DTB с указанием файла и строк; **`[I]`** — вывод или гипотеза, требующая подтверждения на живом телефоне.

## Краткий итог

- **Прорыв по живому прогону 21.12.2026 (`pcie_set_host_cap=1`) `[V]`:** объявление `host_cap=0x00801407` (`HOSTRDY | DS_NO_OOB_DW | UR_FW_NO_TRAP`) **полностью устранило падение прошивки при входе в D3** — BCM4383 выдал чистый `D3 ACK by control message after 7283 us`, `raw_mb=0x1` (без `DS_ENTER_REQ` и без `FWHALT`), а при выходе из `s2idle` ядро `PCIE2` осталось живым (**`intmask=0x390083c0`**, `bar0=0x18001000`, `bar1=0x00800000`).
- **Почему чип вернул `0xffffffff` в TCM и не поднялся до перезагрузки `[V]`:** после чистого `D3 ACK` прошивка BCM4383 отключила домен питания ARM/TCM **`DMN1_ARMBP`** (`srpwr` — наличие доменов на BCM4383/2 подтверждено собственным логом прошивки `srpwr: 0x00070600` в [`wifi-step-b1.txt:119`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/wifi-step-b1.txt#L119)). До пробуждения домена любые чтения BAR1/TCM дают PCIe completion timeout (`0xffffffff`, ~580 мс) и AER `CmpltAbrt`. Из-за этого: (1) диагностика `d3 step 3/4` и проверка `resume step 2/5` преждевременно читали TCM и ложно выставили `alive=0` при живом `intmask=0x390083c0`; (2) при откате в `remove+probe` функция `brcmf_pcie_srpwr_domains()` в `brcmfmac` **не знала о BCM4383 (`0x4449`)**, поэтому после FLR ни `POWERCTL (0x21E8)`, ни `DAR_POWERCTL (0x2A0C)`, ни `BAR_COHERENT` не восстанавливались, и ARM не мог загрузиться (`FW failed to initialize`); (3) `rmmod pcie_gs201` опускал только `WL_REG_ON` (`gph3-4`), а при поднятом `BT_REG_ON` (`gpn8-0`) always-on домен комбо-чипа не сбрасывался (`brcmfmac/pcie.c:955-961`).
- **Что исправлено в Патчах `0001..0003` (все опциональные параметры выключены по умолчанию):** (1) в `d3 step 3/4` и `resume step 1..2/5` читаются **только BAR0 always-on регистры** (`intmask`, `mailboxint`, `POWERCTL 0x21E8`, `DAR_POWERCTL 0x2A0C`) — при `intmask != 0 && != 0xffffffff` чип сразу считается живым без обращения к спящему TCM; (2) добавлен opt-in **`pcie_srpwr=0|1|2`** (`DMN1_ARMBP` + `DAR_POWERCTL` + `BAR_COHERENT` на probe/FLR/resume; режим `1` отпускает `DMN1_ARMBP` после `D3 ACK` ради экономии, `2` держит домен включённым); (3) при `pcie_set_host_cap=1` переключается не-DAR `reginfo` (`0x140/0x144`) и будильник **`hostready` DB1 (`0x2144 = 0x12345678`)** по `bcmdhd` дёргается **до** любых чтений TCM; (4) добавлен opt-in `pcie_db7_trap` и скрипт восстановления чипа **без перезагрузки** [`tools/wifi-recover.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-recover.sh) (`--soft` с `pcie_srpwr=1`, `--cold` с кратковременным unbind `hci_uart_bcm` для одновременного сброса `WL_REG_ON` и `BT_REG_ON`).
- **Подготовка Wi-Fi к глубокому сну SoC (`SYS_SLEEP` / `deep-sleep/`):** сейчас `pcie-gs201.c` не имеет `.pm`-операций (при гашении `HSI2` в `SYS_SLEEP` контроллер и PHY теряют состояние). Подготовлен opt-in **Патч `0004`** (`out/pcie-gs201.ko`, `pm_enable=0` по умолчанию — поведение не меняется): `pm_enable=1` выполняет штатный `PME_Turn_Off` (ELBI `0x06c`/`0x3bc`/`0x118`) → L2/L3 → `PERST#` LOW → PHY poweroff/exit → отключение клоков при **сохранении `WL_REG_ON` HIGH** (как в Android, нужен `pin-con-pdn = PREV` на `gph3-4` из оверлеев), а в `resume_noirq` снимает PMU-изоляцию PHY через SMC (`phy_init`) и переобучает линк; `pm_enable=2` дополнительно циклирует `WL_REG_ON` OFF/ON для гарантированного холодного восстановления после `SYS_SLEEP`. Оба режима можно безопасно отладить сначала в `s2idle` без входа в `deep`.
- **Что пробовать на телефоне сейчас (без перепрошивки `boot_b`):** обновить `brcmfmac.ko` (`ccce1de1…`) и `brcmfmac-wcc.ko` в `updates/`, проверить по одному шагу: `pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1 pcie_srpwr=1` (затем с `wowlan_any=1`), далее отдельно `pcie-gs201.ko` (`pm_enable=2`, затем `pm_enable=1`) в `s2idle`, и только после этого — Этап C (`WL_HOST_WAKE` `gpa5-3`) и связку с `SYS_SLEEP`.
- **Главные оставшиеся неизвестные без железа:** (1) достаточно ли одного `hostready` DB1 (`0x2144=0x12345678`) для пробуждения `DMN1_ARMBP` или обязателен `pcie_srpwr=1`; (2) дёргает ли прошивка `WL_HOST_WAKE` (`gpa5-3`) после `D3_INFORM` при поднятом линке vs после `PME_Turn_Off`+`PERST#` (`pcie-gs201.pm_enable=1`); (3) переживёт ли прошивка `hot resume` после `PERST#` в `pm_enable=1` / `SYS_SLEEP` или для `SYS_SLEEP` потребуется `pm_enable=2` с перезагрузкой FW.

---

## 1. Как это делает Android (стоковые исходники `android-gs-tegu-6.1-android16`)

Все ссылки ниже проверены по стоковым GPL-исходникам Google, выгруженным в [`wifi-sleep/ref/`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/) (`android-gs-tegu-6.1-android16`), а также по декомпилированному стоковому DTB Pixel 10a [`cpuidle/out/stock/stock-0.dts`](file:///home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts).

### 1.1. Линии питания, GPIO и пробуждения `[V]`

| Сигнал | Пин / контроллер | Направление и PDN | Назначение и поведение во сне | Источник `[V]` |
|---|---|---|---|---|
| `WL_REG_ON` | `gph3-4` (`pinctrl_hsi2 @ 0x13040000`) | Output, `PULL_NONE`, **`pin-con-pdn = PREV (3)`**, `pin-pud-pdn = NONE` | Питание/включение BCM4383. **Остаётся HIGH во время сна** (и в `s2idle`, и в `SYS_SLEEP`), чтобы ARM и RAM чипа сохраняли прошивку и ассоциацию с AP. | [`ref/dts/zuma-tegu-wlan.dtsi:24-31`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zuma-tegu-wlan.dtsi#L24-L31), [`stock-0.dts:13440-13478`](file:///home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts#L13440-L13478) |
| `WL_HOST_WAKE` | **`gpa5-3`** (`pinctrl_far_alive @ 0x154e0000`) | `EXYNOS_PIN_FUNC_EINT (0xf)`, `PULL_DOWN`, `pin-con-pdn = PREV`, `pin-pud-pdn = DOWN` | Внешняя линия пробуждения AP от Wi-Fi. Прерывание **`GIC_SPI 63` (`0x3f`)**, `IRQ_TYPE_EDGE_RISING` (`IORESOURCE_IRQ_HIGHEDGE`), аппаратный `eint_num = 53` → **`EINT_WAKEUP_MASK2` (`0x3a84`) бит 21**. | [`ref/dts/zuma-tegu-wlan.dtsi:12-20,41-55`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zuma-tegu-wlan.dtsi#L12-L55), [`ref/bcmdhd4383/dhd_custom_google.c:1419`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_custom_google.c#L1419), [`stock-0.dts:4714-4733`](file:///home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts#L4714-L4733), [`deep-sleep/REPORT.md`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/REPORT.md) §1.3 |
| `WL_DEV_WAKE` | `gph3-5` (`pinctrl_hsi2`) | Input, `PULL_DOWN`, `pin-con-pdn = PREV` | Резервный OOB-сигнал; в сборке `bcmdhd4383` отключён в пользу in-band device wake (`CONFIG_BCMDHD_PCIE_INB_DW` / `-DPCIE_INB_DW`). | [`ref/dts/zuma-tegu-wlan.dtsi:33-40`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zuma-tegu-wlan.dtsi#L33-L40), [`ref/bcmdhd4383/Kbuild:186`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/Kbuild#L186) |
| `PERST#` (`pcie_1`) | `gph3-0` (`pinctrl_hsi2`) | Output (active-low reset) | В стоке опускается в LOW после перехода линка в L2/L3 внутри `exynos_pcie_rc_poweroff(1)`, но **без** снятия `WL_REG_ON`. | [`ref/dts/zumapro-pcie.dtsi:77`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zumapro-pcie.dtsi#L77), [`ref/gs/pcie-exynos-rc.c:4050-4095`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/gs/pcie-exynos-rc.c#L4050-L4095) |

### 1.2. Как устроен канал PCIe для Wi-Fi (`pcie_1`) в сравнении с модемом (`pcie_0`) `[V]`

Оба канала (`pcie_0` модем S5400 и `pcie_1` Wi-Fi BCM4383) обслуживаются одним драйвером `pcie-exynos-rc.c`, но настроены по-разному ([`ref/dts/zumapro-board-pcie.dtsi:15-45`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zumapro-board-pcie.dtsi#L15-L45), [`stock-0.dts:6795-6900`](file:///home/delarun/Projects/LinuxOnPixel/cpuidle/out/stock/stock-0.dts#L6795-L6900)):

| Параметр | `pcie_0` (модем S5400, ch 0) | `pcie_1` (Wi-Fi BCM4383, ch 1) |
|---|---|---|
| `ep-device-type` | `EP_SAMSUNG_MODEM` | `EP_BCM_WIFI` |
| `pmu-offset` (PHY isolation) | `0x3ec4` | `0x3ec8` |
| `use-l1ss` / `use-sicd` / `use-msi` | `true` / `true` / `true` | `true` / `true` / `true` |
| `use-pcieon-sleep` | **`true`** | **`false`** |
| `phy-power-off` | `false` | не задан (PHY гасится в `poweroff`) |
| `pcie,wlan-gpio` | нет | `<&gph3 4 1>` (контроль состояния, не снятие в suspend) |
| Кто управляет линком во сне | Модемный `cpif` сам опускает линк в runtime при `cp2ap_wakeup == 0`; `pcie_0` на `suspend_noirq` уже в poweroff | **`bcmdhd`** сам опускает и поднимает линк как в runtime (`DHD_PCIE_RUNTIMEPM`, `MAX_IDLE_COUNT = 5`), так и при `dhdpcie_pm_suspend()` |

**Точная последовательность засыпания и пробуждения `bcmdhd4383` + `pcie-exynos-rc.c` `[V]`:**
1. **`dhdpcie_pm_suspend()`** ([`ref/bcmdhd4383/dhd_pcie_linux.c:805-875`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L805-L875)) → `dhdpcie_bus_suspend(bus, TRUE)`:
   - посылает прошивке **`H2D_HOST_D3_INFORM`**, ждёт **`D3_ACK`**;
   - включает прерывание пробуждения **`WL_HOST_WAKE`** (`dhdpcie_oob_intr_set(bus, TRUE)`, зарегистрированное в [`dhd_pcie_linux.c:3213-3265`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L3213-L3265) через `request_threaded_irq` + **`enable_irq_wake()`**);
   - переводит шину в состояние `DHD_BUS_SUSPEND`.
2. **`dhdpcie_suspend_dev()`** ([`dhd_pcie_linux.c:1244-1315`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L1244-L1315)): отключает L1SS (`dhd_plat_l1ss_ctrl(0)`), вызывает `pci_save_state()`, `pci_disable_device()`, `pci_set_power_state(dev, PCI_D3hot)`.
3. **`dhdpcie_suspend_host_dev()`** → **`exynos_pcie_pm_suspend(1)`** → **`exynos_pcie_rc_poweroff(1)`** ([`ref/gs/pcie-exynos-rc.c:3984-4142`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/gs/pcie-exynos-rc.c#L3984-L4142)):
   - отправляет `PME_Turn_Off`, ждёт перехода линка в L2/L3;
   - опускает **`PERST#` (`gph3-0`) в LOW** (чип PCIe-интерфейсом спит, но **`WL_REG_ON` (`gph3-4`) остаётся HIGH**, поэтому ARM/RAM и Wi-Fi-радио BCM4383 продолжают работать);
   - переводит `SOC 0x4000` на `osc_clk`, сбрасывает `LTSSM=0`, выполняет `SOFT_PWR_RESET`, `phy_all_pwrdn()` и включает PHY isolation (`PMU 0x3ec8`).
4. **Пробуждение по входящему пакету:**
   - BCM4383 принимает unicast-пакет, прошедший фильтры, и выдаёт **передний фронт (rising edge) на `WL_HOST_WAKE` (`gpa5-3`)** → `GIC_SPI 63` будит AP (в `SYS_SLEEP` — через `EINT_WAKEUP_MASK2` бит 21 и `WAKEUP_INT_EN` бит 5);
   - `exynos_pcie_pm_resume(1)` ([`pcie-exynos-rc.c:4144-4155`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/gs/pcie-exynos-rc.c#L4144-L4155)) снимает PHY isolation, подаёт питание PHY, поднимает `PERST#` и переобучает линк Gen2 x1;
   - **`dhdpcie_resume_dev()`** ([`dhd_pcie_linux.c:1352-1420`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L1352-L1420)) **явно восстанавливает `PCI_BAR1_WIN`** (`OSL_PCI_WRITE_CONFIG(..., PCI_BAR1_WIN, 4, curr_bar1_win)` на строке 1370!), вызывает `pci_enable_device()`, `PCI_D0`, `pci_restore_state()`, инвалидирует `second_bar0win` ([`dhd_pcie.c:10907`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L10907)), дёргает **`hostready` (DB1)** и возвращает прерывания mailbox. **Прошивка не перезагружается.**

### 1.3. Что `bcmdhd4383` настраивает в прошивке перед сном `[V]`

Ключевая находка: **стоковый `bcmdhd4383` вообще НЕ использует legacy-механизм `wowl` / `wowl_activate`**. Вместо этого:
- В [`ref/bcmdhd4383/wl_cfg80211.c:9995-10057, 12953-12985`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/wl_cfg80211.c#L9995-L10057) драйвер подставляет в `wiphy` фиктивную конфигурацию с **`WIPHY_WOWLAN_ANY`** единственно ради того, чтобы `cfg80211` (`wiphy_suspend`) не вызывал `cfg80211_leave_all()` и не разрывал Wi-Fi перед сном.
- При выключении экрана / уходе в suspend ([`ref/bcmdhd4383/dhd_linux.c:2381-2645`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_linux.c#L2381-L2645), [`ref/bcmdhd4383/Kbuild`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/Kbuild)):
  - **ARP offload (`ARP_OFFLOAD_SUPPORT`)**: `arpoe=1` + `arp_ol` (чип сам отвечает на ARP-запросы к IP телефона без пробуждения AP);
  - **IPv6 Neighbor Discovery offload (`NDO_CONFIG_SUPPORT`)**: `ndoe=1` (чип сам отвечает на Neighbor Solicitation);
  - **Фильтр IPv6 Router Advertisement**: `nd_ra_filter_enable=1` (когда не активен APF, [`dhd_linux.c:2562, 2636`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_linux.c#L2562));
  - **APF (Android Packet Filter)**: `WL_APF_PROGRAM_MAX_SIZE=4096` (байткод-фильтр от Android ConnectivityService; в Linux userspace его нет, но прошивка умеет базовые `pkt_filter`);
  - **Базовый фильтр пакетов (`PKT_FILTER_SUPPORT`)**: `pkt_filter_mode=1` (пропускать только совпавшие пакеты) + фильтр ID `100` (`offset=0`, `size=1`, `mask=0x01`, `pattern=0x00` — пропускать только Ethernet unicast, отбрасывать broadcast и multicast) + `allmulti=0`;
  - **Пропуск DTIM (`ENABLE_MAX_DTIM_IN_SUSPEND`)**: iovar `bcn_li_dtim` (чип слушает не каждый DTIM-маяк, а кратно реже, обычно 3);
  - **Keepalive (`KEEP_ALIVE`)**: `CUSTOM_KEEP_ALIVE_SETTING = 30000` мс (раз в 30 с чип сам шлёт null-frame точке доступа);
  - **Режим энергосбережения**: `PM_MAX` (`WLC_SET_PM = 2` или `PM_FAST` при активном трафике, `PM_MAX` во сне).

---

## 2. Почему чип теряет состояние под нашим ядром

### 2.1. Что проверено и **исключено** как причина в `s2idle` `[V]`

| Подозреваемый фактор | Проверка в нашем ядре (`7.3.0-rc6-omamobile`) | Вывод `[V]` |
|---|---|---|
| Снятие `WL_REG_ON` (`gph3-4`) | В [`zumapro-stallion.dts:223-233, 1513`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts#L223-L233) `wlan_reg_on` — `regulator-fixed`, потребитель — `pci-pwrctrl-slot` (`drivers/pci/pwrctrl/generic.c`). У `pci-pwrctrl-slot` **нет `.pm`-операций**, регулятор не отключается в `suspend`. | **Исключено** в `s2idle`. (Для будущего `SYS_SLEEP` всё равно нужен `pin-con-pdn = PREV` на `gph3-4`, иначе выключится при гашении `HSI2`.) |
| Опускание `PERST#` (`gph3-0`) или выключение `pcie_1` / `phy_1` | В [`drivers/pci/controller/dwc/pcie-gs201.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/pci/controller/dwc/pcie-gs201.c) и [`drivers/phy/samsung/phy-zuma-pcie.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/phy/samsung/phy-zuma-pcie.c) **вообще нет `dev_pm_ops` / `.pm`** (в отличие от модемного `pcie-gs201-cp.c`, который управляет линком модема по `cp2ap_wakeup`). | **Исключено**: корневой контроллер и PHY в `s2idle` не трогаются, `PERST#` остаётся HIGH. |
| Выключение домена питания `HSI2` | В `s2idle` SoC не входит в `SYS_SLEEP` (WFI-only); более того, в `HSI2` живёт UFS (`13200000.ufs`), а [`probe-report-20261221-default.txt`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/probe-report-20261221-default.txt) подтверждает, что `HSI1`/`HSI2` включены. | **Исключено** в `s2idle`. |
| Сброс pinctrl при suspend | У `pinctrl-samsung` на `zumapro` в текущем ядре нет `.suspend`/`.resume` (`deep-sleep/REPORT.md` §1.2). | **Исключено** в `s2idle`. |
| Обрыв линка PCIe на `0000:01:00.0` | На Pixel 9a (тот же чип BCM4383 и тот же `pcie-gs201.c`, [`upstream/omamobile/device/tegu/SLEEP-PLAN.md`](file:///home/delarun/Projects/LinuxOnPixel/upstream/omamobile/device/tegu/SLEEP-PLAN.md)) сразу после сообщения `device lost its state in sleep, probing again` драйвер `brcmfmac` успешно переинициализирует чип через `brcmf_pcie_probe()` без переобучения PCIe-линка. При мёртвом линке чтение BAR0 вернуло бы `0xFFFFFFFF`, что **прошло бы** проверку `!= 0`! | **Исключено**: PCIe-линк на выходе из `s2idle` жив, а регистр `BAR0 + 0xC14` вернул именно **`0x00000000`**. |

### 2.2. Реальные причины потери связи и состояния `[V + I]`

#### Причина 1 (гарантированная `[V]`): `cfg80211` сам отключает Wi-Fi перед сном

В [`net/wireless/sysfs.c:105-118`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/net/wireless/sysfs.c#L105-L118) функция `wiphy_suspend()` при `wiphy->wowlan_config == NULL` вызывает:
1. **`cfg80211_leave_all(rdev)`** — принудительный `disconnect` от точки доступа ещё до вызова драйвера;
2. затем **`brcmf_cfg80211_suspend(wiphy, NULL)`** ([`brcmfmac/cfg80211.c:4478-4520`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/cfg80211.c#L4478-L4520)) дополнительно вызывает `brcmf_link_down()` и включает `mpc = 1` (minimum power consumption — гашение радио).

Поэтому **даже если чип сохранил прошивку**, без настроенного WoWLAN телефон всё равно **уже отключён от AP до входа в `s2idle`**.

#### Причина 2 (`[V]` в коде + `[I]` по железу): ложное срабатывание проверки в `brcmf_pcie_pm_leave_D3()` и/или сброс при `D3hot -> D0`

Разберём точный путь suspend/resume в [`drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c:3538-3668`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c#L3538-L3668):
1. **`brcmf_pcie_pm_enter_D3()`** (строки 3538–3605) шлёт прошивке `BRCMF_H2D_HOST_D3_INFORM` и ждёт `D3_ACK` (иначе возвращает `-EIO` и срывает suspend; на Pixel 9a было 36/36 и 126/126 снов с `fail=0`, значит `D3_ACK` приходил `[V]`). Затем драйвер обнуляет `mailboxmask` (`0xC34`) и возвращает `0`.
2. **`pci_pm_suspend_noirq()`** ([`drivers/pci/pci-driver.c:892-950`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/pci/pci-driver.c#L892-L950)) сохраняет стандартное PCI config space (но **не** Broadcom vendor-регистры `BAR0_WINDOW = 0x80` и `BAR1_WINDOW = 0x84`) и переводит **`0000:01:00.0`** (а также Root Port `0000:00:00.0`, т.к. `pci_bridge_d3_possible()` на ARM64 возвращает `true`, [`drivers/pci/pci.c:3025`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/pci/pci.c#L3025)) в **`PCI_D3hot`** через PMCSR.
3. На выходе из сна **`pci_pm_resume_noirq()`** переводит `0000:00:00.0` и `0000:01:00.0` обратно в **`PCI_D0`** и вызывает `pci_restore_state()` (опять же **без** `0x80`/`0x84`).
4. Затем **`brcmf_pcie_pm_leave_D3()`** (строки 3607–3660) делает проверку:
   ```c
   /* Check if device is still up and running, if so we are ready */
   if (brcmf_pcie_read_reg32(devinfo, devinfo->reginfo->intmask) != 0) {
       ... /* hot resume */
   }
   /* device lost its state in sleep, probing again */
   ```
   Эта проверка **некорректна для BCM4383** сразу по трём причинам (три гипотезы, почему `BAR0 + 0xC14` читается как `0x00000000`):
   - **Гипотеза `H1` (наиболее вероятная `[V][I]`):** у BCM4383 PCIe core rev ≥ 64, где `devinfo->reginfo->intmask = 0xC14` (`BRCMF_PCIE_64_PCIE2REG_INTMASK`), а `mailboxmask = 0xC34`. В `pcie.c` драйвер `brcmfmac` программирует **`mailboxmask` (`0xC34`)** и **никогда не пишет `intmask` (`0xC14`)** `[V]`. В отличие от BCM4389 на Pixel 7 Pro (`cheetah`, где `cheetah/SUSPEND-PLAN.md` S5b-3/S5c получил `"hot resume"` — прошивка BCM4389 сама держала ненулевой `0xC14` `[V]`), прошивка BCM4383 может оставлять `0xC14 == 0` даже будучи полностью живой!
   - **Гипотеза `H2` (`[V][I]`):** при переходе `D3hot -> D0` (если у функции `NoSoftRst-`) или в самом PM-переходе чип сбрасывает vendor config `BAR0_WINDOW` (`0x80`) обратно на `ChipCommon` (`0x18000000`). Поскольку `brcmf_pcie_pm_leave_D3()` **не** вызывает `brcmf_pcie_select_core(BCMA_CORE_PCIE2)` до чтения `0xC14`, чтение `BAR0 + 0xC14` попадает в пустой адрес `ChipCommon + 0xC14` и возвращает `0`! Обратите внимание: стоковый `bcmdhd` в [`dhd_pcie_linux.c:1370`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L1370) и [`dhd_pcie.c:10907`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L10907) **обязательно** явно восстанавливает `BAR1_WIN` и сбрасывает кэш `BAR0_WIN` при resume!
   - **Гипотеза `H3` (`[I]`):** у BCM4383 бит `NoSoftRst` в PCI PMCSR сброшен (`NoSoftRst-`), и аппаратный переход `D3hot -> D0` реально сбрасывает внутренний PCIe-core или даже RAM/ARM чипа (в стоковом Android этого не происходит, потому что `bcmdhd` перед `D3hot -> D0` прогоняет чип через полный L2/L3 + `PERST#` + `hostready` DB1). На этот случай в патче `0001` добавлен опциональный параметр `brcmfmac.pcie_no_d3=1` (`PCI_DEV_FLAGS_NO_D3`), который оставляет PCI PMCSR в `D0`, но всё равно шлёт прошивке `D3_INFORM`.

**Этап A (`wifi-sleep-diag.sh --info` и `--test-stage-a`) на телефоне за один прогон однозначно различит `H1`, `H2` и `H3`** (через `lspci -vvv` для `NoSoftRst`, `setpci` для `0x80`/`0x84` до/после сна и проверку, жив ли чип).

### 2.3. Сравнение с Pixel 7 Pro (`cheetah` / BCM4389) и каналом модема `[V]`

- **Pixel 7 Pro (`cheetah` / BCM4389):** по [`upstream/omamobile/device/cheetah/SUSPEND-PLAN.md`](file:///home/delarun/Projects/LinuxOnPixel/upstream/omamobile/device/cheetah/SUSPEND-PLAN.md) (S5b-3 / S5c), BCM4389 на том же `brcmfmac` проходил по ветке `"hot resume"` (значит, `intmask != 0` сохранялся), но **всё равно** не оставался на связи с AP и не будил телефон, потому что WoWLAN и OOB `host-wake` там не настраивались.
- **Модем S5400 (`pcie_0`, [`sleep-modem/REPORT.md`](file:///home/delarun/Projects/LinuxOnPixel/sleep-modem/REPORT.md)):** у модема отдельный драйвер `pcie-gs201-cp.c` умеет опускать/поднимать линк и принимать `cp2ap_wakeup` (`gpa5-1`, `GIC_SPI 61`), а для Wi-Fi на `pcie_1` используется обычный `pcie-gs201.c` без poweroff и без OOB wake IRQ — и в `zumapro-stallion.dts:1518-1519` для `pcie@0,0` дополнительно прописаны `aspm-no-l0s;` и `aspm-no-l1;`, из-за чего линк Wi-Fi в нашем ядре всё время работает в `L0`.

---

## 3. Что умеет mainline `brcmfmac` (и чего не хватает)

Проверено по [`drivers/net/wireless/broadcom/brcm80211/brcmfmac/`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/) (`[V]`):

| Возможность | Состояние в нашем mainline `brcmfmac` `[V]` | Детали и пробелы |
|---|---|---|
| **WoWLAN на PCIe** | Частично подключён (`pcie.c:3401, 2102, 2218`) | `bus->wowl_supported = pci_pme_capable(pdev, PCI_D3hot)`; `brcmf_pcie_wowl_config()` вызывает `device_set_wakeup_enable(dev, enabled)` и ставит `devinfo->wowl_enabled = enabled`. **Но:** если BCM4383 не объявляет PME из D3hot или прошивка не поддерживает legacy-iovar `"wowl"`, `wiphy->wowlan` вообще не регистрируется! |
| **Запрос возможностей прошивки** | [`feature.c:331-343`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/feature.c#L331-L343) | Читает iovar `"wowl"` → ставит `BRCMF_FEAT_WOWL`, затем `"wowl_cap"` → `BRCMF_FEAT_WOWL_ARP_ND`, `BRCMF_FEAT_WOWL_ND` (`PFN_FOUND`), `BRCMF_FEAT_WOWL_GTK` (`GTK_FAILURE`). |
| **Флаги WoWLAN (`WIPHY_WOWLAN_ANY`)** | **Нет `WIPHY_WOWLAN_ANY`!** ([`cfg80211.c:7822-7830`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/cfg80211.c#L7822-L7830)) | Объявлены только `WIPHY_WOWLAN_MAGIC_PKT | WIPHY_WOWLAN_DISCONNECT` + шаблоны (`n_patterns = 4`). Для пробуждения по обычному входящему TCP/UDP-пакету (как в Android) нужен `WIPHY_WOWLAN_ANY` → добавлено в **Патче `0002`**. |
| **Внешняя линия `WL_HOST_WAKE` для PCIe** | **Отсутствует** (OOB IRQ реализован только для SDIO в `bcmsdh.c`) | `pcie.c` рассчитывает только на PCIe PME#, но у `pcie-gs201.c` нет MSI, нет обработчика PME и у `gs201_pcie_intx_chip` нет `.irq_set_wake`, поэтому PCIe PME на `stallion` **не может** разбудить `s2idle` `[V]`. Нужен OOB IRQ `gpa5-3` → **Патч `0003`** (или временный модуль `wlan-host-wake.ko`). |
| **`brcmfmac_wcc`** | [`wcc/core.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/wcc/core.c) | Занимается только внешним SAE (`extsae` / `WLC_E_AUTH_START`) для 6 ГГц WPA3 на `stallion`. К сну отношения не имеет. |
| **Энергосбережение (PM)** | Есть (`iw dev wlp1s0 set power_save on` → `PM_FAST`; в `brcmf_configure_wowl` → `PM_MAX`) | В [`packages/omamobile-device-stallion/etc/NetworkManager/conf.d/zz-omamobile-wifi-powersave.conf`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/sources/omamobile-c47c6621f1793e735e4f6627f407bcb9c1184b6a/packages/omamobile-device-stallion/etc/NetworkManager/conf.d/zz-omamobile-wifi-powersave.conf) сейчас стоит `wifi.powersave = 2` (disabled). |
| **Разгрузка ARP / ND** | **Уже реализована** в [`core.c:96-140, 1021`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/core.c#L96-L140) | `brcmf_configure_arp_nd_offload()` выставляет `arp_ol`, `arpoe`, `ndoe`, а IPv4/IPv6-нотификаторы обновляют `arp_hostip` и `nd_hostip` в прошивке. Внимание: в штатном `brcmf_configure_wowl()` (строка 4414) она **выключается**, если нет `BRCMF_FEAT_WOWL_ARP_ND`; в Патче `0002` в режиме `any` она принудительно держится включённой. |
| **Keepalive** | Есть `mkeep_alive` (30 с) в `cfg80211.c:4458` | Работает при наличии возможности прошивки `mkeep_alive`. |
| **Фильтры пакетов, DTIM, RA-фильтр** | **Не используются** (в `fwil_types.h:287-316` есть только структуры `brcmf_pkt_filter_le`) | `bcn_li_dtim`, `nd_ra_filter_enable`, `pkt_filter_add`/`pkt_filter_enable`/`pkt_filter_mode` не вызываются → добавлено в **Патче `0002`** с управляемыми параметрами `suspend_bcn_li_dtim` и `suspend_pkt_filter`. |

### Что нужно проверить на телефоне (read-only), чтобы узнать возможности прошивки BCM4383

Команда `sudo bash wifi-sleep-diag.sh --info` (см. Этап A) читает:
1. `/sys/kernel/debug/brcmfmac/0000:01:00.0/features` — флаги, которые распознал `brcmfmac` (есть ли `WOWL`, `WOWL_ARP_ND`, `WOWL_ND`, `WOWL_GTK`);
2. `/sys/kernel/debug/brcmfmac/0000:01:00.0/fwcap` — сырые строки возможностей из прошивки (`wowl`, `arpoe`, `ndoe`, `apf`, `pktfilter`, `mkeep_alive` и т.д.);
3. `iw phy0 info` (секция `WoWLAN support:`) — зарегистрировал ли `brcmfmac` хоть какой-то `wiphy->wowlan`;
4. `lspci -vvv -s 0000:01:00.0` (строки `Power Management`, `Flags: PMEClk- ... NoSoftRst+`, `PME(D0...,D3hot+)`) и `setpci -s 0000:01:00.0 80.l 84.l 4c.w`.

---

## 4. Поэтапный план (от дешёвого к сложному)

> **Важно про сборку:** в [`out-stallion/.config`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/out-stallion/.config) `CONFIG_BRCMFMAC=m` `[V]`. Поэтому для **Этапа B** вообще **не нужно** перепрошивать ядро `boot_b` (`Image`) — достаточно положить пересобранный модуль `brcmfmac.ko` в `/usr/lib/modules/$(uname -r)/updates/` (и выполнить `depmod -a`). Прошивка `vendor_kernel_boot_b` с DT-оверлеем нужна только начиная с **Этапа C** (для проброса пина `gpa5-3` `WL_HOST_WAKE` и `pin-con-pdn` на `gph3-4`).

### Этап A — Без изменения ядра (можно запустить сегодня)

**Цель:** снять все неизвестные с живого чипа BCM4383 и проверить, что реально происходит при `s2idle` без выгрузки `brcmfmac` (разделить `H1`/`H2`/`H3`, проверить `wowl`, `d3cold_allowed=0`, `power/wakeup`).

**Готовые файлы:**
- [`tools/wifi-sleep-diag.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-sleep-diag.sh)

**Команды на телефоне (под `root`):**
```bash
# 1. Read-only диагностика (полностью безопасно, ничего не меняет)
sudo bash wifi-sleep-diag.sh --info | tee /tmp/wifi-stage-a-info.txt

# 2. Один обратимый 30-секундный сон без выгрузки brcmfmac (базовый замер)
sudo bash wifi-sleep-diag.sh --test-stage-a --sec 30 | tee /tmp/wifi-stage-a-run1.txt

# 3. То же с d3cold_allowed=0 и попыткой включить WoWLAN (если прошивка отдаёт wowl)
sudo bash wifi-sleep-diag.sh --test-stage-a --sec 30 --no-d3cold --wowlan | tee /tmp/wifi-stage-a-run2.txt
```

**Как читать результат (`wifi-stage-a-*.txt`):**
- В `--info`:
  - `Flags: ... NoSoftRst+` → `D3hot -> D0` **не** сбрасывает логику чипа (усиливает `H1`); `NoSoftRst-` → подтверждает риск `H2`/`H3` (потребуется восстановление BAR-окон из Патча `0001` и, возможно, `pcie_no_d3=1`).
  - `PME(...D3hot+)` + наличие `WOWL` в `features` / `WoWLAN support` в `iw phy0 info` → можно проверить `iw phy0 wowlan enable magic-packet disconnect` уже на стоковом ядре; если `WoWLAN` отсутствует → нужен Патч `0002` (`WIPHY_WOWLAN_ANY`).
- В `--test-stage-a`:
  - `D3 ACK by ...` есть, `hot resume` есть → чип **уже** переживает `s2idle` без сброса (нужны только Этапы B2+C для удержания связи и пробуждения).
  - `D3 ACK by ...` есть, но `device lost its state in sleep, probing again` и `PRE BAR0_WIN != POST BAR0_WIN` → подтверждена **`H2`** (сброс `BAR0_WINDOW`); если `PRE BAR0_WIN == POST BAR0_WIN` → подтверждена **`H1`** (`0xC14 == 0` при живой прошивке) или **`H3`** (сброс при D3hot).
  - `Timeout on response for entering D3` → сбой самого `D3_INFORM` (стоп до разбора лога `dmesg`).

**Признаки остановки:** `fail` увеличился в `suspend_stats`, Wi-Fi не поднялся после сна, любые ошибки `ufs`/`ext4`/`Oops` в логе.
**Откат:** скрипт автоматически откатывает все временные файлы/sysfs по `trap cleanup EXIT`. Если что-то осталось вручную: `sudo rm -f /etc/omamobile/wifi-keep-across-sleep && sudo rmmod brcmfmac_wcc brcmfmac && sudo modprobe brcmfmac`.

---

### Этап B — Сохранение прошивки и ассоциации с AP в `s2idle` (только модули `brcmfmac.ko` + `brcmfmac-wcc.ko`)

#### Результаты первого прогона на телефоне (21.12.2026) и разбор двух падений

- **Этап A (`[V]`, [`phone/diag-info-20261221.txt`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/diag-info-20261221.txt)):** подтверждено `NoSoftRst+` у обоих (`0000:00:00.0` и `0000:01:00.0`), `PME(D0+,D1+,D2+,D3hot+,D3cold+)` у BCM4383, окна `BAR0_WIN=0x18001000`, `BAR1_WIN=0x00800000`, `PMCSR=0x4008` **сохраняются без изменений** до и после сна, `D3 ACK by shared-memory mailbox after 7543 us`. Гипотеза **`H1` полностью подтверждена**.
- **Этап B, прогон 1 (`[V]`, [`phone/stage-b-first-20261221.log`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/stage-b-first-20261221.log)):** `resume check: intmask=0x00000000 shared_addr=0x0081acf4 (expect 0x0081acf4) alive=1` → `hot resume`. По консоли прошивки BCM4383 спокойно прожил весь 45-секундный сон (`wl0 wlc_sdb_check_and_do_nonrsdb_switch` каждые 1.024 с до `000047.040`). Но в момент возобновления (`000047.347`) произошли два события:
  1. **Падение ядра через 9 с ([`phone/stage-b-kernel-oops-20261221.log`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/stage-b-kernel-oops-20261221.log)) — ПРИЧИНА НАЙДЕНА И ДОКАЗАНА ПО КОДУ `[V]`:**
     - Перед сном `NetworkManager` настроил `NL80211_CMD_SET_WOWLAN` → `nl80211_set_wowlan()` ([`net/wireless/nl80211.c:16009-16015`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/net/wireless/nl80211.c#L16009-L16015)) выделил `rdev->wiphy.wowlan_config` через `kmemdup()`.
     - После краша прошивки `brcmf_fw_crashed()` → `brcmf_core_bus_reset()` → **`brcmf_pcie_reset()`** ([`pcie.c:2166-2207`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c#L2166-L2207)) вызвал `brcmf_detach(dev)` **без `brcmf_free(dev)` (`wiphy_free`)**, то есть **повторно использовал тот же самый `struct wiphy` (`phy4`)**!
     - Внутри `brcmf_cfg80211_detach()` → **`wiphy_unregister()`** ([`net/wireless/core.c:1379`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/net/wireless/core.c#L1379)) вызвался `cfg80211_rdev_free_wowlan(rdev)` ([`net/wireless/core.h:149-167`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/net/wireless/core.h#L149-L167)), который выполнил `kfree(rdev->wiphy.wowlan_config)`, **НО НЕ ОБНУЛИЛ `rdev->wiphy.wowlan_config = NULL`** (в отличие от `rdev->coalesce = NULL` на соседней строке `core.c:1381`!).
     - После перезагрузки прошивки на том же `phy4` висел **висячий указатель** `phy4->wowlan_config` на уже переиспользованный SLUB-объект. Через ~7 с `NetworkManager` снова отправил `NL80211_CMD_SET_WOWLAN` → `cfg80211_rdev_free_wowlan()` прочитал мусорный указатель `0x00000171821982c0` и передал его в `kfree+0x4c/0x33c`, вызвав Oops и повреждение SLUB (каскад `alloc_inode` / `__d_instantiate`).
     - **Исправление в Патче `0002` (работает одним `brcmfmac.ko` без перепрошивки `cfg80211.ko`):** сразу после `wiphy_unregister(cfg->wiphy)` в `brcmf_cfg80211_detach()` и на ветке `wiphy_unreg_out:` в `brcmf_cfg80211_attach()` принудительно выставляется `cfg->wiphy->wowlan_config = NULL`; в `brcmf_free_wiphy()` обнуляются все освобождённые указатели (`wowlan`, `iface_combinations`, `bands[*]`); в `brcmf_cfg80211_resume()` при `bus_if->state != BRCMF_BUS_UP` безопасно сбрасываются флаги `cfg->wowl.*` без iovar-запросов. *(Заодно зафиксирован upstream-баг в `net/wireless/core.h:165`: не хватает `rdev->wiphy.wowlan_config = NULL;`.)*
  2. **Падение прошивки — уточнено на прогонах B1 и B1+`pcie_no_d3=1` ([`phone/wifi-step-b1.txt`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/wifi-step-b1.txt), [`phone/wifi-step-b1-nod3.txt`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/wifi-step-b1-nod3.txt), [`phone/timing-b1-20261221.txt`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/timing-b1-20261221.txt)) — прошивка падает при ВХОДЕ в D3, сразу после `D3 ACK`, ещё до заморозки `[V + I]`:**
     - В обоих прогонах (`pcie_no_d3=0` и `pcie_no_d3=1`) уже на **`resume step 2/5`** (до `hostready` и любых действий при пробуждении) прочитано **`dtoh_mb=0x10000003`**, а отметка времени краша в консоли прошивки `000012.452` совпадает с моментом `D3 ACK` (через ~12,4 с после загрузки прошивки) `[V]`. Значит, `PCI_D3hot` и `hostready` при пробуждении не являются причиной этого трапа, а падение происходит **при входе в D3** (и на штатном драйвере «device lost its state» может быть следствием того же трапа).
     - **Расшифровка `dtoh_mb=0x10000003` по [`ref/bcmdhd4383/bcmpcie.h:514-532`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/bcmpcie.h#L514-L532) `[V]`:**
       - `0x00000001` = **`D2H_DEV_D3_ACK`**
       - `0x00000002` = **`D2H_DEV_DS_ENTER_REQ`** (запрос входа в Deep Sleep!)
       - `0x10000000` = **`D2H_DEV_FWHALT`** (трап прошивки; бит `0x00100000` `DS_ACK_TIMEOUT` = 0).
     - **Расшифровка `flags=0x70050107` по [`bcmpcie.h:47-121`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/bcmpcie.h#L47-L121) `[V]`:** `VERSION_7 | ASSERT_BUILT | DMA_INDEX | D2H_SYNC_XORCSUM | HOSTRDY_SUPPORT (0x10000000) | NO_OOB_DW (0x20000000) | INBAND_DS (0x40000000)`, `SHARED_DAR (0x80000000) = 0`.
     - **Кто обращается к `0x18001ffc` — проверено по [`ref/bcmdhd4383/hndsoc.h:125, 128`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/hndsoc.h#L125-L128) и [`aidmp.h:380, 401`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/aidmp.h#L380-L401) `[V + I]`:**
       - `CoreID: 135` (`0x18106000`) = **`APB_BRIDGE_ID` (`0x135`)**; `CoreID: 31` (`0x1813a000`) = **`ADB_BRIDGE_ID` (`0x031`, Asynchronous Domain Bridge между `DMN1_ARMBP` и `DMN0_PCIE`)** `[V]`.
       - `status=0x1` = **`AIELS_SLAVE_ERR`**, `flags=0x01111100` → бит 24 (`AXI_ERRLOG_FLAGS_WRITE_REQ`) = **1 (ЗАПИСЬ!)** в `0x18001ffc` (`PCIE2` `0x18001000 + 0xffc`) `[V]`.
       - Мастер транзакции — **собственный ARM CPU прошивки (`main_thread`, `pc 72c6fa, lr 72b877`)**, который получил `TRAP 4`, `dfsr=0x1c06` (Imprecise External Abort on Write, `dfar=0`); `axi id` `0x00010001` (вход ADB-моста `0x031`) → `0x000c000c` (порт ADB на APB-мосту `0x135`) `[V][I]`. Со стороны хоста `pcie-gs201.c`, `phy-zuma-pcie.c` не имеют `.pm`, ASPM выключен (`aspm-no-l0s`/`aspm-no-l1`), `brcmfmac` нигде не обращается к смещению `0xffc` `[V]`.
     - **Точные отличия `brcmfmac` от стокового `bcmdhd4383` при входе в D3 `[V]`:**
       1. **`host_cap` не записан (главная причина `DS_ENTER_REQ`):** в `bcmdhd` ([`dhd_msgbuf.c:4185-4215`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_msgbuf.c#L4185-L4215)) для всех `version >= 6` в `shared->host_cap` (смещение `84`, [`bcmpcie.h:409`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/bcmpcie.h#L409)) записывается `HOSTCAP_H2D_ENABLE_HOSTRDY | HOSTCAP_DS_NO_OOB_DW | HOSTCAP_UR_FW_NO_TRAP` (отключает Deep Sleep, если хост не реализует In-band DW), а поля `64..75` (`host_scb_addr`/`host_scb_size` в v7) не перезаписываются устаревшим `ringupd`. В `brcmfmac` (`pcie.c:2021`) для BCM4383 (`0x4449`, v7) `brcmf_pcie_set_host_cap()` **не вызывалась**, поэтому Deep Sleep оставался включён (отсюда `DS_ENTER_REQ` в `0x10000003`!), а `ringupd` затирал `host_scb_addr`. *(BCM4389 на Pixel 7 Pro входил в `is_4389_family()`, поэтому `host_cap` там записывался — и 31/31 `hot resume` проходили чисто!)*
       2. **Безусловная отправка `H2D_HOST_DS_ACK` в `brcmf_pcie_process_mb_data()` (`pcie.c:1174-1178`) во время D3:** при получении `DS_ENTER_REQ` драйвер ставит новое сообщение в H2D control ring и звонит в дверной звонок H2D DB0 **после `D3_INFORM`**. Стоковый `bcmdhd` ставит **`bus->skip_ds_ack = TRUE`** до отправки `D3_INFORM` ([`dhd_pcie.c:10483-10488, 13628-13634`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L10483-L10488)) и запрещает любые DB после `D3_INFORM`.
       3. **Обращения хоста после `D3_ACK`:** `brcmf_pcie_wait_d3_ack()` вызывает `brcmf_pcie_rx_process()` даже если `D3_ACK` уже получен; `brcmf_pcie_isr_thread()` (`pcie.c:1456`) зовёт `brcmf_pcie_bus_console_read()` и вновь включает прерывания; `brcmf_pcie_pm_enter_D3()` (`pcie.c:3594`) читает и пишет `BAR0 + mailboxint (0xC30)` после `D3_ACK`. В `bcmdhd` ([`dhd_pcie.c:13521-13531, 10261, 10726`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L13521-L13531)) прерывания маскируются и сбрасываются прямо внутри `dhd_bus_handle_d3_ack()`, после чего к BAR0/консоли не обращаются.

#### Прогон 21.12.2026 (`d3diag` + `pcie_set_host_cap=1`): чистый вход в D3 и разбор `srpwr` / пробуждения `[V]`

На живом Pixel 10a сборка `df855bbf…` дала два решающих факта **`[V]`**:
1. **Без `host_cap` (`pcie_hot_resume=1 pcie_d3_diag=1`):** подтверждено, что прошивка падает именно в течение 20 мс после `D3 ACK`: `d3 step 2/4: raw_mb=0x1, dtoh_mb=0x0` → `d3 step 3/4 +20ms: dtoh_mb=0x10000003` (`D3_ACK | DS_ENTER_REQ | FWHALT`).
2. **С `pcie_set_host_cap=1` (`wrote host_cap=0x00801407 (version=7 flags=0x70050107)`):**
   - `d3 step 2/4 post-ack: via=control message us=7283 raw_mb=0x00000001 htod_mb=0x00000000 dtoh_mb=0x00000000` — **ни `DS_ENTER_REQ`, ни `FWHALT`, идеальный вход в D3 за 7,3 мс!**
   - `d3 step 3/4 +20ms` занял ~580 мс и вернул `htod_mb=0xffffffff dtoh_mb=0xffffffff`.
   - При пробуждении: `resume step 1/5: bar0=0x18001000 bar1=0x00800000 mbint=0x00000000`, `resume step 2/5: intmask=0x390083c0 shared_addr=0xffffffff dtoh_mb=0xffffffff alive=0` → откат в `remove+probe` → `FW failed to initialize` + AER `CmpltAbrt` по `0x60400408` вплоть до перезагрузки.

**Точное объяснение по исходникам `bcmdhd4383` и `brcmfmac/pcie.c` `[V]`:**
- **BCM4383/2 (`0x4449`) использует `srpwr` (раздельные домены питания бэкплейна):** доказательство — собственная строка дампа прошивки [`phone/wifi-step-b1.txt:119`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/phone/wifi-step-b1.txt#L119) `srpwr: 0x00070600` (`REQON = 0x06 = DMN1_ARMBP | DMN2_MACAUX`, `STATUS = 0x07 = DMN0_PCIE | DMN1_ARMBP | DMN2_MACAUX`). После чистого `D3 ACK` прошивка гасит домен **`DMN1_ARMBP`** (ARM + TCM / BAR1), оставляя включённым always-on домен **`DMN0_PCIE`** (BAR0 `PCIE2`, поэтому **`intmask=0x390083c0`** жив!).
- **Обращение к BAR1/TCM при выключенном `DMN1_ARMBP` аппаратно завершается PCIe completion timeout / `CmpltAbrt` (`0xffffffff`)** (`pcie.c:865-872`) — отсюда ровно 580 мс на два чтения TCM в `d3 step 3/4` и `shared_addr=0xffffffff` в `resume step 2/5`, который в прежней версии Патча `0001` ошибочно обнулял `alive` вопреки живому `intmask=0x390083c0`.
- **Как `bcmdhd4383` будит чип до обращений к TCM (`[V]`):**
  1. Восстанавливает PCI config и **`BAR_COHERENT`** в `SSCTRL (0x88)` ([`dhd_pcie_linux.c:1580-1590`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie_linux.c#L1580-L1590)).
  2. Вызывает **`dhd_bus_hostready()`** ([`dhd_pcie.c:10960, 10224-10252, 803-807`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L10224-L10252)) — запись **`0x12345678`** в **не-DAR `hosttodev0doorbell1` (`BAR0 + 0x2144`)** (при `flags=0x70050107` бит `SHARED_DAR` = `0`, а в штатном `brcmfmac` `reginfo` не переключалась на `brcmf_reginfo_64_nodar` для BCM4383 и писала `1` в DAR `0xA24`!).
  3. Перед любым чтением/записью TCM на `MULTIBP_ENAB`-чипах запрашивает домен **`DMN1_ARMBP`** через **`si_srpwr_request()`** (`POWERCTL = BAR0 + 0x21E8`, бит `REQON` `BIT(1)<<8`, опрос `STATUS` `BIT(1)<<16`, [`dhd_pcie.c:937-946, 3921, 7074`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L937-L946)), а на старте/после FLR дополнительно поднимает **`DAR_POWERCTL` (`BAR0 + 0x2A0C`)** (`WAR to fix ARM cold boot`, [`dhd_pcie.c:2985-2991`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/bcmdhd4383/dhd_pcie.c#L2985-L2991)).
- **Почему `rmmod pcie_gs201 && modprobe pcie_gs201` не вывел чип из зависания `[V]`:**
  1. `brcmf_pcie_srpwr_domains()` (`pcie.c:873`) не включал `BRCM_PCIE_4383_DEVICE_ID` (`0x4449`), поэтому FLR в `brcmf_pcie_reset_device()` сбрасывал все `srpwr`-запросы, `DMN1_ARMBP` и `DAR_POWERCTL` оставались выключенными, и повторная загрузка прошивки всегда получала `CmpltAbrt` (`0x60400408`) / `FW failed to initialize`.
  2. BCM4383 — комбо-чип Wi-Fi + BT (`brcm,bcm4383-bt` на `uart18`, `BT_REG_ON = gpn8-0`). Пока `BT_REG_ON` поднят, опускание одного `WL_REG_ON` (`gph3-4`) при `rmmod pcie_gs201` **не обесточивает always-on PMU домен чипа** (прямо задокументировано в [`brcmfmac/pcie.c:955-961, 2396-2405`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c#L955-L961)).

#### Обновлённые патчи, восстановление без перезагрузки и порядок проверок по одному параметру

**Все новые функции по умолчанию ВЫКЛЮЧЕНЫ (`0`/`false`) — без параметров модуль ведёт себя идентично штатному `brcmfmac` (плюс безусловный фикс UAF `wowlan_config = NULL`).**

**Готовые файлы (собраны и stripped через [`build.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/build.sh)):**
- [`patches/0001-wifi-brcmfmac-pcie-opt-in-D3-entry-fixes-host_cap-an.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0001-wifi-brcmfmac-pcie-opt-in-D3-entry-fixes-host_cap-an.patch) — обновлённые opt-in параметры:
  - `pcie_set_host_cap`: пишет `host_cap` (`HOSTRDY | DS_NO_OOB_DW | UR_FW_NO_TRAP`), пропускает `ringupd`, переключает `reginfo` на `brcmf_reginfo_64_nodar` (`0x140/0x144`) при `SHARED_DAR == 0`, и использует `bcmdhd` не-DAR DB1 (`0x2144 = 0x12345678`) для `hostready`;
  - `pcie_srpwr`: **`0`** = выкл (сток); **`1`** = `DMN1_ARMBP` + `DAR_POWERCTL (0x2A0C)` + `BAR_COHERENT` на probe/FLR/resume и освобождение `DMN1_ARMBP` в `POWERCTL` после `D3 ACK` (чтобы чип спал экономно); **`2`** = то же, но без освобождения `DMN1_ARMBP` при входе в D3 (контрольный/резервный режим);
  - `pcie_db7_trap`: разрешает DB7 quiesce trap (`0xdead0002` в `0x2174`) на `brcmf_pcie_remove()` для BCM4383 (если `flags2 & TRAP_ON_HOST_DB7` и `DMN1_ARMBP` поднят);
  - `pcie_hot_resume`: на `resume step 1..2/5` читает **только BAR0** (`intmask`, `mailboxint`, `POWERCTL 0x21E8`, `DAR_POWERCTL 0x2A0C`) — при `intmask != 0 && != 0xffffffff` сразу ставит `alive=1` **до** чтения TCM, затем поднимает `srpwr` (если включён), звонит `hostready` DB1 (`0x2144=0x12345678`), ждёт до 50 мс поднятия бита `DMN1_ARMBP` (`BIT(17)` в `POWERCTL`), и **только после этого** читает `shared_addr`/`dtoh_mb` (`resume step 4/5`) и запускает кольца (`resume step 5/5`);
  - `pcie_d3_diag`: безопасный BAR0-only лог `d3 step 1/4..4/4` (при `pcie_set_host_cap=1` или `pcie_d3_clean=1` **не читает TCM** после `D3 ACK` — логирует `pwrctl`, `intmask`, `mbint`);
  - `pcie_d3_clean`, `pcie_d3_ds_mode=0..2`, `pcie_hostready_mode=0..3`, `pcie_no_d3`.
- [`patches/0002-wifi-brcmfmac-fix-wowlan_config-UAF-on-reset-and-add.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0002-wifi-brcmfmac-fix-wowlan_config-UAF-on-reset-and-add.patch) — безусловный фикс UAF `wowlan_config` + opt-in `wowlan_any`, `suspend_pm_max`, `suspend_arp_nd`, `suspend_bcn_li_dtim`, `suspend_nd_ra_filter`, `suspend_pkt_filter`.
- [`tools/wifi-recover.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-recover.sh) — восстановление BCM4383 **без перезагрузки телефона**:
  - `--soft` (не трогает Bluetooth): выгружает `brcmfmac_wcc`, `brcmfmac`, `pcie_gs201` (опускает `PERST#` и `WL_REG_ON`), ждёт 300 мс, поднимает `pcie_gs201` и загружает `brcmfmac` с `pcie_srpwr=1` (поднимает `DMN1_ARMBP` + `DAR_POWERCTL` перед FLR/загрузкой FW);
  - `--cold` (если завис always-on домен): пока `pcie_gs201` выгружен (`WL_REG_ON` LOW), на 400 мс делает `unbind` → `bind` для BT serdev в `/sys/bus/serial/drivers/hci_uart_bcm` (опускает `BT_REG_ON = gpn8-0`), полностью обесточивая комбо-чип, затем поднимает BT и Wi-Fi.
- Готовые модули: `out/brcmfmac.ko` (715 KiB) и `out/brcmfmac-wcc.ko` (13 KiB), [`proposed/90-wifi-sleep-wowlan.conf`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/proposed/90-wifi-sleep-wowlan.conf), [`proposed/omamobile-stallion-wifi.wowlan`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/proposed/omamobile-stallion-wifi.wowlan).

**Установка обоих модулей на телефоне (без прошивки `boot_b`, без NM drop-in на шагах B1–B2):**
```bash
sudo install -D -m 644 brcmfmac.ko /usr/lib/modules/$(uname -r)/updates/brcmfmac.ko
sudo install -D -m 644 brcmfmac-wcc.ko /usr/lib/modules/$(uname -r)/updates/brcmfmac-wcc.ko
sudo depmod -a
```

**Порядок проверок по одному параметру (1 сон 30 с на шаг, смотреть `dmesg | grep -E 'wrote host_cap|d3 step|resume step|power domains|brcmf_fw_crashed|CmpltAbrt|Oops|BUG'`):**
1. **Шаг B1a (главный тест — `host_cap` + не-DAR `hostready` DB1 + BAR0-only проверки, БЕЗ `pcie_srpwr`):**
   `sudo rmmod brcmfmac_wcc brcmfmac && sudo modprobe brcmfmac pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1 pcie_d3_diag=1`
   Один сон 30 с (`wifi-sleep-diag.sh --test-stage-a --sec 30`). В логе проверяем:
   - `d3 step 2/4`: чистый `D3 ACK` (`raw_mb=0x1`, без `FWHALT`), `d3 step 3/4 +20ms (BAR0-only)`: **без задержки 580 мс**, видно `pwrctl` (упал ли бит 17 `DMN1_ARMBP`);
   - `resume step 2/5`: **`intmask=0x390083c0 ... alive=1`** (больше не падает в `alive=0`!);
   - `resume step 3/5`: `hostready bcmdhd reg=0x2144 val=0x12345678`;
   - `resume step 4/5`: поднялся ли `pwrctl` бит 17 от одного `hostready` DB1, совпадает ли `shared_addr == expect`, `dtoh_mb` без `FWHALT`, и дошло ли до **`resume step 5/5: hot resume complete`**!
2. **Шаг B1b (добавить `pcie_srpwr=1` — если в B1a `DMN1_ARMBP` не поднялся от одного DB1, или для надёжного FLR/recovery):**
   `sudo rmmod brcmfmac_wcc brcmfmac && sudo modprobe brcmfmac pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1 pcie_srpwr=1 pcie_d3_diag=1`
   1 сон 30 с. Ожидается: `d3 step 3/4` показывает отпущенный `DMN1_ARMBP`, а `resume step 4/5` показывает поднятый `pwrctl` (бит 17 = `1`), валидный `shared_addr`, `dtoh_mb` без `FWHALT` и **`resume step 5/5: hot resume complete`** + работающий Wi-Fi (`iw dev wlp1s0 scan` / `ping`).
3. **Шаг B1c (контрольный режим `pcie_srpwr=2` — только если в B1b отпускание `DMN1_ARMBP` в D3 дало сбой при пробуждении):**
   `sudo rmmod brcmfmac_wcc brcmfmac && sudo modprobe brcmfmac pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1 pcie_srpwr=2`
   Держит `DMN1_ARMBP` включённым во сне; 1 сон 30 с.
4. **Шаг B1d (проверка без `pcie_d3_diag` + 3 сна подряд):**
   С рабочей комбинацией из B1a/B1b/B1c без `pcie_d3_diag=1` прогнать 3 сна подряд по 30 с, убедиться в 0 `CmpltAbrt`, 0 `brcmf_fw_crashed`, 3/3 `hot resume complete`.
5. **Шаг B3 (удержание ассоциации с AP через `WIPHY_WOWLAN_ANY`):**
   К рабочей комбинации добавить `wowlan_any=1`, поставить [`90-wifi-sleep-wowlan.conf`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/proposed/90-wifi-sleep-wowlan.conf) (`wifi.wake-on-wlan=0x2`), перезагрузить NM, проверить `iw phy wowlan show` → `wake up on special any trigger`, прогнать 1 сон 30 с. Ожидается `iw dev wlp1s0 link` = прежний `Connected` сразу после сна без повторной ассоциации!
6. **Шаги B4–B8 (гигиена трафика по одному через `/sys/module/brcmfmac/parameters/...`):**
   - **B4:** `echo 1 | sudo tee /sys/module/brcmfmac/parameters/suspend_arp_nd` → 1 сон 30 с.
   - **B5:** `echo 1 | sudo tee /sys/module/brcmfmac/parameters/suspend_pm_max` → 1 сон 30 с.
   - **B6:** `echo 3 | sudo tee /sys/module/brcmfmac/parameters/suspend_bcn_li_dtim` → 1 сон 30 с.
   - **B7:** `echo 1 | sudo tee /sys/module/brcmfmac/parameters/suspend_nd_ra_filter` → 1 сон 30 с.
   - **B8:** `echo 1 | sudo tee /sys/module/brcmfmac/parameters/suspend_pkt_filter` → 1 сон 30 с.

**Признаки остановки на Этапе B:** любой Oops/WARNING в `dmesg`, `fail > 0` в `suspend_stats`, `CmpltAbrt` или `DMN1_ARMBP/TCM still unavailable after wake` даже при `pcie_srpwr=2`.
**Восстановление чипа без перезагрузки при любом зависании FW:**
```bash
sudo bash wifi-recover.sh --soft   # сначала без сброса BT (поднимает srpwr=1)
# Если FW по-прежнему не отвечает — полный холодный сброс комбо-чипа (WL_REG_ON + BT_REG_ON):
sudo bash wifi-recover.sh --cold
```
**Полный откат Этапа B:**
```bash
sudo rm -f /etc/omamobile/wifi-keep-across-sleep \
           /etc/NetworkManager/conf.d/zz-linuxonpixel-wifi-wowlan.conf \
           /usr/lib/modules/$(uname -r)/updates/brcmfmac.ko \
           /usr/lib/modules/$(uname -r)/updates/brcmfmac-wcc.ko
sudo depmod -a && sudo systemctl reload NetworkManager
sudo bash wifi-recover.sh --soft
```

---

### Этап C — Пробуждение процессора по входящему трафику (`WL_HOST_WAKE`, `gpa5-3` / `GIC_SPI 63`)

**Цель:** разбудить спящий в `s2idle` телефон по `ping` / входящему TCP-пакету (уведомлению) с другого хоста в Wi-Fi-сети.

**Важно про маски EINT (`EINT_WAKEUP_MASK[0..2]` в PMU) `[V]`:**
- Для **текущего `s2idle` (WFI-only)** прошивать патч `deep-sleep/patches/0002` **не обязательно**: `gpa5-3` подключён напрямую к `GIC_SPI 63` (`stock-0.dts:4714-4733`, проверено в нашем `stallion-overlaid.dtb:2678`), и для выхода из `s2idle` ядру Linux достаточно обычного `enable_irq_wake()` на этом SPI — ровно так сейчас работают пробуждения от RTC (`SPI 74`), кнопки питания (`SPI 22`) и модема `cp2ap_wakeup` (`SPI 61`) при нулевых `EINT_WAKEUP_MASK` ([`probe-report-20261221-default.txt`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/phone/probe-report-20261221-default.txt)).
- Для **будущего C2-in-s2idle и глубокого `SYS_SLEEP` (`mem`)** маски PMU **обязательны**: нужно размаскировать **`EINT_WAKEUP_MASK2` (`0x3a84`) бит 21** (`eint_num = 53` = `gpa5-3`) и включить бит 5 (`EINT_FAR`) в `WAKEUP_INT_EN` (`0x3a10`), что уже предусмотрено в `deep-sleep/patches/0002` — оба направления полностью совместимы.

**Двухшаговая проверка (сначала безопасный счётчик фронтов, потом боевое пробуждение):**

#### Шаг C1 (диагностика `gpa5-3` без риска петли пробуждений):
- Готовые файлы: [`overlays/stallion-wifi-wake-probe.dtso`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/overlays/stallion-wifi-wake-probe.dtso) (собран в `out/stallion-wifi-wake-probe.dtbo`) + [`modules/wlan-host-wake/wlan-host-wake.c`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/modules/wlan-host-wake/wlan-host-wake.c) (собран в `out/wlan-host-wake.ko`).
- Наложить `stallion-wifi-wake-probe.dtbo` через `fdtoverlay` в `vendor_kernel_boot_b` (как в [`cpuidle/build.sh`](file:///home/delarun/Projects/LinuxOnPixel/cpuidle/build.sh)), загрузить модуль сначала в режиме **только подсчёта** (`arm_wake=0`):
  ```bash
  sudo insmod wlan-host-wake.ko arm_wake=0 count_awake=0
  cat /sys/kernel/debug/wlan-host-wake/stats
  # Запустить 40-сек сон (RTC) и на 15-й секунде послать 5 ping на IP телефона с ПК
  sudo bash wifi-sleep-diag.sh --test-stage-a --sec 40 --wowlan
  cat /sys/kernel/debug/wlan-host-wake/stats
  ```
- **Ожидаемый вывод C1:** `sleep_edges > 0`! Это **аппаратное доказательство**, что BCM4383 действительно выставляет `WL_HOST_WAKE` (`gpa5-3`) при приходе пакета в D3 под `brcmfmac`.
- Затем включить пробуждение без пересборки `brcmfmac`:
  ```bash
  echo 1 | sudo tee /sys/module/wlan_host_wake/parameters/arm_wake
  # Усыпить телефон на 120 с по RTC, на 20-й секунде послать ping с ПК
  sudo rtcwake -m no -s 120 && sudo systemctl suspend
  # Телефон должен проснуться на ~20-й секунде (намного раньше RTC!), pm_wakeup_irq == IRQ wlan-host-wake
  cat /sys/power/pm_wakeup_irq
  grep wlan-host-wake /proc/interrupts
  ```

#### Шаг C2 (чистая интеграция прямо в `brcmfmac.ko`):
- Готовые файлы: [`patches/0003-wifi-brcmfmac-pcie-add-optional-out-of-band-host-wak.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0003-wifi-brcmfmac-pcie-add-optional-out-of-band-host-wak.patch) + [`overlays/stallion-wifi-sleep.dtso`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/overlays/stallion-wifi-sleep.dtso) (`out/stallion-wifi-sleep.dtbo`).
- **Не** применять одновременно `stallion-wifi-sleep.dtbo` и `stallion-wifi-wake-probe.dtbo` (оба берут `gpa5-3`).
- `stallion-wifi-sleep.dtbo` добавляет `interrupt-names = "host-wake"` (`<&gpa5 3 IRQ_TYPE_EDGE_RISING>`) на узел `wifi@0,0` и `pin-con-pdn = PREV` на `gph3-4` (`WL_REG_ON`). Патч `0003` находит IRQ `"host-wake"`, разрешает `wowl_supported`, взводит `enable_irq()` + `enable_irq_wake()` в `brcmf_pcie_pm_enter_D3()` при `wowl_enabled` и снимает в `brcmf_pcie_pm_leave_D3()`.
- Проверка: `dmesg | grep 'registered OOB host-wake IRQ'`, тест пробуждения по `ping` / уведомлению раньше RTC-таймера, проверка `/sys/power/pm_wakeup_irq`.

**Признаки остановки на Этапе C:**
- В C1 `sleep_edges == 0` при `ping` (хотя пакет доходит после просыпания по RTC): значит прошивка BCM4383 не дёргает `WL_HOST_WAKE`, пока PCIe-линк не опущен (см. §5 — запасной вариант).
- Непрерывный поток пробуждений сразу при уходе в сон (`sleep_edges` растёт мгновенно, `suspend` тут же прерывается): проверьте `gpio_level` в `/sys/kernel/debug/wlan-host-wake/stats` (возможно, линия осталась в HIGH до входа в сон или не работает фильтр broadcast).

**Откат Этапа C:** `echo 0 | sudo tee /sys/module/wlan_host_wake/parameters/arm_wake && sudo rmmod wlan_host_wake`, либо откат `vendor_kernel_boot_b` на резервный образ DTB и удаление `brcmfmac.ko` из `updates/`.

---

### Этап D — Расход батареи и гигиена трафика

**Цель:** убедиться, что широковещательный/мультикастовый шум локальной сети (ARP, mDNS, SSDP, IPv6 RA, NetBIOS) не будит телефон каждые несколько секунд, и измерить цену в миллиамперах.

**Готовые файлы:**
- Патч `0002` уже содержит настраиваемые параметры без пересборки:
  - `/sys/module/brcmfmac/parameters/suspend_bcn_li_dtim` (по умолчанию `3`, `0` — выкл, можно поднять до `5`–`10` для экономии);
  - `/sys/module/brcmfmac/parameters/suspend_pkt_filter` (по умолчанию `Y`: фильтр ID 100 «только Ethernet unicast» + `allmulti=0`).
- [`tools/wifi-wake-monitor.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-wake-monitor.sh) — замер до/после окна сна (счётчики пробуждений по IRQ, `hot_resume` vs `reprobe`, ток и заряд батареи).

**Команды на телефоне:**
```bash
# Снять снимок до 15-минутного или ночного сна и после него
sudo bash wifi-wake-monitor.sh | tee /tmp/wake-before.txt
# ... оставить телефон спать 30-60 минут без ручного пинга ...
sudo bash wifi-wake-monitor.sh | tee /tmp/wake-after.txt

# Тюнинг без перезагрузки (например, DTIM=5)
echo 5 | sudo tee /sys/module/brcmfmac/parameters/suspend_bcn_li_dtim
```

**Критерии нормы и остановки:**
- В спокойной домашней сети ожидается **< 2–5 пробуждений в час** по `brcmfmac-host-wake` / `wlan-host-wake` (только реальный unicast/push/keepalive TCP).
- Если пробуждений **> 10 в час** без уведомлений: включить `tcpdump -i wlp1s0 -nn -c 20` сразу после пробуждения или проверить `dmesg` на ошибки `pkt_filter_add unicast failed` (если прошивка требует другого формата фильтра или отключает ARP offload).
- **Дополнительный резерв по питанию (после стабилизации Этапов A–D):** в `zumapro-stallion.dts:1518-1519` сейчас стоят `aspm-no-l0s;` и `aspm-no-l1;`. После подтверждения стабильного `hot resume` можно отдельно проверить включение ASPM L1/L1.2 на `pcie_1`, чтобы снизить ток самого PCIe-линка в `s2idle`.

**Откат Этапа D:** `echo 0 | sudo tee /sys/module/brcmfmac/parameters/suspend_bcn_li_dtim` и `echo N | sudo tee /sys/module/brcmfmac/parameters/suspend_pkt_filter`.

---

### Этап E — Подготовка Wi-Fi к глубокому сну SoC (`SYS_SLEEP`, связка с `deep-sleep/`)

**Что происходит с `pcie_1` в `SYS_SLEEP` и почему без доработки Wi-Fi умрёт `[V]`:**
- В глубоком сне `SYS_SLEEP` (см. [`deep-sleep/REPORT.md`](file:///home/delarun/Projects/LinuxOnPixel/deep-sleep/REPORT.md)) APM/FlexPMU обесточивает домен `HSI2` (`pcie_1` @ `0x13120000`, `pcie_1_phy` @ `0x13160000`), сбрасывает регистры ELBI/DBI/iATU/PHY и изолирует PHY в PMU (`0x3ec8`).
- Сейчас ни [`pcie-gs201.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/pci/controller/dwc/pcie-gs201.c), ни [`phy-zuma-pcie.c`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/drivers/phy/samsung/phy-zuma-pcie.c) **не имеют `dev_pm_ops`**. В результате после `SYS_SLEEP` линк и PHY мертвы, а чтение конфига/BAR0 вешает шину или возвращает `0xffffffff`.
- При этом `phy-zuma-pcie.c` **уже** содержит всё необходимое для полного цикла (`zuma_pcie_phy_init()` снимает PMU-изоляцию `0x3ec8` бит 0 через SMC, `zuma_pcie_phy_power_on()` перепрограммирует PLL/PMA/PCS и выставляет PMU `PHY_CONFIGURED` бит 10, `zuma_pcie_phy_power_off()` возвращает `SOC 0x4000` на `osc_clk` и гасит PHY — патчить `phy-zuma-pcie.c` не нужно `[V]`).
- Также проверено, что в [`zumapro-stallion.dts:223-229`](file:///home/delarun/Projects/LinuxOnPixel/build/cache/ubuntu-mobile/kernel/sources/arch/arm64/boot/dts/exynos/google/zumapro-stallion.dts#L223-L229) пин **`WL_REG_ON` (`gph3-4`)** не имел `samsung,pin-con-pdn = <3>` (`PREV`), поэтому при гашении `HSI2` пин сбрасывался бы в LOW; оба наших оверлея (`stallion-wifi-sleep.dtso` и `stallion-wifi-wake-probe.dtso`) уже добавляют `wlan_reg_on_pins` с `pin-con-pdn = <EXYNOS_PIN_PDN_PREV>` (как в [`ref/dts/zuma-tegu-wlan.dtsi:24-31`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/dts/zuma-tegu-wlan.dtsi#L24-L31)) `[V]`.
- В `pcie-gs201.c:1032-1035` найден тонкий баг совместимости с `dw_pcie_suspend_noirq()`: `gs201_pcie_host_deinit()` разрушал `pwrctrl`-устройства при `!pci->suspended`, тогда как `dw_pcie_suspend_noirq()` ставит `pci->suspended = true` **после** вызова `deinit()` (`pcie-designware-host.c:1289-1291`), а также полностью пропускает suspend при отказе `pci_host_common_d3cold_possible()` `[V]`.

**Решение — Патч `0004` ([`patches/0004-PCI-gs201-add-opt-in-system-sleep-PM-for-SYS_SLEEP.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0004-PCI-gs201-add-opt-in-system-sleep-PM-for-SYS_SLEEP.patch), собранный модуль `out/pcie-gs201.ko`):**
- Добавляет `NOIRQ_SYSTEM_SLEEP_PM_OPS` в `pcie-gs201.c` с opt-in параметром **`pm_enable`** (по умолчанию **`0`** — поведение на 100% совпадает со стоком, переключается на лету в `/sys/module/pcie_gs201/parameters/pm_enable`):
  - **`pm_enable=0` (по умолчанию):** `suspend_noirq`/`resume_noirq` ничего не делают (сток).
  - **`pm_enable=1` (как Android для `EP_BCM_WIFI` — Wi-Fi остаётся жив во сне):** в `suspend_noirq` шлёт `PME_Turn_Off` (ELBI `0x06c`/`0x3bc`/`0x118`, опрос `IRQ0` b29 `PM_TO_ACK` и `LTSSM == L2_IDLE` `0x15` по [`ref/gs/pcie-exynos-rc.c:3477-3549`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/gs/pcie-exynos-rc.c#L3477-L3549) и `pcie-gs201-cp.c:1571-1597`), останавливает LTSSM, выставляет `pci->suspended = true` **до** `host_deinit()` (сохраняя `pwrctrl`), опускает `PERST#`, гасит PHY/клоки/питание PHY, **оставляя `WL_REG_ON` HIGH** (`skip_pwrctrl_off = true`). В `resume_noirq` снимает PMU-изоляцию PHY через `phy_init()`, настраивает PHY/I/A/ELBI/DBI/IOCC, поднимает `PERST#` + 20 мс и переобучает линк (после чего PCI core восстанавливает конфиг и BAR0/BAR1 `0000:01:00.0`, а затем работает `brcmf_pcie_pm_leave_D3()`!).
  - **`pm_enable=2` (гарантированное холодное выживание Wi-Fi в `SYS_SLEEP`):** тот же полный цикл `PME_Turn_Off` → L2 → PHY off/on, но **`WL_REG_ON` циклируется OFF/ON** (`skip_pwrctrl_off = false`) — после `SYS_SLEEP` линк и чип гарантированно поднимаются с перезагрузкой прошивки (или со штатным sleep-хуком выгрузки `brcmfmac`).

**Порядок безопасной проверки Патча `0004` (сначала в `s2idle`, до включения `SYS_SLEEP`!):**
1. Установить `pcie-gs201.ko` в `/usr/lib/modules/$(uname -r)/updates/pcie-gs201.ko`, выполнить `depmod -a`, перезагрузить `pcie_gs201` (при `pm_enable=0` ничего не меняется).
2. **Шаг E1 (тест `pm_enable=2` в `s2idle` без `brcmfmac` — проверка чистого подъёма PCIe-линка после PHY off/on):**
   ```bash
   echo 2 | sudo tee /sys/module/pcie_gs201/parameters/pm_enable
   # Обычный 30-сек сон (штатный хук выгружает brcmfmac):
   sudo rtcwake -m no -s 30 && sudo systemctl suspend
   dmesg | grep -E 'gs201-pcie|PM:|link up|0000:01:00.0' | tail -n 30
   ```
   Ожидается: `PM: entered L2 idle` → на выходе `PM resume_noirq` → `link up on try 1` → `brcmfmac` и Wi-Fi поднимаются штатно!
3. **Шаг E2 (тест `pm_enable=1` в `s2idle` с загруженным `brcmfmac` — проверка `hot resume` через `PERST#` при `WL_REG_ON` HIGH):**
   Включить рабочие параметры `brcmfmac` из Этапа B (`pcie_hot_resume=1 pcie_set_host_cap=1 pcie_d3_clean=1 pcie_srpwr=1`), выставить `echo 1 | sudo tee /sys/module/pcie_gs201/parameters/pm_enable`, прогнать 1 сон 30 с (`wifi-sleep-diag.sh --test-stage-a --sec 30`).
   - Если `resume step 5/5: hot resume complete` пройдёт и здесь — значит Wi-Fi готов оставаться на связи и в полном **`SYS_SLEEP`** (при наличии `stallion-wifi-sleep.dtbo` с `pin-con-pdn = PREV` на `gph3-4` и `deep-sleep/patches/0002` с маской `EINT_WAKEUP_MASK2` бит 21 для `gpa5-3`)!
   - Если после `PERST#` чип перейдёт в reprobe — `pm_enable=2` всё равно гарантирует рабочее выживание Wi-Fi в `SYS_SLEEP` (с перезагрузкой FW).
4. **Откат Этапа E:** `echo 0 | sudo tee /sys/module/pcie_gs201/parameters/pm_enable` (мгновенно, без перезагрузки) или удаление `/usr/lib/modules/$(uname -r)/updates/pcie-gs201.ko && sudo depmod -a`.

---

## 5. Честная оценка достижимости и запасной вариант

### Достижимо ли «на связи в `s2idle` с пробуждением по пакету» на BCM4383 + mainline `brcmfmac`?

- **Сохранение состояния и ассоциации в `s2idle` (Этап B): вероятность высокая (~80–90%) `[I]`.** Вся цепочка потери состояния в коде полностью объяснена (`cfg80211_leave_all` + невосстановленный `BAR0_WINDOW` / нулевой `0xC14` на rev ≥ 64), а физически чип и линк не обесточиваются. Даже если `D3hot -> D0` на железе делает soft-reset (`H3`), обход через `pcie_no_d3=1` оставляет контроллер в `D0` при сохранении `D3_INFORM` для прошивки.
- **Пробуждение по `WL_HOST_WAKE` (`gpa5-3`, Этап C): вероятность средняя (~60–70%) `[I]`.** Главное аппаратно-прошивное неизвестное — дёргает ли прошивка BCM4383 линию `WL_HOST_WAKE` после `D3_INFORM`, если PCIe-линк остался поднят (не переводился в L2/L3, как в `bcmdhd` + `exynos_pcie_rc_poweroff`).
  - **Хороший знак `[V]`:** в `bcmdhd` прошивка BCM4383 выставляет `WL_HOST_WAKE` как стандартный OOB-импульс при любом H2D/D2H-событии после получения `H2D_HOST_D3_INFORM`, когда шина находится в состоянии D3 (а `brcmf_pcie_pm_enter_D3()` **шлёт ровно тот же `BRCMF_H2D_HOST_D3_INFORM`** и отключает `mailboxmask`).
  - **Риск `[I]`:** если прошивка BCM4383 при живом PCIe-линке в D0/D3hot вместо `WL_HOST_WAKE` пытается слать обычный PCIe INTx/MSI (который в `brcmf_pcie_pm_enter_D3()` замаскирован, а у `pcie-gs201.c` нет wake-на-INTx), тогда в Шаге C1 мы увидим `sleep_edges == 0`.

### Что остаётся неизвестным до запуска на телефоне

1. Значение `NoSoftRst` (`+` или `-`) и `PME(D3hot)` в PCI Capabilities `0000:01:00.0` (проверяется в Этапе A за 10 секунд).
2. Меняются ли `BAR0_WIN (0x80)` и `BAR1_WIN (0x84)` после `s2idle`, и жива ли `shared_addr` в TCM после `D3hot -> D0` (проверяется в Этапах A и B).
3. Поддерживает ли прошивка BCM4383 на `stallion` iovar-команды `wowl`, `arpoe`, `ndoe`, `bcn_li_dtim`, `nd_ra_filter_enable`, `pkt_filter_add`/`pkt_filter_mode`/`pkt_filter_enable` (Этапы A и B).
4. Формирует ли BCM4383 rising edge на `gpa5-3` (`WL_HOST_WAKE`) при входящем unicast-пакете после `D3_INFORM` без опускания PCIe в L2/L3 (Шаг C1).
5. Реальный ток потребления в `s2idle` с поднятым линком `pcie_1` в `L0` (из-за `aspm-no-l1`) и частота ложных пробуждений в реальной сети (Этап D).

### Запасные варианты, если на Этапе B или C упрёмся в ограничение чипа/прошивки

1. **Если в Шаге C1 `sleep_edges == 0` при живом линке, но Этап B (`hot resume`) работает:**
   - **Вариант 1 (быстрый, для `s2idle`):** добавить `.irq_set_wake` в `gs201_pcie_intx_chip` (`drivers/pci/controller/dwc/pcie-gs201.c`, проброс `enable_irq_wake` на родительский `GIC_SPI 0x1b7` контроллера `pcie_1`) и оставить в `brcmf_pcie_pm_enter_D3()` размаскированным mailbox-прерывание D2H при `pcie_no_d3=1` — тогда входящий пакет разбудит `s2idle` прямо по штатному прерыванию PCIe INTx без `WL_HOST_WAKE` (только для `s2idle`, не для `SYS_SLEEP`).
   - **Вариант 2 (полный, как в Android и для `SYS_SLEEP`):** добавить `.suspend_noirq`/`.resume_noirq` (L2/L3 + `PERST#` + PHY poweroff/on) в `pcie-gs201.c` / `phy-zuma-pcie.c` по образцу [`ref/gs/pcie-exynos-rc.c:3984-4155`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/gs/pcie-exynos-rc.c#L3984-L4155) и `pcie-gs201-cp.c`, плюс вызов `hostready` (DB1) в `brcmf_pcie_pm_leave_D3()`. Это существенно объёмнее (новый PM-путь контроллера PCIe + PHY), поэтому браться за него стоит только если Этап C1 докажет, что без L2/L3 чип не дёргает `gpa5-3`.
2. **Если `hot resume` невозможен на mainline `brcmfmac` (крайний случай):**
   - Периодические короткие просыпания по RTC (например, раз в 3–5 минут на 5 с для проверки push-соединений) при сохранённом unload/reload — дёшево по коду, но даёт задержку уведомлений и выше расход на частые `probe` + переподключения; либо порт `bcmdhd4383` на ядро 7.x (высокая стоимость сопровождения out-of-tree драйвера).

---

## 6. Созданные файлы и результаты проверки (`wifi-sleep/build.sh`)

Все артефакты собраны и проверены скриптом [`wifi-sleep/build.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/build.sh) без изменения исходного дерева ядра `K/` (`build/cache/ubuntu-mobile/kernel/sources`):

| Файл | Назначение | Проверка |
|---|---|---|
| [`build.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/build.sh) | Полная сборка и автопроверка патчей `0001..0004`, `brcmfmac.ko`, `brcmfmac-wcc.ko`, `pcie-gs201.ko`, `wlan-host-wake.ko`, оверлеев и скриптов на копии | `bash -n`, полный прогон `exit 0` (0 warning при `W=1`) |
| [`patches/0001-wifi-brcmfmac-pcie-opt-in-D3-entry-fixes-host_cap-an.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0001-wifi-brcmfmac-pcie-opt-in-D3-entry-fixes-host_cap-an.patch) | Этап B: opt-in `pcie_set_host_cap` (+ не-DAR `reginfo` и DB1 `0x2144=0x12345678`), `pcie_srpwr=0..2` (`DMN1_ARMBP` + `DAR_POWERCTL` + `BAR_COHERENT`), `pcie_db7_trap`, `pcie_d3_clean`, `pcie_d3_ds_mode`, BAR0-only `pcie_d3_diag`, `pcie_hot_resume` (wake до TCM), `pcie_hostready_mode`, `pcie_no_d3` | `git apply --check` на `K/` + сборка `brcmfmac.ko` (`W=1`, 0 warning) |
| [`patches/0002-wifi-brcmfmac-fix-wowlan_config-UAF-on-reset-and-add.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0002-wifi-brcmfmac-fix-wowlan_config-UAF-on-reset-and-add.patch) | Этап B/D: безусловный фикс UAF `wowlan_config` после `wiphy_unregister()` + opt-in `wowlan_any`, `suspend_pm_max`, `suspend_arp_nd`, `suspend_bcn_li_dtim`, `suspend_nd_ra_filter`, `suspend_pkt_filter` | `git apply --check` на `K/` + сборка `brcmfmac.ko` (`W=1`, 0 warning) |
| [`patches/0003-wifi-brcmfmac-pcie-add-optional-out-of-band-host-wak.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0003-wifi-brcmfmac-pcie-add-optional-out-of-band-host-wak.patch) | Этап C2: опциональный OOB IRQ `"host-wake"` в `brcmfmac/pcie.c` + очистка в `brcmf_pcie_reset()` | stacked `git apply --check` на копии `K/` + сборка `brcmfmac.ko` (`W=1`, 0 warning) |
| [`patches/0004-PCI-gs201-add-opt-in-system-sleep-PM-for-SYS_SLEEP.patch`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/patches/0004-PCI-gs201-add-opt-in-system-sleep-PM-for-SYS_SLEEP.patch) | Этап E (`SYS_SLEEP`): opt-in `pm_enable=0|1|2` (`PME_Turn_Off`, L2/L3, `PERST#`, PHY off/on, сохранение `pwrctrl`, `WL_REG_ON` HIGH или cycle) в `pcie-gs201.c` | `git apply --check` на `K/` + сборка `pcie-gs201.ko` (`W=1`, 0 warning) |
| [`out/brcmfmac.ko`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/out/brcmfmac.ko) (715 KiB), [`out/brcmfmac-wcc.ko`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/out/brcmfmac-wcc.ko) (13 KiB) | Готовые собранные модули (`0001..0003`, `llvm-strip --strip-debug`) | `ARCH=arm64 LLVM=1 W=1`, `vermagic: 7.3.0-rc6-omamobile-push1-pocket-1d246ceddf89 SMP preempt mod_unload aarch64`, sha256 `ccce1de1...` / `d5736291...` |
| [`out/pcie-gs201.ko`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/out/pcie-gs201.ko) (48 KiB) | Готовый собранный модуль `pcie-gs201` с Патчем `0004` (`pm_enable=0` по умолчанию) | `ARCH=arm64 LLVM=1 W=1` (0 warning), `llvm-strip --strip-debug`, sha256 `8fb2cebf...` |
| [`modules/wlan-host-wake/wlan-host-wake.c`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/modules/wlan-host-wake/wlan-host-wake.c), [`Kbuild`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/modules/wlan-host-wake/Kbuild) → `out/wlan-host-wake.ko` | Этап C1: отдельный модуль-счётчик и будильник `WL_HOST_WAKE` (`gpa5-3`, `GPIOD_ASIS`, debugfs) | `ARCH=arm64 LLVM=1 W=1` (0 warning), `llvm-strip --strip-debug`, sha256 `6cd1df70...` |
| [`overlays/stallion-wifi-sleep.dtso`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/overlays/stallion-wifi-sleep.dtso) → `out/stallion-wifi-sleep.dtbo` | Этап C2/E: пинмукс `gpa5-3`/`gph3-4` (`pin-con-pdn = PREV`) и `host-wake` IRQ на `wifi@0,0` | `cpp` + `dtc -@` + `fdtoverlay` на `stallion-overlaid.dtb`, sha256 `a55d2a5c...` |
| [`overlays/stallion-wifi-wake-probe.dtso`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/overlays/stallion-wifi-wake-probe.dtso) → `out/stallion-wifi-wake-probe.dtbo` | Этап C1/E: узел `linuxonpixel,wlan-host-wake` для `wlan-host-wake.ko` + `pin-con-pdn = PREV` на `gph3-4` | `cpp` + `dtc -@` + `fdtoverlay` на `stallion-overlaid.dtb`, sha256 `8121160e...` |
| [`proposed/90-wifi-sleep-wowlan.conf`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/proposed/90-wifi-sleep-wowlan.conf) | Drop-in для NetworkManager (`wifi.powersave=3`, `wifi.wake-on-wlan=0x2`) | значения сверены по `/usr/include/libnm/nm-setting-wireless.h` |
| [`proposed/omamobile-stallion-wifi.wowlan`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/proposed/omamobile-stallion-wifi.wowlan) | Хук `systemd-sleep` с логированием `hot resume` и автооткатом в unload/reload | `bash -n` |
| [`tools/wifi-sleep-diag.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-sleep-diag.sh) | Этап A/B: read-only снимок и обратимый тест сна на телефоне | `bash -n` |
| [`tools/wifi-recover.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-recover.sh) | Восстановление BCM4383 без перезагрузки (`--soft` с `pcie_srpwr=1`, `--cold` со сбросом `WL_REG_ON` + `BT_REG_ON`) | `bash -n` |
| [`tools/wifi-wake-monitor.sh`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/tools/wifi-wake-monitor.sh) | Этап C/D: подсчёт пробуждений, `hot_resume` и расхода батареи | `bash -n` |
| [`ref/`](file:///home/delarun/Projects/LinuxOnPixel/wifi-sleep/ref/) (`fetch_ref.py`, `gs/`, `dts/`, `bcmdhd4383/`) | Выгруженные на чтение GPL-исходники `android-gs-tegu-6.1-android16` | `py_compile`, 20 исходных файлов |
