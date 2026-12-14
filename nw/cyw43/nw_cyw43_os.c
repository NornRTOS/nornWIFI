/**
 * @file nw_cyw43_os.c
 * nornOS under the vendored cyw43-driver: the GPIO and time primitives, the one lock
 * around the driver, the poll task that runs cyw43_poll when the chip raises its
 * interrupt (the data line, level high, IO_BANK0) or the driver asks, the service task
 * that runs nornWIFI's timers and delivers the events to nw_wifi_event, and the driver's
 * log lines. Two tasks as on the ESP32: the poll task is NW_CFG_TASK_WIFI, the highest
 * of the application, the service task NW_CFG_TASK_SERVICE below it.
 */

#include <string.h>
#include <stdarg.h>
#include "rtos.h"
#include "nw.h"
#include "nw_internal.h"
#include "nw_cyw43_port.h"
#include "cyw43.h"
#include "port_regs.h"
#include "hal_arch.h"

#define TAG             "cyw43"

#define EV_POLL         1u          /* the poll task */
#define EV_TIMER        1u          /* the service task */
#define EV_EVENT        2u

/* The host interrupt: GPIO 24 level high in IO_BANK0's per core registers (RP2350
   datasheet 9.11: INTR/INTE/INTS 0..5 with four bits per pin). */
#define IO_INTE3        (SOC_IO_BANK0_BASE + 0x248u + 4u * (NWC_PIN_DATA / 8u))
#define IO_INTS3        PORT_REG(SOC_IO_BANK0_BASE + 0x278u + 4u * (NWC_PIN_DATA / 8u))
#define HOST_IRQ_BIT    (1ul << ((NWC_PIN_DATA % 8u) * 4u + 1u))

extern void nw_printf_init(void);
void nwc_busGetStats(uint32_t *pTransfers, uint32_t *pBytesOut, uint32_t *pBytesIn);   /* nw_cyw43_bus.c */

static uint8_t _stackPoll[NW_CFG_WIFI_STACK] __attribute__((aligned(8)));
static uint8_t _stackService[NW_CFG_SERVICE_STACK] __attribute__((aligned(8)));
static volatile bool _irqWanted;
static uint32_t _isrs, _polls, _events, _eventsDropped, _timerCallbacks;
static rtos_timer_t _sleepTimer;
#ifndef NW_CYW43_DEBUG
# define NW_CYW43_DEBUG 0           /* 1: a line a second with the interrupt, poll and bus counters */
#endif
#if NW_CYW43_DEBUG
static rtos_timer_t _debugTimer;
static volatile bool _debugDue;
#endif

/* ---- GPIO and time ------------------------------------------------------------------- */

void nwc_pinConfig(uint32_t pin, bool output, bool pullUp, bool pullDown)
{
    PADS_BANK0_GPIO(pin) = PADS_IE | PADS_DRIVE_4MA | PADS_SCHMITT | (pullUp ? PADS_PUE : 0u) | (pullDown ? PADS_PDE : 0u);
    IO_BANK0_GPIO_CTRL(pin) = IO_FUNCSEL_SIO;
    if(output)
        SIO_GPIO_OE_SET = 1ul << pin;
    else
        SIO_GPIO_OE_CLR = 1ul << pin;
}

int nwc_pinRead(uint32_t pin)
{
    return (int)((SIO_GPIO_IN >> pin) & 1ul);
}

void nwc_pinWrite(uint32_t pin, bool high)
{
    if(high)
        SIO_GPIO_OUT_SET = 1ul << pin;
    else
        SIO_GPIO_OUT_CLR = 1ul << pin;
}

uint32_t nwc_nowUs(void)
{
    return soc_nowUs();
}

void cyw43_delay_ms(uint32_t ms)
{
    if(ms * RTOS_CFG_TICK_HZ >= 1000ul)
        rtos_delay(RTOS_MS(ms));
    else
        hal_delayUs(ms * 1000ul);
}

void cyw43_delay_us(uint32_t us)
{
    hal_delayUs(us);
}

void nwc_waitTick(void)
{
    rtos_delay(1);
}

int64_t nw_timeUs(void)
{
    return (int64_t)rtos_getTimeUs();
}

bool nw_inIsr(void)
{
    return rtos_port_ipsr() != 0u;
}

uint32_t nw_heapFree(void)
{
#if RTOS_CFG_HEAP
    rtos_heapStats_t hs;
    rtos_heapStats(&hs);
    return (uint32_t)hs.free;
#else
    return 0;                                   /* the driver needs no heap */
#endif
}

/* The driver's assert(): newlib's handler would bring stdio and the exit path into the
   image; the panic record is nornOS's way. */
