# nornWIF

WiFi under [nornCore](../nornCore) on two chips, one API (nw/nw.h). On the ESP32, without
FreeRTOS or ESP-IDF: Espressif only ships the radio as binary libraries written against
an operating system adapter table; nornWIF implements that table over the nornOS
primitives, adds the chip glue (power domain, clocks, PHY calibration, interrupts), the
WPA supplicant for WPA2 personal, and a network device for [nornNET](../nornNET). On the
Raspberry Pi Pico 2 W, the CYW43439 through the vendored cyw43-driver on a gSPI bus, an
OS layer and a nornNET device of ours (see "The Pico 2 W" below). The result is a
station that scans, joins a network, gets an address by DHCP and carries TCP, and a soft
AP, with nornOS as the only kernel in the image. nornwif.mk picks the backend from BOARD
(esp32, pico2w).

Status 2026-11-03: scanning verified on the NodeMCU-32S (apps/nw01); joining a WPA2
network with the 4-way handshake, DHCP, ping, DNS and an HTTP GET over nornNET TCP
verified against the office access point (apps/nw02, HT20); apps/nw03 measures what
the receiver hears on a channel; apps/nw04 checks that a lost link comes back by
itself. TCP through the sink runs at 400 to 650 kB/s each way. Open items and
measurements in nornInternal/nornWIFI/plan.md. 2026-11-19: measured on both cores (RTOS_CFG_SMP) against
one, same throughput and latency, nornInternal/nornWIFI/plan.md step 6. 2026-12-08: the
Pico 2 W backend; nw01, nw02 (with throughput), nw06 and nornRTOS's wifi_http, device
and portal run there unchanged (nornInternal/nornCore/pico2w_plan.md step 7).

## Layout

    nornwif.mk        the module fragment a nornOS application includes (MODULES +=);
                      the backend follows BOARD
    nw/               our code, common to both chips
      nw.h            the API: nw_init, nw_start (nw_startNet, nw_dhcp with nornNET), nw_scan, nw_connect/nw_connectStart,
                      link state and reconnection, events, stats
      nw_types.h      the API's types (nw_err_t, nw_apRecord_t, the events, the reasons): Espressif's
                      under nornWIFI's names on the ESP32, our own on the CYW43; the Espressif names
                      stay as aliases on both
      nw_net.c        nw_startNet, nw_dhcp, nw_iface: the common case with nornNET
      nw_printf.c     formatting and logging for us and for the libraries
      nw_config.h, nw_internal.h
    nw/esp32/         the ESP32 backend
      nw_osi.c        the adapter table (wifi_osi_funcs_t): tasks, queues, semaphores,
                      mutexes, event groups, timers, heap, interrupts, events
      nw_phy.c        power domain, clock gates, resets, PHY init and calibration,
                      efuse MAC, random numbers
      nw_wifi.c       the station: init order, events, scan, connect
      nw_ap.c         the soft AP (compiled with NW_SOFTAP=1): start, stop, stations, its own nornNET device
      nw_netdev.c     the nornNET device of the station (compiled when NORNNET_DIR is set)
      nw_regulatory.c, nw_phy_init_data.c   tables from ESP-IDF, unchanged
    nw/cyw43/         the Pico 2 W backend on the vendored driver (below)
      cyw43_configport.h   what the driver asks of its host, answered with nornOS
      nw_cyw43_bus.c  the gSPI bus: a PIO state machine program (bit-bang behind a knob)
      nw_cyw43_os.c   tasks, lock, the host interrupt, timers, events, the driver's log
      nw_cyw43_netdev.c    the nornNET devices of the station and the AP
      nw_cyw43_sta.c, nw_cyw43_ap.c   the station and the soft AP on the driver's API
    cyw43/            georgerobotics' cyw43-driver (MIT), unchanged, with the 43439 firmware
    lib/esp32/        Espressif's binary libraries (Apache-2.0), VERSION says which
    include/          the ESP-IDF headers the libraries' API needs, and stubs/ for
                      what those headers include of the rest of ESP-IDF
    supplicant/       ESP-IDF's wpa_supplicant port (BSD), built as a library by
                      nornwif.mk; station WPA/WPA2 personal, and with NW_SOFTAP=1 the
                      hostapd part for WPA2-PSK on the soft AP
    port/             ROM symbols the libraries use
    apps/             test applications: nw01 scan, nw02 join + DHCP + ping + HTTP +
                      throughput, nw03 receiver check, nw04 reconnection, nw05 soak, nw06 soft AP
    tools/            test_all.sh runs the applications on the board

## How it fits nornOS

