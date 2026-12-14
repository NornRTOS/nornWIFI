/**
 * @file nw_cyw43_ap.c
 * The soft AP of nw.h over the vendored cyw43-driver (NW_CFG_SOFTAP): start, stop, the
 * stations, its nornNET device. WPA2-PSK is the chip's own, so an AP with a password
 * needs nothing more in the image (NW_CFG_SOFTAP_WPA2 has no meaning here). The driver
 * reports no station events: the associated stations are read once a second and the
 * joins and leaves derived from the list; their RSSI is not available (0).
 */

#include <string.h>
#include "rtos.h"
#include "nw.h"
#include "nw_internal.h"
#include "nw_cyw43_port.h"
#include "cyw43.h"
#include "cyw43_country.h"

#if NW_CFG_SOFTAP

#define TAG     "ap"

#ifndef NW_CFG_COUNTRY
# define NW_CFG_COUNTRY     CYW43_COUNTRY_WORLDWIDE
#endif
#define STA_POLL_MS         1000ul

static volatile bool _up = false;
static volatile uint8_t _stations = 0;
static uint32_t _joins, _leaves;
static uint8_t _mac[6];
static char _ssid[33];
static uint8_t _channel;
static bool _open;
static nw_staList_t _list;
static nwTimer_t _staTimer;
#if NW_CFG_NORNNET
#include "nn_net.h"
#include "nn_ip.h"
static nn_iface_t _iface;
static bool _ifaceAdded;
#endif

/* The associated stations against the last reading: an event per change (service task). */
static void staPoll(void *arg)
{
    uint8_t macs[NW_AP_MAX_STA * 6];
    int n = NW_AP_MAX_STA, i, j;
    (void)arg;
    if(!_up)
        return;
    nwc_lock();
    cyw43_wifi_ap_get_stas(&cyw43_state, &n, macs);
    nwc_unlock();
    if(n < 0)
        n = 0;
    if(n > NW_AP_MAX_STA)
        n = NW_AP_MAX_STA;
    for(i = 0; i < n; ++i)                              /* new ones */
    {
        for(j = 0; j < _list.num; ++j)
            if(memcmp(_list.sta[j].mac, &macs[6 * i], 6) == 0)
                break;
        if(j == _list.num)
        {
            nw_eventApStaConnected_t e;
            memset(&e, 0, sizeof(e));
            memcpy(e.mac, &macs[6 * i], 6);
            ++ _joins;
            NW_LOGI(TAG, "station %02x:%02x:%02x:%02x:%02x:%02x joined", e.mac[0], e.mac[1], e.mac[2], e.mac[3], e.mac[4], e.mac[5]);
            nwc_postEvent(NW_EVENT_AP_STACONNECTED, &e, sizeof(e));
        }
    }
    for(j = 0; j < _list.num; ++j)                      /* gone ones */
    {
        for(i = 0; i < n; ++i)
            if(memcmp(_list.sta[j].mac, &macs[6 * i], 6) == 0)
                break;
        if(i == n)
        {
            nw_eventApStaDisconnected_t e;
            memset(&e, 0, sizeof(e));
            memcpy(e.mac, _list.sta[j].mac, 6);
            ++ _leaves;
            NW_LOGI(TAG, "station %02x:%02x:%02x:%02x:%02x:%02x left", e.mac[0], e.mac[1], e.mac[2], e.mac[3], e.mac[4], e.mac[5]);
            nwc_postEvent(NW_EVENT_AP_STADISCONNECTED, &e, sizeof(e));
        }
    }
    memset(&_list, 0, sizeof(_list));
    for(i = 0; i < n; ++i)
        memcpy(_list.sta[i].mac, &macs[6 * i], 6);
    _list.num = n;
    _stations = (uint8_t)n;
    nw_osi_timerStart(&_staTimer, STA_POLL_MS);
}

/* From the driver (poll task): the AP interface's link. */
void nwc_apLinkChanged(bool up)
{
    (void)up;                                           /* nw_apStart and nw_apStop own the state */
}