void __assert_func(const char *file, int line, const char *func, const char *expr)
{
    (void)func;
    NW_LOGE(TAG, "cyw43 assert %s:%d: %s", file, line, expr);
    rtos_panic(RTOS_PANIC_APPLICATION, (uint32_t)line, 0x43594734ul);  /* "CYW4" */
}

/* ---- the lock ------------------------------------------------------------------------ */

static rtos_sem_t _lockSem = RTOS_SEM_INIT_BINARY(1);
static volatile uint8_t _lockOwner = RTOS_NO_TASK;
static uint8_t _lockDepth;

void nwc_lock(void)
{
    const uint8_t me = rtos_getCurrentTask();
    if(_lockOwner == me)
    {
        ++ _lockDepth;
        return;
    }
    (void)rtos_semTake(&_lockSem, RTOS_FOREVER);
    _lockOwner = me;
    _lockDepth = 1;
}

void nwc_unlock(void)
{
    if(_lockOwner != rtos_getCurrentTask())
    {
        NW_LOGW(TAG, "unlock by task %u, owner %u", rtos_getCurrentTask(), _lockOwner);
        return;
    }
    if(--_lockDepth == 0)
    {
        _lockOwner = RTOS_NO_TASK;
        rtos_semGive(&_lockSem);
    }
}

bool nwc_lockHeld(void)
{
    return _lockOwner == rtos_getCurrentTask();
}

void nwc_lockCheck(void)
{
    if(!nwc_lockHeld())
        NW_LOGW(TAG, "driver entered without the lock by task %u", rtos_getCurrentTask());
}

/* ---- the host interrupt and the poll task -------------------------------------------- */

static inline bool inIsr(void)
{
    return nw_inIsr();
}

void nwc_pollRequest(void)
{
    if(inIsr())
        rtos_notifyFromIsr(NW_CFG_TASK_WIFI, EV_POLL, RTOS_NOTIFY_OR);
    else
        rtos_notify(NW_CFG_TASK_WIFI, EV_POLL, RTOS_NOTIFY_OR);
}

void cyw43_schedule_internal_poll_dispatch(void (*func)(void))
{
    (void)func;                                 /* always cyw43_poll */
    nwc_pollRequest();
}

static void hostIrq(void)
{
    if(IO_INTS3 & HOST_IRQ_BIT)
    {
        /* Level triggered: off until the poll has served the chip (nwc_postPoll). */
        SOC_CLR(IO_INTE3) = HOST_IRQ_BIT;
        _irqWanted = false;
        ++ _isrs;
        rtos_notifyFromIsr(NW_CFG_TASK_WIFI, EV_POLL, RTOS_NOTIFY_OR);
    }
}

void nwc_postPoll(void)
{
    _irqWanted = true;
    SOC_SET(IO_INTE3) = HOST_IRQ_BIT;
}

void nwc_irqSuspend(void)
{
    SOC_CLR(IO_INTE3) = HOST_IRQ_BIT;
}

void nwc_irqResume(void)
{
    hal_delayUs(1);                             /* the line settles after CS (pico-sdk: 100 ns) */
    if(_irqWanted)
        SOC_SET(IO_INTE3) = HOST_IRQ_BIT;
}

static void sleepTimerFired(void *arg)
{
    (void)arg;
    nwc_pollRequest();
}

#if NW_CYW43_DEBUG
static void debugTimerFired(void *arg)
{
    (void)arg;
    _debugDue = true;
    nwc_pollRequest();
}
#endif

static void pollTask(void *arg)
{
    (void)arg;
    for(;;)
    {
        uint16_t v = 0;
        rtos_notifyWait(&v, RTOS_FOREVER);
        if((v & EV_POLL) == 0)
            continue;
#if NW_CYW43_DEBUG
        if(_debugDue)
        {
            uint32_t transfers, out, in;
            _debugDue = false;
            nwc_busGetStats(&transfers, &out, &in);
            NW_LOGW(TAG, "dbg isrs %lu polls %lu pin %d inte %lu ints %lu sleep %lu wanted %d bus %lu/%lu/%lu",
                    (unsigned long)_isrs, (unsigned long)_polls, nwc_pinRead(NWC_PIN_DATA),
                    (unsigned long)(PORT_REG(IO_INTE3) & HOST_IRQ_BIT), (unsigned long)(IO_INTS3 & HOST_IRQ_BIT),
                    (unsigned long)cyw43_sleep, (int)_irqWanted, (unsigned long)transfers, (unsigned long)out, (unsigned long)in);
        }
#endif
        nwc_lock();
        if(cyw43_poll != NULL)
        {
            /* As pico-sdk's cyw43_do_poll: the sleep count runs down one per poll, with
               a poll every 50 ms while it lasts, and the bus is let sleep at zero. */
            if(cyw43_sleep > 0)
                -- cyw43_sleep;
            cyw43_poll();
            ++ _polls;
            if(cyw43_sleep > 0)
                rtos_timerStart(&_sleepTimer, RTOS_MS(50), 0);
            else
                rtos_timerStop(&_sleepTimer);
        }
        nwc_unlock();
    }
}