The radio needs about 350 KB of code, far more than the 128 KB of IRAM, so nornOS
gained the ability to run code from flash through the cache (FLASH_OBJS in a module
fragment, `rtos_port_flashInit` maps the pages before main). The libraries and the
supplicant run from flash; the parts Espressif marks for IRAM, the kernel and the
adapter stay in IRAM. Memory on the board with nw02 (nornOS + nornNET + nornWIF):
311 KB of flash code and constants, 71 KB IRAM, 59 KB of static DRAM, and the radio
takes about 29 KB of heap from the second SRAM bank the nornOS image does not use
(NW_HEAP_SPARE_START, 113 KB), leaving 84 KB there.

Two knobs trade speed for memory when an application needs the room (nornInternal/nornWIFI/plan.md has
the figures): `make nwNN NW_IRAM_OPT=0` runs the libraries' hot paths from flash too,
which halves the IRAM the radio takes, and `NW_SMALL=1` selects the small buffer
profile of nw_config.h. An application can also put its own code, nornNET, libgcc and
libc in flash with FLASH_OBJS in app.mk, as nw02 does: with everything in flash the
whole stack needs 24 KB of IRAM.

The libraries create one task ("wifi") and want timers and events delivered in task
context, so nornWIF owns two nornOS tasks: the radio task, which must be the highest
priority task of the application, and a service task below it that runs the timer
callbacks and hands events to the application's callback. nornOS tasks are static, so
both exist from `nw_init` on and the library's task starts when it asks for it.

## Using it

An application's app.mk:

    NORNNET_DIR = /path/to/nornNET          # optional
    MODULES    += $(NORNNET_DIR)/nornnet.mk
    NORNWIF_DIR = /path/to/nornWIF
    MODULES    += $(NORNWIF_DIR)/nornwif.mk

Its rtos_config.h needs RTOS_CFG_HEAP 1, RTOS_CFG_EVT_BITS 32, RTOS_CFG_EVGROUPS 1 (the
ESP32 backend) and two spare task ids at the top (NW_CFG_TASK_WIFI and
NW_CFG_TASK_SERVICE, by default the two highest). Keep RTOS_CFG_TIMER_TASK_PRIO 0: the adapter's own timer callbacks only
queue the radio's timer and wake the service task, a few instructions in the tick, and a
timer task adds a hop that was measured at 0.3 to 1.7 ms on the radio's timers for no
gain. Both modes work; an application that needs a timer task for timers of its own puts
it above the net task. Then, as apps/nw02 does:

    nw_init();                      /* before rtos_start; the heap in the spare RAM bank */
    ...
    nw_startNet();                  /* in a task: the radio and one interface on it */
    nw_connect("ssid", "password", 20000);
    nw_dhcp(15000);                 /* an address for it, within 15 s */
    nw_iface()->addr                /* where it ended up */

The long form is still there for an application that wants more than one interface or
its own heap: nw_initHeap(heap, size), nw_start(), nn_ifaceAdd(nw_netdev(), &iface, ...)
and nn_dhcpStart on it, as apps/nw02 does.

That is all: from then on the station keeps the link up by itself (NW_CFG_RECONNECT:
straight back after a loss, then a delay doubling from 1 s to 60 s between attempts)
until nw_disconnect, and nornNET follows the link (nn_netdevLinkChanged): on a loss it
forgets the device's ARP entries, on a return the DHCP client confirms the lease, so an
outage on the same network keeps the address and the TCP connections; a new address
ends the connections bound to the old one with NN_ERR_DOWN. nw_connectStart is the
non-blocking form, nw_linkState and the events (nw_onEvent, run in the service task,
which must not call nornNET) tell what happens. apps/nw04 exercises it: three forced
drops recover in about 160 ms with DHCP confirmed within 100 ms and a TCP connection
intact; a vanished network is retried with the growing delay.

With the nosh shell (nornSHELL) in the application's MODULES as well, nornwif.mk also
compiles `cmd/nw_cmd_wifi.c`: the `wifi` command (status, `scan`, `join [<ssid> [psk]]`,
`leave`), registered with `nosh_add(&nw_cmd_wifi)` and linked only then. `wifi join`
without arguments asks the application for credentials through
`nw_cmd_setCredentials(fn, arg)`, which is how an application keeps them in a store
(nornStore) without this module knowing the store; `examples/device` in nornRTOS shows
it. Without the shell the command is neither compiled nor linked.

### The soft AP

`NW_SOFTAP = 1` in app.mk compiles nw/nw_ap.c and, unless `NW_SOFTAP_WPA2 = 0`, the
hostapd part of the supplicant (WPA2-PSK on the AP, no WPA3, no WPS). Without it nothing
of the AP is in the image, to the byte. The AP exists for one thing, the configuration
portal (nornInternal/nornRTOS/portal_plan.md): a board without a network to join opens
`nornSpot`, is told its SSID and password, and restarts as a station. It is therefore
one mode at a time, never beside the station:

    nw_startNet();                                  /* the radio, as always */
    nw_scan(records, &n, 6000);                     /* optional: the networks to offer */
    nw_apStartNet(NULL, nn_ip4(192, 168, 4, 1), nn_ip4(255, 255, 255, 0));
    ...                                             /* the portal; stations reach 192.168.4.1 */
    nw_apStop();                                    /* back to station mode, nw_connect works again */

