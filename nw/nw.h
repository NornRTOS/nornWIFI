#ifndef NW_INCLUDED
#define NW_INCLUDED
/**
 * @file nw.h
 * nornWIF: a WiFi station (and soft AP) under nornOS, the same small API on two chips.
 * On the ESP32 Espressif's binary radio libraries run on an adapter over the nornOS
 * primitives (nw/esp32, nw_osi.c), on the Pico 2 W's CYW43439 the vendored cyw43-driver
 * over a bus and OS layer of ours (nw/cyw43); nornwif.mk picks the backend from BOARD.
 * Everything below except nw_init is called from a task after rtos_start.
 *
 * Errors are nw_err_t: NW_OK is 0 (nw_types.h; the Espressif names remain as aliases).
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "nw_types.h"
#include "nw_config.h"
#include "rtos.h"

/** The run time level of the radio's log lines, in nornCore's classes (hal/log.h:
    LOG_ERROR .. LOG_DEBUG), LOG_INFO at start. Set it directly, or list it for the
    application's `log` command and log_setLevel(): `{ "wifi", &nw_log_level }`. */
extern uint8_t nw_log_level;

/** Application callback for WiFi events: \a id is an NW_EVENT_* (NW_EVENT_STA_START,
    NW_EVENT_SCAN_DONE, NW_EVENT_STA_CONNECTED, NW_EVENT_STA_DISCONNECTED, ...) and \a data
    the matching nw_event* structure (nw_types.h), or NULL. Runs in the service task; the
    WiFi API may be called from it. */
typedef void (*nw_eventFunc_t)(int32_t id, const void *data, void *arg);

/** Before rtos_start: creates the radio and service tasks (NW_CFG_TASK_WIFI and
    NW_CFG_TASK_SERVICE) and, on the ESP32, gives the kernel heap the spare region of RAM
    the image never uses (NW_HEAP_SPARE_START, about 110 KB); the radio needs about 60 KB
    of it. The CYW43 needs no heap. An application that wants the heap elsewhere calls
    nw_initHeap() instead. */
void nw_init(void);

/** nw_init() with the kernel heap at \a heap, \a heapSize bytes; NULL for no heap of
    nornWIFI's making (the application made one). */
void nw_initHeap(void *heap, size_t heapSize);

/** Power the radio, initialise the library (on the CYW43: load its firmware) and start
    station mode. The station MAC comes from the chip; the nornNET device (NW_CFG_NORNNET)
    is registered. */
nw_err_t nw_start(void);

/** Scan all channels, blocking; fills up to *pCount records, strongest first, and sets
    *pCount to the number returned. */
nw_err_t nw_scan(nw_apRecord_t *pRecords, uint16_t *pCount, uint32_t timeoutMs);

/** Connect to \a ssid; \a password NULL or empty for an open network. Blocks until
    associated (NW_OK), refused (NW_FAIL, see the disconnect reason in the event) or
    \a timeoutMs elapsed (NW_ERR_TIMEOUT). After NW_OK the station keeps the link up
    by itself (NW_CFG_RECONNECT) until nw_disconnect; after an error nothing more
    happens. */
nw_err_t nw_connect(const char *ssid, const char *password, uint32_t timeoutMs);

/** The same without waiting: the outcome arrives as NW_EVENT_STA_CONNECTED or
    NW_EVENT_STA_DISCONNECTED (nw_onEvent), and from here on the station reconnects
    by itself after every loss, at once the first time and then with a growing delay,
    until nw_disconnect. */
nw_err_t nw_connectStart(const char *ssid, const char *password);

/** Leave the network and stop reconnecting. */
nw_err_t nw_disconnect(void);

bool nw_isConnected(void);

/** nw_linkState: down and idle, between attempts or attempting, or associated. */
#define NW_LINK_DOWN        0u
#define NW_LINK_CONNECTING  1u
#define NW_LINK_UP          2u
uint8_t nw_linkState(void);