/* ---- the service task: timers and events ---------------------------------------------- */

static nwTimer_t *_pPendingTimers;

static void timerFired(void *arg)
{
    nwTimer_t *p = arg;
    const rtos_port_cs_t cs = rtos_port_enterCritical();
    if(!p->pending)
    {
        p->pending = 1;
        p->pNextPending = _pPendingTimers;
        _pPendingTimers = p;
    }
    rtos_port_exitCritical(cs);
#if RTOS_CFG_TIMER_TASK_PRIO > 0
    rtos_notify(NW_CFG_TASK_SERVICE, EV_TIMER, RTOS_NOTIFY_OR);
#else
    rtos_notifyFromIsr(NW_CFG_TASK_SERVICE, EV_TIMER, RTOS_NOTIFY_OR);
#endif
}

void nw_osi_timerInit(nwTimer_t *p, void (*fn)(void *), void *arg)
{
    p->fn = fn;
    p->arg = arg;
    p->pending = 0;
    p->pNextPending = NULL;
    rtos_timerInit(&p->t, timerFired, p);
}

void nw_osi_timerStart(nwTimer_t *p, uint32_t ms)
{
    rtos_timerStart(&p->t, RTOS_MS(ms) > 0 ? RTOS_MS(ms) : 1, 0);
}

static void unqueueTimer(nwTimer_t *p)
{
    nwTimer_t **pp;
    for(pp = &_pPendingTimers; *pp != NULL; pp = &(*pp)->pNextPending)
        if(*pp == p)
        {
            *pp = p->pNextPending;
            break;
        }
    p->pending = 0;
}

void nw_osi_timerStop(nwTimer_t *p)
{
    const rtos_port_cs_t cs = rtos_port_enterCritical();
    rtos_timerStop(&p->t);
    if(p->pending)
        unqueueTimer(p);
    rtos_port_exitCritical(cs);
}

static void runTimers(void)
{
    for(;;)
    {
        nwTimer_t *p;
        rtos_port_cs_t cs = rtos_port_enterCritical();
        p = _pPendingTimers;
        if(p != NULL)
        {
            _pPendingTimers = p->pNextPending;
            p->pending = 0;
        }
        rtos_port_exitCritical(cs);
        if(p == NULL)
            return;
        ++ _timerCallbacks;
        p->fn(p->arg);
    }
}

typedef struct nwcEvent
{
    int32_t id;
    uint16_t size;
    uint8_t data[NW_CFG_EVENT_DATA_MAX];
} nwcEvent_t;
static nwcEvent_t _eventRing[NW_CFG_EVENT_QUEUE];
static volatile uint8_t _evHead, _evTail;

void nwc_postEvent(int32_t id, const void *data, size_t size)
{
    rtos_port_cs_t cs;
    uint8_t next;
    if(size > NW_CFG_EVENT_DATA_MAX)
        size = NW_CFG_EVENT_DATA_MAX;
    cs = rtos_port_enterCritical();
    next = (uint8_t)((_evTail + 1u) % NW_CFG_EVENT_QUEUE);
    if(next == _evHead)
    {
        rtos_port_exitCritical(cs);
        ++ _eventsDropped;
        return;
    }
    _eventRing[_evTail].id = id;
    _eventRing[_evTail].size = (uint16_t)size;
    if(size != 0)
        memcpy(_eventRing[_evTail].data, data, size);
    _evTail = next;
    rtos_port_exitCritical(cs);
    ++ _events;
    if(inIsr())
        rtos_notifyFromIsr(NW_CFG_TASK_SERVICE, EV_EVENT, RTOS_NOTIFY_OR);
    else
        rtos_notify(NW_CFG_TASK_SERVICE, EV_EVENT, RTOS_NOTIFY_OR);
}

static void runEvents(void)
{
    while(_evHead != _evTail)
    {
        nwcEvent_t e;
        rtos_port_cs_t cs = rtos_port_enterCritical();
        e = _eventRing[_evHead];
        _evHead = (uint8_t)((_evHead + 1u) % NW_CFG_EVENT_QUEUE);
        rtos_port_exitCritical(cs);
        nw_wifi_event(e.id, e.size != 0 ? e.data : NULL, e.size);
    }
}

