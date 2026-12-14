# cyw43-driver, vendored

The CYW43xx WiFi driver by George Robotics (https://github.com/georgerobotics/cyw43-driver),
tag v2.0.0 (commit bed438f119cf), MIT licence (LICENSE). `src/` is upstream's `src/`
directory unchanged; `firmware/` holds only what the Pico 2 W's CYW43439 needs: the
WiFi firmware with its CLM blob (`w43439A0_7_95_49_00_combined.h`, Infineon's binary,
redistributed for use with the chip, see ../THIRD_PARTY_LICENSES.md) and the NVRAM
settings (`wifi_nvram_43439.h`). The Bluetooth firmware and the other chips' blobs are
not carried.

Nothing in here is edited: nornWIFI's port lives in `../nw/cyw43/` (the gSPI bus, the
configuration header the driver includes as `cyw43_configport.h`, the OS layer, the
nornNET device and the nw.h API on top). To update, replace `src/` and the two firmware
files from a new tag and change the tag here and in THIRD_PARTY_LICENSES.md.

Of `src/` nornwif.mk compiles `cyw43_ll.c`, `cyw43_ctrl.c` and `cyw43_stats.c`; the
SDIO, Bluetooth and lwIP files are present for completeness and not built.