/** Switch the automatic reconnection on or off at run time (NW_CFG_RECONNECT is the
    start value); switching it on while the link is down starts an attempt. */
void nw_setReconnect(bool on);

/** The reason code of the last NW_EVENT_STA_DISCONNECTED (NW_REASON_*), 0 if none. */
uint8_t nw_lastDisconnectReason(void);

/** RSSI of the associated access point in dBm, 0 when not connected. */
int8_t nw_rssi(void);

/** The station MAC address, valid after nw_start. */
const uint8_t *nw_mac(void);

#if NW_BACKEND_CYW43
/** The Pico 2 W's LED hangs on the radio chip's GPIO 0: on or off, after nw_start. */
void nw_led(bool on);
#endif

/** Register the application's event callback (one). */
void nw_onEvent(nw_eventFunc_t cb, void *arg);

/** Counters of the adapter and the device. */
typedef struct nw_stats
{
    uint32_t events;            /**< Events posted by the library. */
    uint32_t eventsDropped;     /**< Queue full. */
    uint32_t timerCallbacks;
    uint32_t isrs;              /**< Radio interrupts taken. */
    uint32_t rxFrames, rxDropped, txFrames, txErrors;   /**< nornNET device. */
    uint32_t heapFree, heapMinFree;
    uint32_t linkUps, linkDowns, reconnectAttempts;     /**< Associations, losses, attempts after a loss. */
} nw_stats_t;
void nw_getStats(nw_stats_t *pStats);

#if NW_CFG_NORNNET
struct nn_netdev;
/** The nornNET device of the station, registered by nw_start. Its link follows the
    association (nn_netdevLinkChanged): on a loss nornNET drops the device's ARP
    entries, on a return its DHCP client confirms the lease, or gets a new address,
    which ends the TCP connections bound to the old one with NN_ERR_DOWN. The
    application adds an interface and starts DHCP once, after nw_connect; nw04 shows
    it. The event callback runs in the service task, which is above the stack lock's
    ceiling: do not call nornNET from it. */
struct nn_netdev *nw_netdev(void);

/* ---- the common case with nornNET: one interface, DHCP (nw/nw_net.c) ---------------- */

struct nn_iface;

/** nw_start() plus the one interface most applications have: the module's nn_iface_t on
    the station device with no address yet, for nw_dhcp() to fill. nw_netdev() and
    nn_ifaceAdd remain for an application that wants more. */
nw_err_t nw_startNet(void);

/** Start DHCP on nw_startNet()'s interface and wait up to \a waitMs for an address (0:
    return at once; nw_dhcpBound() says when it arrived). The client keeps the lease
    renewed and follows the link by itself afterwards. From a task, after the station is
    connected (nw_connect(), or nw_isConnected() after nw_connectStart()).
    @return ESP_OK when bound within the time, ESP_ERR_TIMEOUT when not yet,
            ESP_FAIL if the client could not start. */
nw_err_t nw_dhcp(uint32_t waitMs);

/** True once nw_dhcp()'s client holds an address. */
bool nw_dhcpBound(void);

/** Release the lease and clear the address (DHCPRELEASE); nw_dhcp() starts over. */
nw_err_t nw_dhcpStop(void);

/** nw_startNet()'s interface (its addr, mask and gw), or NULL before nw_startNet(). */
const struct nn_iface *nw_iface(void);
#endif

#if NW_BACKEND_ESP32
/* Internal RAM of the ESP32 the nornOS image does not use: the second SRAM bank behind
   the ROM's data, free once the ROM loader has run. 113 KB, DMA capable. */
#if RTOS_CFG_SMP
/* The APP CPU's ROM start-up writes the DRAM from 0x3FFE4350 up to RTOS_PORT_ROM_APP_CPU_END
   when rtos_start releases the core, over a heap initialized before it (seen as a mutex
   created at 0x40000DF0). */
