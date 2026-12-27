# xnu_kernel_mediatek_mt6833

Early-bring-up MT6833 (Dimensity 700 / Redmi Note 10T 5G `camellia`) SoC layer modeled directly after [`open-mapple/xnu_kernel_mediatek_mt6781`](https://github.com/open-mapple/xnu_kernel_mediatek_mt6781).

## Exact differences vs MT6781
| Item | MT6781 (`spaced`) | MT6833 (`camellia`) |
|---|---|---|
| Virtual timer INTID | `19` | **`27`** (PPI 11 + 16, live-verified) |
| PMIC wrapper (`pwrap`) | `0x1000D000` | **`0x10026000`** (`0x10028000` ctrl) |
| Primary PMIC | MT6366 (MT6358 layout) | **MT6359P** (+ MT6360 on I2C5) |
| Framebuffer | `0x771B0000`, `1080x2412`, stride `4320` | **`0x7BA10000`**, `1080x2400`, stride **`4352`** (1088px BGRX) |
| `ramoops` console | `0x4D09F000` | **`0x4811F000`** (`pstore` `0x48090000..0x48170000`) |
| GICv3 on hot-jump | LK cold state | **Needs `GICR_WAKER` wake + SGI/PPI reset** (`uefi-camellia`) |
| Shared with MT6781 | — | GICD/GICR, UART0, TOPRGU, keypad, thermal, UFSHCI (`0x11270000`), Mali-G57 (`0x13000000`), `mfgcfg`, CONNSYS/`MT6631`, SCP |
| Next drivers to port | — | `MT6359P` pwrap/PMIC, `NT36672C` SPI4 touch, `MT6833` clock/DVFS/LVTS, `AW87559` audio |

Start with `cpus=1` and all writes disabled (`board_config_mapple.h`), then enable one boot-arg per verified milestone.
