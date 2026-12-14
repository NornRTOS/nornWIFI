/**
 * @file nw_cyw43_sta.c
 * The station API of nornWIFI (nw.h) over the vendored cyw43-driver: start, scan,
 * connect with the same reconnection policy as the ESP32's nw_wifi.c, link state,
 * events. The driver joins asynchronously: cyw43_wifi_join returns at once, the outcome
 * shows in cyw43_wifi_link_status (polled from the service task every 100 ms while an
 * attempt runs) and in the link callbacks the driver would give lwIP
 * (nwc_staLinkChanged, from nw_cyw43_netdev.c, in the poll task). Everything is turned
 * into nornWIFI's events, delivered in the service task, where the policy and the
 * application's callback run, as on the ESP32. WPA2 is the chip's own: no supplicant.
 */

#include <string.h>
#include "rtos.h"
#include "nw.h"
#include "nw_internal.h"
#include "nw_cyw43_port.h"
#include "cyw43.h"
#include "cyw43_country.h"

#define TAG     "nw"

#ifndef NW_CFG_COUNTRY
# define NW_CFG_COUNTRY         CYW43_COUNTRY_WORLDWIDE
#endif
#ifndef NW_CFG_JOIN_TIMEOUT_MS
# define NW_CFG_JOIN_TIMEOUT_MS 15000ul     /* an attempt the chip never answers */
#endif
#define JOIN_POLL_MS            100ul
#ifndef NW_CYW43_DEBUG
# define NW_CYW43_DEBUG         0
#endif

/*
 * Local data
 */

static rtos_sem_t _scanSem = RTOS_SEM_INIT_BINARY(0);
static rtos_sem_t _connSem = RTOS_SEM_INIT_BINARY(0);
static volatile bool _started = false, _connected = false, _connecting = false;
static volatile uint8_t _lastReason = 0, _retriesLeft = 0;
static uint8_t _mac[6];
static nw_eventFunc_t _userCb = NULL;
static void *_userArg = NULL;
/* Reconnect policy: _want is the application's wish (nw_connect/nw_connectStart set it,
   nw_disconnect clears it), _blocking that nw_connect is waiting for the outcome of
   the current attempt and owns it. */
static volatile bool _want = false, _blocking = false, _auto = NW_CFG_RECONNECT != 0;
static volatile uint8_t _link = NW_LINK_DOWN;
static uint32_t _backoffMs = NW_CFG_RECONNECT_MIN_MS;
static nwTimer_t _reconnTimer, _joinTimer;
static uint32_t _linkUps, _linkDowns, _reconnectAttempts;
static char _ssid[33], _psk[65];
static uint32_t _joinStartMs;
static volatile bool _leaving;           /* nw_disconnect asked the chip to leave: the drop is ours */
static volatile bool _linkUp;            /* the driver's view, to report each change once */

static void scheduleReconnect(void);

/* The disconnected event, from the join poll (service task) or the link callback (poll task). */
static void postDisconnected(uint8_t reason)
{
    nw_eventStaDisconnected_t e;
    memset(&e, 0, sizeof(e));
    e.ssid_len = (uint8_t)strlen(_ssid);
    memcpy(e.ssid, _ssid, e.ssid_len);
    e.reason = reason;
    nwc_postEvent(NW_EVENT_STA_DISCONNECTED, &e, sizeof(e));
}

/* One join: the chip takes the network and works on it; the result comes later. */
static bool join(void)
{
    const size_t pskLen = strlen(_psk);
    int r;
    nwc_lock();
    /* WPA2_MIXED lets the chip take the group cipher the access point uses, TKIP included. */
    r = cyw43_wifi_join(&cyw43_state, strlen(_ssid), (const uint8_t *)_ssid, pskLen, (const uint8_t *)_psk,
                        pskLen != 0 ? CYW43_AUTH_WPA2_MIXED_PSK : CYW43_AUTH_OPEN, NULL, CYW43_CHANNEL_NONE);
    nwc_unlock();
    if(r != 0)
    {
        NW_LOGE(TAG, "cyw43_wifi_join: %d", r);
        return false;
    }
    _joinStartMs = rtos_getTimeUs() / 1000u;
    nw_osi_timerStart(&_joinTimer, JOIN_POLL_MS);
    return true;
}

