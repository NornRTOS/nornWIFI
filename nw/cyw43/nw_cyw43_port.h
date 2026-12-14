#ifndef NW_CYW43_PORT_INCLUDED
#define NW_CYW43_PORT_INCLUDED
/**
 * @file nw_cyw43_port.h
 * What the CYW43 backend's files share: the pins, the GPIO primitives, the clock, the
 * lock, the poll task's hooks, the event and timer services of the service task, and the
 * nornNET devices. The driver's configuration header (cyw43_configport.h) maps the
 * driver's names onto these; the API files (nw_cyw43_sta.c, nw_cyw43_ap.c) use them
 * directly.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* The CYW43439 on the Pico 2 W (pico-sdk's pico2_w.h): power, one data line that is
   also the interrupt, chip select, clock. */
#define NWC_PIN_REG_ON      23u
#define NWC_PIN_DATA        24u
#define NWC_PIN_CS          25u
#define NWC_PIN_CLK         29u

/* ---- nw_cyw43_os.c ---------------------------------------------------------------- */

/** GPIO: SIO output or input (pull-up or pull-down), read, write. */
void nwc_pinConfig(uint32_t pin, bool output, bool pullUp, bool pullDown);
int nwc_pinRead(uint32_t pin);
void nwc_pinWrite(uint32_t pin, bool high);
/** Microseconds since start (the SoC's timer, 32 bits). */
uint32_t nwc_nowUs(void);
/** A tick of the kernel passes (the driver's waits); busy if the kernel is not running. */
void nwc_waitTick(void);
/** The one lock around the driver: recursive, task context. */
void nwc_lock(void);
void nwc_unlock(void);
void nwc_lockCheck(void);
bool nwc_lockHeld(void);
/** The host interrupt (level high on the data line) off around a bus transfer, since
    the line toggles meanwhile, and back on afterwards if the poll task wants it. */
void nwc_irqSuspend(void);
void nwc_irqResume(void);
/** The driver's end of poll: the interrupt on again. */
void nwc_postPoll(void);
/** Have the poll task run cyw43_poll (any context). */
void nwc_pollRequest(void);
/** Before rtos_start: the two tasks, the interrupt, the timers. */
void nwc_osInit(void);
/** An event for the service task: delivered to nw_wifi_event with a copy of \a data. */
void nwc_postEvent(int32_t id, const void *data, size_t size);
/** The driver's log lines, by nornWIFI's level (1 error .. 4 debug). */
void nwc_printf(int level, const char *fmt, ...);
/** Counters. */
void nwc_getStats(uint32_t *pEvents, uint32_t *pEventsDropped, uint32_t *pTimerCallbacks, uint32_t *pIsrs, uint32_t *pPolls);

/* ---- nw_cyw43_netdev.c (NW_CFG_NORNNET) --------------------------------------------- */

struct nn_netdev;
void nwc_netdevRegister(int itf, const char *name, const uint8_t mac[6]);
void nwc_netdevLink(int itf, bool up);
struct nn_netdev *nwc_netdevOf(int itf);
void nwc_netdevGetStats(int itf, uint32_t *pRx, uint32_t *pRxDropped, uint32_t *pTx, uint32_t *pTxErrors);

/* ---- nw_cyw43_sta.c / nw_cyw43_ap.c: the driver's link callbacks land here ----------- */

void nwc_staLinkChanged(bool up);
#if NW_CFG_SOFTAP
void nwc_apLinkChanged(bool up);
#endif

#endif  /* NW_CYW43_PORT_INCLUDED */