# define NW_HEAP_SPARE_START    ((void *)RTOS_PORT_ROM_APP_CPU_END)
# define NW_HEAP_SPARE_SIZE     (0x40000000ul - RTOS_PORT_ROM_APP_CPU_END)
#else
# define NW_HEAP_SPARE_START    ((void *)0x3FFE4350ul)
# define NW_HEAP_SPARE_SIZE     (0x40000000ul - 0x3FFE4350ul)
#endif
#endif  /* NW_BACKEND_ESP32 */

/* ---- the soft AP (NW_CFG_SOFTAP, make NW_SOFTAP=1; nw/nw_ap.c) ------------------------ */

#if NW_CFG_SOFTAP
#if NW_CFG_NORNNET
#include "nn_ip.h"
#endif

/** What the AP announces. NULL fields take the NW_CFG_SOFTAP_* defaults; an empty
    password makes the AP open, otherwise WPA2-PSK (8 to 63 bytes; on the ESP32 it needs
    NW_CFG_SOFTAP_WPA2, the default with the AP; the CYW43 has it in its firmware). */
typedef struct nw_apConfig
{
    const char *ssid;           /**< 1..32 bytes; NULL: NW_CFG_SOFTAP_SSID */
    const char *password;       /**< NULL: NW_CFG_SOFTAP_PSK; "": open */
    uint8_t channel;            /**< 1..13; 0: NW_CFG_SOFTAP_CHANNEL */
    uint8_t maxStations;        /**< 1..10; 0: NW_CFG_SOFTAP_MAX_STA */
    bool hidden;                /**< true: the SSID is not in the beacons */
} nw_apConfig_t;

/** Stop the station (it leaves its network and stops reconnecting) and start the AP;
    blocks until the AP is up (NW_EVENT_AP_START, within 5 s) or failed. After
    nw_start(), from a task. NULL: every default. The AP is one mode: nw_apStop()
    brings the station back; the two do not run side by side. */
nw_err_t nw_apStart(const nw_apConfig_t *pCfg);

/** Stop the AP (its stations are deauthenticated) and return to station mode, as after
    nw_start(): the application may nw_connect() again. */
nw_err_t nw_apStop(void);

bool nw_apIsUp(void);
/** Stations associated right now. */
uint8_t nw_apStations(void);
const uint8_t *nw_apMac(void);
const char *nw_apSsid(void);
uint8_t nw_apChannel(void);
bool nw_apIsOpen(void);
/** The associated stations with their RSSI (nw_staList_t: num, sta[].mac, sta[].rssi; the
    CYW43 gives no RSSI, 0). */
nw_err_t nw_apStationList(nw_staList_t *pList);

typedef struct nw_apStats
{
    uint8_t stations;
    uint32_t joins, leaves;                     /**< Associations and departures since start. */
    uint32_t wrongPasswords;                    /**< Four-way handshakes that failed on the MIC. */
    uint32_t rxFrames, rxDropped, txFrames, txErrors;   /**< The AP's nornNET device. */
} nw_apStats_t;
void nw_apGetStats(nw_apStats_t *pStats);

#if NW_CFG_NORNNET
/** The AP's nornNET device (NW_CFG_SOFTAP_DEV_NAME), registered by nw_apStart; its link
    is up while the AP runs. The application adds an interface with a static address, or
    takes nw_apStartNet(). */
struct nn_netdev *nw_apNetdev(void);

/** nw_apStart() plus an interface with the static address  addr /  mask on the AP
    device (no gateway): the address the stations reach the board at, and the one a DHCP
    server hands out from. */
nw_err_t nw_apStartNet(const nw_apConfig_t *pCfg, nn_ip4_t addr, nn_ip4_t mask);

/** nw_apStartNet()'s interface, or NULL before it. */
const struct nn_iface *nw_apIface(void);
#endif
#endif  /* NW_CFG_SOFTAP */

#endif  /* NW_INCLUDED */