`nw_apStart(&cfg)` without nornNET, or with a `nw_apConfig_t` for a name, password
(empty for an open AP), channel, station limit or a hidden SSID; NULL fields take the
defaults `NW_CFG_SOFTAP_SSID "nornSpot"`, `NW_CFG_SOFTAP_PSK "nornSpot"` (change it in
a product; empty, so an open AP, when the image was built with `NW_SOFTAP_WPA2 = 0`),
channel 1, four stations. The AP is a second nornNET device, `ap0`, whose
link follows the AP; nw_apStations(), nw_apStationList() (MAC and RSSI), nw_apGetStats()
and the events WIFI_EVENT_AP_START, _STOP, _STACONNECTED, _STADISCONNECTED and
_WRONG_PASSWORD through nw_onEvent tell what happens. With nosh, `wifi ap`, `wifi ap
start [<ssid> [psk|-]]` and `wifi ap stop` do the same from the console. apps/nw06 runs
it: a scan, the AP for a while with the stations and their DHCP discovers in the log,
then the stop. There is no DHCP server yet (that is nornNET's part of the portal plan),
so a station gets no address from the AP for now; a computer with a static address in
192.168.4.0/24 can ping the board.

Cost on the ESP32 (2026-12-06, nw06): nw_ap.c 2.6 KB of text and 157 bytes of bss; the
hostapd part 14.6 KB of text and 72 bytes of bss more; the AP takes 3.6 KB of the radio's
heap while it runs and 2.5 KB more per associated station, given back when they leave and
at nw_apStop. The radio library's own AP code is in every image already, referenced from
the station paths. A computer joined the WPA2 AP in 7 s, with eight of eight pings
answered at 2 to 5 ms and RSSI -48 dBm at arm's length.

The radio's log lines (`I (1234) wifi: ...`, from Espressif's libraries and from this
module) follow their own run time level `nw_log_level` (hal/log.h classes, LOG_INFO at
start; the module `wifi` for nosh's `log` when the application lists it with
log_setModules(), log_setLevel() sets it with the rest) as well as the
compile time cap NW_CFG_LOG_LEVEL: ESP error, warning, info and debug map onto the
classes of the same name, verbose counts as debug. `log warning` on the console, or a
level the application keeps in nornStore, quiets the info lines of association and DHCP
without a rebuild; the test is made before any formatting, so a line that is off costs
one compare. The default, INFO, prints what it printed before.

Build and run from this directory: `make nw01`, `make nw01-upload`, `make nw01-monitor`,
`make test-all`. The board must be on /dev/ttyUSB0 or PORT=... given. nw02 and nw04 read
the network from apps/nw02/nw_secrets.h, copied from nw_secrets.example.h and ignored by
git. `make nw04 EXTRA_CFLAGS=-DNW04_MANUAL=1` adds a two minute window to switch the
access point off and on for the real thing.

## Both cores (RTOS_CFG_SMP)

With nornCore's SMP option the library stays on core 0: the radio's interrupts are routed
and enabled on that core's matrix, so the two nornWIF tasks are pinned there (the build
needs `RTOS_CFG_SMP_AFFINITY 1`, checked at compile time) and a public call into the
library (`nw_start`, `nw_scan`, `nw_connectStart`, `nw_disconnect`, `nw_rssi`) moves its
caller to core 0 for the length of the call and back. The application's other tasks, and
nornNET's, run on either core. The spare heap begins at `RTOS_PORT_ROM_APP_CPU_END` in SMP
builds, above the memory the ROM's APP CPU start-up writes. The library's DPORT register
reads halt the other core for the read (the ESP32 DPORT erratum). Every choice between
the task and the ISR form of a kernel call goes through one test, `IN_ISR()` in nw_osi.c
(core 0 and inside the radio's interrupt): a task on core 1 is never in one, whatever
core 0 is doing. Verified with `examples/device` on the board: join, DHCP, HTTP reports,
store saves (nornInternal/nornCore/measurements/step17-flash-core1.md), and with nw02's
throughput test against one core (nornInternal/nornWIFI/plan.md step 6). One core: nothing of this is
compiled.

## The Pico 2 W (CYW43439)

The radio of the Pico 2 W is Infineon's CYW43439 on a one wire SPI bus (gSPI: power on
GPIO 23, data and interrupt on GPIO 24, chip select 25, clock 29), driven by the firmware
the host loads into it at start. The driver is George Robotics' cyw43-driver (cyw43/,
tag v2.0.0, MIT), vendored unchanged with the 43439 WiFi firmware and CLM blob (224 KB,
a constant in flash) and compiled into a library of its own; everything it asks of its
host is in nw/cyw43. WPA2 is the chip's own, so the supplicant is not in this image.