/* The attempt's outcome, read from the driver every 100 ms (service task). */
static void joinPoll(void *arg)
{
    int status;
    (void)arg;
    if(!_connecting)
        return;
    nwc_lock();
    status = cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
    nwc_unlock();
    switch(status)
    {
    case CYW43_LINK_NONET:
        postDisconnected(NW_REASON_NO_AP_FOUND);
        break;
    case CYW43_LINK_BADAUTH:
        postDisconnected(NW_REASON_AUTH_FAIL);
        break;
    case CYW43_LINK_FAIL:
        postDisconnected(NW_REASON_ASSOC_FAIL);
        break;
    default:
        /* Still at it (JOIN), or dropped by the chip on the way (DOWN: the link callback
           reports that one). A silent attempt ends at the timeout. */
        if((uint32_t)(rtos_getTimeUs() / 1000u - _joinStartMs) >= NW_CFG_JOIN_TIMEOUT_MS)
        {
            nwc_lock();
            (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
            nwc_unlock();
            postDisconnected(NW_REASON_CONNECTION_FAIL);
        }
        else
            nw_osi_timerStart(&_joinTimer, JOIN_POLL_MS);
        break;
    }
}

/* From the driver (poll task): the station's link, up after the four-way handshake,
   down after a deauthentication or a loss. */
void nwc_staLinkChanged(bool up)
{
    if(up == _linkUp)
        return;                                         /* the driver reports a drop twice (DISASSOC, then LINK) */
    _linkUp = up;
    if(up)
    {
        nw_eventStaConnected_t e;
        memset(&e, 0, sizeof(e));
        e.ssid_len = (uint8_t)strlen(_ssid);
        memcpy(e.ssid, _ssid, e.ssid_len);
        nwc_postEvent(NW_EVENT_STA_CONNECTED, &e, sizeof(e));
    }
    else if(_leaving)
    {
        _leaving = false;
        postDisconnected(NW_REASON_ASSOC_LEAVE);        /* our own nw_disconnect */
    }
    else if(_connecting)
        postDisconnected(_psk[0] != '\0' ? NW_REASON_AUTH_FAIL : NW_REASON_ASSOC_FAIL);  /* dropped during the attempt */
    else
        postDisconnected(NW_REASON_BEACON_TIMEOUT);     /* the access point is gone, or we are out of its reach */
}

/* An attempt, from the event hook or the timer (service task). */
static void attempt(void)
{
    if(!_want  ||  _connected  ||  _connecting)
        return;
    ++ _reconnectAttempts;
    _retriesLeft = NW_CFG_CONNECT_RETRIES;
    _connecting = true;
    _link = NW_LINK_CONNECTING;
    if(!join())
    {
        _connecting = false;
        scheduleReconnect();
    }
    else
        NW_LOGI(TAG, "reconnecting");
}

static void reconnectFired(void *arg)
{
    (void)arg;
    attempt();
}

static void scheduleReconnect(void)
{
    if(!_want  ||  !_auto)
    {
        _link = NW_LINK_DOWN;
        return;
    }
    _link = NW_LINK_CONNECTING;
    NW_LOGI(TAG, "next attempt in %lu ms", (unsigned long)_backoffMs);
    nw_osi_timerStart(&_reconnTimer, _backoffMs);
    _backoffMs = _backoffMs * 2u < NW_CFG_RECONNECT_MAX_MS ? _backoffMs * 2u : NW_CFG_RECONNECT_MAX_MS;
}


/*
 * Events, in the service task
 */

void nw_wifi_event(int32_t id, const void *data, size_t size)
{
    nw_eventStaConnected_t connected;
    (void)size;
    switch(id)
    {
    case NW_EVENT_STA_START:
        _started = true;
        break;
    case NW_EVENT_STA_STOP:
        _started = false;
        break;
    case NW_EVENT_SCAN_DONE:
        rtos_semGive(&_scanSem);
        break;
    case NW_EVENT_STA_CONNECTED:
    {
        uint32_t ch[3] = { 0, 0, 0 };
        _connected = true;
        _connecting = false;
        _link = NW_LINK_UP;
        _backoffMs = NW_CFG_RECONNECT_MIN_MS;
        ++ _linkUps;
        nw_osi_timerStop(&_reconnTimer);
        nw_osi_timerStop(&_joinTimer);
        /* The channel and the access point for the event, asked of the chip here. */
        memcpy(&connected, data, sizeof(connected));
        nwc_lock();
        if(cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_CHANNEL, sizeof(ch), (uint8_t *)ch, CYW43_ITF_STA) == 0)
            connected.channel = (uint8_t)ch[0];
        (void)cyw43_wifi_get_bssid(&cyw43_state, connected.bssid);
        nwc_unlock();
        data = &connected;
        NW_LOGI(TAG, "connected to %.*s channel %u", (int)connected.ssid_len, (const char *)connected.ssid, connected.channel);
#if NW_CFG_NORNNET
        nwc_netdevLink(CYW43_ITF_STA, true);
#endif
        rtos_semGive(&_connSem);
        break;
    }
    case NW_EVENT_STA_DISCONNECTED:
    {
        const nw_eventStaDisconnected_t *pE = data;
        const bool wasUp = _connected;
        _connected = false;
        if(pE != NULL)
        {
            _lastReason = pE->reason;
            NW_LOGI(TAG, "disconnected, reason %u", pE->reason);
        }
        if(wasUp)
            ++ _linkDowns;
#if NW_CFG_NORNNET
        nwc_netdevLink(CYW43_ITF_STA, false);
#endif
        if(_connecting)
        {
            /* An attempt can fail on a lost frame; try again at once a few times. "No AP
               found" gets one such retry (a probe response can be lost too), after that
               the network is treated as gone and the growing delay takes over. */
            const bool again = _retriesLeft > 0  &&  _want
                               &&  (pE == NULL  ||  pE->reason != NW_REASON_NO_AP_FOUND  ||  _retriesLeft == NW_CFG_CONNECT_RETRIES);
            nw_osi_timerStop(&_joinTimer);
            if(again  &&  join())
            {
                -- _retriesLeft;
                NW_LOGI(TAG, "connecting again (%u left)", (unsigned)_retriesLeft);
            }
            else
            {
                _connecting = false;
                if(_blocking)
                    rtos_semGive(&_connSem);        /* nw_connect reports the failure */
                else
                    scheduleReconnect();
            }
        }
        else if(wasUp  &&  _want  &&  _auto)
        {
            /* The link was up and is gone: straight back, the backoff only grows when
               that fails. */
            _backoffMs = NW_CFG_RECONNECT_MIN_MS;
            attempt();
        }
        else
            _link = NW_LINK_DOWN;
        break;
    }
    default:
        break;                                      /* the AP's events pass through */
    }
    if(_userCb != NULL)
        _userCb(id, data, _userArg);
}