nw_err_t nw_apStart(const nw_apConfig_t *pCfg)
{
    const char *ssid = pCfg != NULL  &&  pCfg->ssid != NULL ? pCfg->ssid : NW_CFG_SOFTAP_SSID;
    const char *pw = pCfg != NULL  &&  pCfg->password != NULL ? pCfg->password : NW_CFG_SOFTAP_PSK;
    const size_t ssidLen = strlen(ssid), pwLen = strlen(pw);
    static bool timerReady;

    if(_up)
        return NW_ERR_INVALID_STATE;
    if(ssidLen == 0  ||  ssidLen > 32  ||  (pwLen != 0  &&  (pwLen < 8  ||  pwLen > 63)))
        return NW_ERR_INVALID_ARG;
    if(pCfg != NULL  &&  pCfg->hidden)
        NW_LOGW(TAG, "a hidden SSID is not supported by the driver: announced");
    if(!timerReady)
    {
        nw_osi_timerInit(&_staTimer, staPoll, NULL);
        timerReady = true;
    }
    /* One mode at a time: the station leaves (its policy stops reconnecting). */
    (void)nw_disconnect();
    memcpy(_ssid, ssid, ssidLen);
    _ssid[ssidLen] = '\0';
    _channel = pCfg != NULL  &&  pCfg->channel != 0 ? pCfg->channel : NW_CFG_SOFTAP_CHANNEL;
    _open = pwLen == 0;
    nwc_lock();
    cyw43_wifi_ap_set_channel(&cyw43_state, _channel);
    cyw43_wifi_ap_set_ssid(&cyw43_state, ssidLen, (const uint8_t *)ssid);
    if(pwLen != 0)
        cyw43_wifi_ap_set_password(&cyw43_state, pwLen, (const uint8_t *)pw);
    cyw43_wifi_ap_set_auth(&cyw43_state, pwLen != 0 ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN);
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_AP, true, NW_CFG_COUNTRY);
    if((cyw43_state.itf_state & (1u << CYW43_ITF_AP)) == 0)
    {
        nwc_unlock();
        NW_LOGE(TAG, "the AP interface did not come up");
        return NW_FAIL;
    }
    (void)cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_AP, _mac);
    nwc_unlock();
    memset(&_list, 0, sizeof(_list));
    _stations = 0;
    _up = true;
#if NW_CFG_NORNNET
    nwc_netdevRegister(CYW43_ITF_AP, NW_CFG_SOFTAP_DEV_NAME, _mac);
    nwc_netdevLink(CYW43_ITF_AP, true);
#endif
    nw_osi_timerStart(&_staTimer, STA_POLL_MS);
    nwc_postEvent(NW_EVENT_AP_START, NULL, 0);
    NW_LOGI(TAG, "soft AP '%s' up on channel %u (%s), %02x:%02x:%02x:%02x:%02x:%02x", _ssid, _channel, _open ? "open" : "WPA2",
            _mac[0], _mac[1], _mac[2], _mac[3], _mac[4], _mac[5]);
    return NW_OK;
}

nw_err_t nw_apStop(void)
{
    if(!_up)
        return NW_ERR_INVALID_STATE;
    nw_osi_timerStop(&_staTimer);
    nwc_lock();
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_AP, false, NW_CFG_COUNTRY);
    nwc_unlock();
    _up = false;
    _stations = 0;
    memset(&_list, 0, sizeof(_list));
#if NW_CFG_NORNNET
    nwc_netdevLink(CYW43_ITF_AP, false);
#endif
    nwc_postEvent(NW_EVENT_AP_STOP, NULL, 0);
    NW_LOGI(TAG, "soft AP stopped, station mode");
    return NW_OK;
}

bool nw_apIsUp(void)
{
    return _up;
}

uint8_t nw_apStations(void)
{
    return _stations;
}

const uint8_t *nw_apMac(void)
{
    return _mac;
}

const char *nw_apSsid(void)
{
    return _ssid;
}

uint8_t nw_apChannel(void)
{
    return _channel;
}

bool nw_apIsOpen(void)
{
    return _open;
}

nw_err_t nw_apStationList(nw_staList_t *pList)
{
    if(!_up)
        return NW_ERR_INVALID_STATE;
    *pList = _list;
    return NW_OK;
}

void nw_apGetStats(nw_apStats_t *pStats)
{
    memset(pStats, 0, sizeof(*pStats));
    pStats->stations = _stations;
    pStats->joins = _joins;
    pStats->leaves = _leaves;
#if NW_CFG_NORNNET
    nwc_netdevGetStats(CYW43_ITF_AP, &pStats->rxFrames, &pStats->rxDropped, &pStats->txFrames, &pStats->txErrors);
#endif
}

#if NW_CFG_NORNNET
struct nn_netdev *nw_apNetdev(void)
{
    return nwc_netdevOf(CYW43_ITF_AP);
}

nw_err_t nw_apStartNet(const nw_apConfig_t *pCfg, nn_ip4_t addr, nn_ip4_t mask)
{
    const nw_err_t err = nw_apStart(pCfg);
    if(err != NW_OK)
        return err;
    if(!_ifaceAdded)
    {
        if(nn_ifaceAdd(nw_apNetdev(), &_iface, addr, mask, nn_ipAny()) != NN_OK)
            return NW_FAIL;
        _ifaceAdded = true;
    }
    return NW_OK;
}

const nn_iface_t *nw_apIface(void)
{
    return _ifaceAdded ? &_iface : NULL;
}
#endif

#else
typedef int nw_cyw43_ap_unused_t;   /* without NW_CFG_SOFTAP the file is empty; ISO C wants a declaration */
#endif  /* NW_CFG_SOFTAP */