static void serviceTask(void *arg)
{
    (void)arg;
    for(;;)
    {
        uint16_t v = 0;
        rtos_notifyWait(&v, RTOS_FOREVER);
        if(v & EV_TIMER)
            runTimers();
        if(v & EV_EVENT)
            runEvents();
    }
}

/* ---- the log --------------------------------------------------------------------------- */

void nwc_printf(int level, const char *fmt, ...)
{
    char line[160];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = nw_vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if(n < 0)
        return;
    if(n >= (int)sizeof line)
        n = (int)sizeof line - 1;
    while(n > 0  &&  (line[n - 1] == '\n'  ||  line[n - 1] == '\r'))
        line[--n] = '\0';
    if(n > 0)
        nw_log(level, TAG, "%s", line);
}

/* ---- the chip's events, before the driver sees them ------------------------------------ */

/* The driver rejoins the network on every ICV error the chip reports (cyw43_ctrl.c,
   its issue 129), and after that rejoin no new key exchange follows: against the office
   access point the chip reported one ICV error within a second of every key exchange
   while unicast traffic was fine, and the rejoin loop killed the link each time (measured
   2026-12-08). Here the error is counted and kept from the driver; everything else goes
   on to its handler, which nornwif.mk compiles under the name below so that the
   vendored file stays as it is. */
void nwc_driverAsyncEvent(void *cb_data, const cyw43_async_event_t *ev);
static uint32_t _icvErrors;

void cyw43_cb_process_async_event(void *cb_data, const cyw43_async_event_t *ev)
{
    if(ev->event_type == CYW43_EV_ICV_ERROR)
    {
        ++ _icvErrors;
        NW_LOGD(TAG, "ICV error %lu from the chip, ignored", (unsigned long)_icvErrors);
        return;
    }
    nwc_driverAsyncEvent(cb_data, ev);
}

/* ---- the chip's identity ------------------------------------------------------------- */

void cyw43_hal_get_mac(int idx, uint8_t buf[6])
{
    (void)idx;
    memcpy(buf, cyw43_state.mac, 6);            /* from the OTP, set by cyw43_ll_bus_init */
}

void cyw43_hal_generate_laa_mac(int idx, uint8_t buf[6])
{
    /* No MAC in the chip's OTP (not seen on a Pico W): a locally administered one. */
    static const uint8_t laa[6] = { 0x02, 0x4E, 0x4F, 0x52, 0x4E, 0x01 };
    (void)idx;
    NW_LOGW(TAG, "no MAC in OTP, using a locally administered one");
    memcpy(buf, laa, 6);
}

/* ---- set-up and statistics ------------------------------------------------------------ */

void nwc_osInit(void)
{
    rtos_createTask(NW_CFG_TASK_WIFI, pollTask, NULL, _stackPoll, sizeof(_stackPoll));
    rtos_createTask(NW_CFG_TASK_SERVICE, serviceTask, NULL, _stackService, sizeof(_stackService));
    nw_printf_init();
    rtos_timerInit(&_sleepTimer, sleepTimerFired, NULL);
#if NW_CYW43_DEBUG
    rtos_timerInit(&_debugTimer, debugTimerFired, NULL);
    rtos_timerStart(&_debugTimer, RTOS_MS(1000), RTOS_MS(1000));
#endif
    rtos_port_attachInterrupt(IRQ_IO_BANK0, hostIrq);
    _irqWanted = true;                          /* the line is pulled down until the chip is on */
    SOC_SET(IO_INTE3) = HOST_IRQ_BIT;
}

/** The interrupt to task diagnostics (warning level), as the ESP32 adapter prints them. */
void nw_osi_diagDump(void)
{
    uint32_t transfers, out, in;
    nwc_busGetStats(&transfers, &out, &in);
    NW_LOGW(TAG, "isrs %lu polls %lu events %lu (dropped %lu) timers %lu; bus %lu transfers, %lu bytes out, %lu in",
            (unsigned long)_isrs, (unsigned long)_polls, (unsigned long)_events, (unsigned long)_eventsDropped,
            (unsigned long)_timerCallbacks, (unsigned long)transfers, (unsigned long)out, (unsigned long)in);
}

/** The ESP32 adapter measures its 1 ms tick; nothing of the kind here. */
uint32_t nw_osi_diagTickLate(uint32_t *pCount)
{
    *pCount = 0;
    return 0;
}

void nwc_getStats(uint32_t *pEvents, uint32_t *pEventsDropped, uint32_t *pTimerCallbacks, uint32_t *pIsrs, uint32_t *pPolls)
{
    *pEvents = _events;
    *pEventsDropped = _eventsDropped;
    *pTimerCallbacks = _timerCallbacks;
    *pIsrs = _isrs;
    *pPolls = _polls;
}