void nw_onEvent(nw_eventFunc_t cb, void *arg)
{
    _userCb = cb;
    _userArg = arg;
}


/*
 * API
 */

void nw_initHeap(void *heap, size_t heapSize)
{
#if RTOS_CFG_HEAP
    if(heap != NULL  &&  heapSize != 0)
        rtos_heapInit(heap, heapSize);
#else
    (void)heap; (void)heapSize;
#endif
    nwc_osInit();
    nw_osi_timerInit(&_reconnTimer, reconnectFired, NULL);
    nw_osi_timerInit(&_joinTimer, joinPoll, NULL);
}

void nw_init(void)
{
    nw_initHeap(NULL, 0);                           /* the driver needs no heap */
}

nw_err_t nw_start(void)
{
    uint32_t pm;
    const uint32_t t0 = rtos_getTimeUs();
    if(_started)
        return NW_ERR_INVALID_STATE;
    nwc_lock();
    cyw43_init(&cyw43_state);
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_STA, true, NW_CFG_COUNTRY);   /* power, firmware, the station interface */
    if((cyw43_state.itf_state & (1u << CYW43_ITF_STA)) == 0)
    {
        nwc_unlock();
        NW_LOGE(TAG, "the chip did not come up");
        return NW_FAIL;
    }
    pm = NW_CFG_PS == NW_PS_NONE ? CYW43_NONE_PM : NW_CFG_PS == NW_PS_MIN_MODEM ? CYW43_PERFORMANCE_PM : CYW43_DEFAULT_PM;
    if(cyw43_wifi_pm(&cyw43_state, pm) != 0)
        NW_LOGW(TAG, "power save setting refused");
    (void)cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, _mac);
#if NW_CYW43_DEBUG
    cyw43_state.trace_flags = CYW43_TRACE_ASYNC_EV;     /* every event of the chip in the log */
#endif
    nwc_unlock();
#if NW_CFG_NORNNET
    nwc_netdevRegister(CYW43_ITF_STA, NW_CFG_DEV_NAME, _mac);
#endif
    _started = true;
    nwc_postEvent(NW_EVENT_STA_START, NULL, 0);
    NW_LOGI(TAG, "station %02x:%02x:%02x:%02x:%02x:%02x started in %lu ms (cyw43-driver %u.%u.%u)",
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5], (unsigned long)((rtos_getTimeUs() - t0) / 1000u),
            CYW43_VERSION_MAJOR, CYW43_VERSION_MINOR, CYW43_VERSION_MICRO);
    return NW_OK;
}

/* ---- scan ---------------------------------------------------------------------------- */