- **Bus** (nw_cyw43_bus.c): the register and byte transfers of the driver's internal
  interface, with pico-sdk's framing, over PIO0's state machine 0 and a six instruction
  program hand assembled in the file (the CPU feeds and drains the FIFOs; no DMA yet).
  Two state machine cycles a bit at clk_sys / 3: 25 Mbit/s. `NW_CYW43_BUS_BITBANG=1`
  builds the SIO bit-banged bus it was brought up with. The host interrupt is the data
  line, level high, held off around every transfer.
- **OS layer** (nw_cyw43_os.c): the same two tasks as on the ESP32. NW_CFG_TASK_WIFI
  polls the driver when the chip raises its interrupt or the driver asks (every 50 ms
  while its sleep count runs, as pico-sdk does), under one recursive lock every API call
  takes too; NW_CFG_TASK_SERVICE runs nornWIFI's timers and delivers the events to the
  policy and the application's callback. The driver's assert() goes to rtos_panic, its
  log lines to nornWIFI's log classes.
- **Station** (nw_cyw43_sta.c): the same reconnection policy as nw_wifi.c. The driver
  joins asynchronously; the outcome is read every 100 ms (no network, bad
  authentication, failure) and the link comes from the callbacks the driver would give
  lwIP. One deviation from the driver: it rejoins the network on every ICV error the
  chip reports, and after that rejoin no key exchange follows, so the link dies; the
  office access point gave one such error within a second of every key exchange while
  all traffic was fine. nornWIFI counts the error and keeps it from the driver
  (nornwif.mk compiles the driver's handler under another name; nw_cyw43_os.c stands in
  front of it). The chip negotiates the ciphers (WPA2 mixed).
- **Soft AP** (nw_cyw43_ap.c, NW_SOFTAP=1): WPA2-PSK or open; the chip reports no
  station events, so the associated stations are read once a second and the joins and
  leaves derived; no RSSI per station, no hidden SSID.
- **nornNET** (nw_cyw43_netdev.c): "wl0" and the AP's device, received frames copied
  into a pool buffer in the poll task, transmit through the driver's copy.
- **Not here**: nw03 (receiver check), nw04 (reconnection forcing) and nw05 (soak) use
  Espressif's API and stay ESP32 applications; power save is NW_CFG_PS as on the ESP32
  (none by default: the chip's PM2 would add latency); no Bluetooth.

Measured 2026-12-08 on the board at 150 MHz against the office access point (WPA2, channel
8/HT40, -57 dBm): firmware loaded and station up 0.81 s after reset; join 3 s; nw02 40 of
40 pings, 2.8 ms average; DNS; HTTP GET 929 bytes in 21 ms; TCP to and from the host's
sink 1197 kB/s up and 938 kB/s down, no retransmissions (the bit-banged bus: 925 and
359 kB/s; the ESP32: 400 to 650 each way). wifi_http's four requests, device's `wifi`
command (scan, join, leave) and DHCP, and portal's AP all run unchanged. Code: the driver
12.5 KB plus the 224 KB firmware, the bus 1.4 KB, the OS layer 2.0 KB (10 KB of RAM: the
two stacks and the event ring), the station 3.3 KB, the device 0.7 KB; nw01 is 253 KB of
flash in all, nw02 271 KB.

## The radio binaries

Five libraries from Espressif, taken from ESP-IDF v5.5.6 and kept in lib/: libnet80211
(the MAC), libpp (the lower MAC and power management), libcore, libphy (the PHY) and
librtc. Binary only, Espressif's licence (THIRD_PARTY_LICENSES.md). They see nornOS
through the OS adapter interface, version 8 of `wifi_osi_funcs_t`, implemented in
nw/nw_osi.c, and through the ROM's symbols in nornCore's esp32_rom.ld; the supplicant is
Espressif's wpa_supplicant port, source. The version is pinned on purpose: a newer
ESP-IDF may change the adapter version or the libraries' behaviour, so an upgrade is a
measured step (nw01 to nw05 on the board, the throughput tables in the plan), not a file
swap. 5.5.2 and 5.5.6 were compared on the way (identical libphy and librtc). The open
MAC (esp32-open-mac) was weighed and not taken: weeks for openness alone.

## Licences

Our code: Apache License 2.0 (LICENSE.md, NOTICE). lib/esp32: Espressif's binary libraries under Apache-2.0
(lib/LICENSE.*). include/: ESP-IDF headers, Apache-2.0. supplicant/: wpa_supplicant and
its ESP-IDF port, BSD (supplicant/COPYING).