static nw_apRecord_t *_scanRec;
static uint16_t _scanMax, _scanN;

static nw_authMode_t authOf(uint32_t flags)
{
    const bool wpa3 = (flags & CYW43_AUTH_FLAG_WPA3_SECURITY) != 0;
    const bool wpa2 = (flags & (CYW43_AUTH_FLAG_WPA2_SECURITY | CYW43_AUTH_FLAG_WPA2_SHA256_SECURITY)) != 0;
    const bool wpa = (flags & CYW43_AUTH_FLAG_WPA_SECURITY) != 0;
    if(flags & CYW43_AUTH_FLAG_ENTERPRISE_ENABLED)
        return NW_AUTH_ENTERPRISE;
    if(wpa3)
        return wpa2 ? NW_AUTH_WPA2_WPA3_PSK : NW_AUTH_WPA3_PSK;
    if(wpa2)
        return wpa ? NW_AUTH_WPA_WPA2_PSK : NW_AUTH_WPA2_PSK;
    if(wpa)
        return NW_AUTH_WPA_PSK;
    if(flags & CYW43_AUTH_FLAG_WEP_ENABLED)
        return NW_AUTH_WEP;
    return flags == 0 ? NW_AUTH_OPEN : NW_AUTH_OTHER;
}

/* One result per beacon heard (poll task, under the lock): one record per BSSID, the
   strongest reading kept. */
static int scanResult(void *env, const cyw43_ev_scan_result_t *pR)
{
    uint16_t i;
    nw_apRecord_t *pRec;
    (void)env;
    if(_scanRec == NULL)
        return 0;
    for(i = 0; i < _scanN; ++i)
        if(memcmp(_scanRec[i].bssid, pR->bssid, 6) == 0)
        {
            if(pR->rssi > _scanRec[i].rssi)
                _scanRec[i].rssi = (int8_t)pR->rssi;
            return 0;
        }
    if(_scanN >= _scanMax)
        return 0;
    pRec = &_scanRec[_scanN++];
#if NW_CYW43_DEBUG
    NW_LOGW(TAG, "scan: %.*s ch %u rssi %d auth flags 0x%08lx", (int)pR->ssid_len, (const char *)pR->ssid,
            (unsigned)pR->channel, (int)pR->rssi, (unsigned long)pR->auth_mode);
#endif
    memset(pRec, 0, sizeof(*pRec));
    memcpy(pRec->bssid, pR->bssid, 6);
    memcpy(pRec->ssid, pR->ssid, pR->ssid_len <= 32 ? pR->ssid_len : 32);
    pRec->primary = (uint8_t)pR->channel;
    pRec->rssi = (int8_t)pR->rssi;
    pRec->authmode = authOf(pR->auth_mode);
    return 0;
}

nw_err_t nw_scan(nw_apRecord_t *pRecords, uint16_t *pCount, uint32_t timeoutMs)
{
    cyw43_wifi_scan_options_t opts;
    const uint32_t t0 = rtos_getTimeUs();
    uint16_t i, j;
    int r;

    if(!_started)
        return NW_ERR_INVALID_STATE;
    memset(&opts, 0, sizeof(opts));
    _scanN = 0;
    _scanMax = *pCount;
    _scanRec = pRecords;
    nwc_lock();
    r = cyw43_wifi_scan(&cyw43_state, &opts, NULL, scanResult);
    nwc_unlock();
    if(r != 0)
    {
        _scanRec = NULL;
        NW_LOGE(TAG, "cyw43_wifi_scan: %d", r);
        *pCount = 0;
        return NW_FAIL;
    }
    while(cyw43_wifi_scan_active(&cyw43_state))
    {
        if((uint32_t)(rtos_getTimeUs() - t0) >= timeoutMs * 1000ul)
        {
            _scanRec = NULL;
            *pCount = 0;
            return NW_ERR_TIMEOUT;
        }
        rtos_delay(RTOS_MS(50));
    }
    _scanRec = NULL;
    /* Strongest first. */
    for(i = 1; i < _scanN; ++i)
    {
        const nw_apRecord_t rec = pRecords[i];
        for(j = i; j > 0  &&  pRecords[j - 1].rssi < rec.rssi; --j)
            pRecords[j] = pRecords[j - 1];
        pRecords[j] = rec;
    }
    *pCount = _scanN;
    nwc_postEvent(NW_EVENT_SCAN_DONE, NULL, 0);
    return NW_OK;
}

/* ---- connect ------------------------------------------------------------------------- */

nw_err_t nw_connectStart(const char *ssid, const char *password)
{
    const size_t ssidLen = ssid != NULL ? strlen(ssid) : 0;
    const size_t pwLen = password != NULL ? strlen(password) : 0;

    if(!_started)
        return NW_ERR_INVALID_STATE;
    if(ssidLen == 0  ||  ssidLen > 32  ||  pwLen > 64)
        return NW_ERR_INVALID_ARG;
    /* An attempt in progress (the policy's, or an earlier nw_connectStart's) is given up. */
    nw_osi_timerStop(&_reconnTimer);
    nw_osi_timerStop(&_joinTimer);
    if(_connecting  ||  _connected)
    {
        _want = false;
        _connecting = false;
        nwc_lock();
        (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        nwc_unlock();
    }
    memcpy(_ssid, ssid, ssidLen);
    _ssid[ssidLen] = '\0';
    memcpy(_psk, password != NULL ? password : "", pwLen);
    _psk[pwLen] = '\0';
    _retriesLeft = NW_CFG_CONNECT_RETRIES;
    _backoffMs = NW_CFG_RECONNECT_MIN_MS;
    _connecting = true;
    _want = true;
    _link = NW_LINK_CONNECTING;
    _lastReason = 0;
    if(!join())
    {
        _connecting = false;
        _want = false;
        _link = NW_LINK_DOWN;
        return NW_FAIL;
    }
    return NW_OK;
}

nw_err_t nw_connect(const char *ssid, const char *password, uint32_t timeoutMs)
{
    nw_err_t err;

    (void)rtos_semTake(&_connSem, RTOS_NO_WAIT);
    _blocking = true;
    err = nw_connectStart(ssid, password);
    if(err != NW_OK)
    {
        _blocking = false;
        return err;
    }
    if(!rtos_semTake(&_connSem, RTOS_MS(timeoutMs)))
    {
        _blocking = false;
        _want = false;
        _connecting = false;
        _link = NW_LINK_DOWN;
        nw_osi_timerStop(&_joinTimer);
        nwc_lock();
        (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        nwc_unlock();
        return NW_ERR_TIMEOUT;
    }
    _blocking = false;
    if(!_connected)
    {
        _want = false;
        _link = NW_LINK_DOWN;
        return NW_FAIL;
    }
    return NW_OK;
}

nw_err_t nw_disconnect(void)
{
    int r;
    _want = false;
    nw_osi_timerStop(&_reconnTimer);
    nw_osi_timerStop(&_joinTimer);
    _connecting = false;
    _link = NW_LINK_DOWN;
    if(!_started)
        return NW_ERR_INVALID_STATE;
    _leaving = _linkUp;
    nwc_lock();
    r = cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    nwc_unlock();
    return r == 0 ? NW_OK : NW_FAIL;
}

void nw_setReconnect(bool on)
{
    _auto = on;
    if(!on)
        nw_osi_timerStop(&_reconnTimer);
    else if(_want  &&  !_connected  &&  !_connecting)
        attempt();
}

uint8_t nw_linkState(void)
{
    return _link;
}

bool nw_isConnected(void)
{
    return _connected;
}

uint8_t nw_lastDisconnectReason(void)
{
    return _lastReason;
}

int8_t nw_rssi(void)
{
    int32_t rssi = 0;
    int r;
    if(!_connected)
        return 0;
    nwc_lock();
    r = cyw43_wifi_get_rssi(&cyw43_state, &rssi);
    nwc_unlock();
    return r == 0 ? (int8_t)rssi : 0;
}

const uint8_t *nw_mac(void)
{
    return _mac;
}

void nw_led(bool on)
{
    if(!_started)
        return;
    nwc_lock();
    (void)cyw43_gpio_set(&cyw43_state, 0, on);
    nwc_unlock();
}

void nw_getStats(nw_stats_t *pStats)
{
    uint32_t polls;
    memset(pStats, 0, sizeof(*pStats));
    nwc_getStats(&pStats->events, &pStats->eventsDropped, &pStats->timerCallbacks, &pStats->isrs, &polls);
#if NW_CFG_NORNNET
    nwc_netdevGetStats(CYW43_ITF_STA, &pStats->rxFrames, &pStats->rxDropped, &pStats->txFrames, &pStats->txErrors);
#endif
#if RTOS_CFG_HEAP
    {
        rtos_heapStats_t hs;
        rtos_heapStats(&hs);
        pStats->heapFree = (uint32_t)hs.free;
        pStats->heapMinFree = (uint32_t)hs.minFree;
    }
#endif
    pStats->linkUps = _linkUps;
    pStats->linkDowns = _linkDowns;
    pStats->reconnectAttempts = _reconnectAttempts;
}
