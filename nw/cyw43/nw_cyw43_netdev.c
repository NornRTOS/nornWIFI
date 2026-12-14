/**
 * @file nw_cyw43_netdev.c
 * The CYW43's two interfaces as nornNET devices (NW_CFG_NORNNET): the station "wl0" and
 * the soft AP (NW_CFG_SOFTAP_DEV_NAME). The driver hands received frames to
 * cyw43_cb_process_ethernet in the poll task, where they are copied into a pool buffer
 * and queued for the net task; transmit is cyw43_send_ethernet, which copies the frame
 * into the driver's buffer at once. The driver's link callbacks (cyw43_cb_tcpip_*), which
 * lwIP would take, are here too and go to the station and AP files; without nornNET
 * they are all that is left of this file.
 */

#include <string.h>
#include "rtos.h"
#include "nw.h"
#include "nw_internal.h"
#include "nw_cyw43_port.h"
#include "cyw43.h"

#define TAG     "netdev"

#if NW_CFG_NORNNET

#include "nn_netdev.h"
#include "nn_net.h"
#include "nn_buf.h"
#include "nn_eth.h"
#include "nn_cfg.h"

static nn_netdev_t _dev[2];
static bool _registered[2];
static uint32_t _rxFrames[2], _rxDropped[2], _txFrames[2], _txErrors[2], _rxGroup;

static int itfOf(const nn_netdev_t *pDev)
{
    return pDev == &_dev[CYW43_ITF_AP] ? CYW43_ITF_AP : CYW43_ITF_STA;
}

static nn_err_t transmit(nn_netdev_t *pDev, nn_buf_t *pB)
{
    const int itf = itfOf(pDev);
    if(!(pDev->flags & NN_DEVF_LINK))
        return NN_ERR_DOWN;
    if(cyw43_send_ethernet(&cyw43_state, itf, pB->len, pB->pData, false) != 0)
    {
        ++ _txErrors[itf];
        return NN_ERR_IO;
    }
    ++ _txFrames[itf];
    nn_bufFree(pB);
    return NN_OK;
}

static const nn_netdevOps_t _ops = { NULL, NULL, transmit };

void nwc_netdevRegister(int itf, const char *name, const uint8_t mac[6])
{
    nn_netdev_t *pDev = &_dev[itf];
    if(_registered[itf])
    {
        memcpy(pDev->hwaddr, mac, NN_ETH_ALEN);
        return;
    }
    memset(pDev, 0, sizeof(*pDev));
    pDev->name = name;
    pDev->type = NN_DEV_ETHERNET;
    pDev->flags = NN_DEVF_BROADCAST;
    pDev->hwlen = NN_ETH_ALEN;
    memcpy(pDev->hwaddr, mac, NN_ETH_ALEN);
    pDev->mtu = NN_ETH_MTU;
    pDev->pOps = &_ops;
    if(nn_netdevRegister(pDev) != NN_OK)
        NW_LOGE(TAG, "nn_netdevRegister %s failed", name);
    else
        _registered[itf] = true;
}

/* From the service task: nornNET itself is not called here (its lock's ceiling is
   below), the change is posted to the net task, which drops the ARP entries on a loss
   and has DHCP confirm the lease on a return. */
void nwc_netdevLink(int itf, bool up)
{
    if(_registered[itf])
        nn_netdevLinkChanged(&_dev[itf], up);
}

struct nn_netdev *nwc_netdevOf(int itf)
{
    return _registered[itf] ? &_dev[itf] : NULL;
}

void nwc_netdevGetStats(int itf, uint32_t *pRx, uint32_t *pRxDropped, uint32_t *pTx, uint32_t *pTxErrors)
{
    *pRx = _rxFrames[itf];
    *pRxDropped = _rxDropped[itf];
    *pTx = _txFrames[itf];
    *pTxErrors = _txErrors[itf];
}

/* In the poll task, under the driver's lock. */
void cyw43_cb_process_ethernet(void *cb_data, int itf, size_t len, const uint8_t *buf)
{
    nn_buf_t *pB;
    (void)cb_data;
    if(itf != CYW43_ITF_STA  &&  itf != CYW43_ITF_AP)
        return;
    if(!_registered[itf]  ||  !(_dev[itf].flags & NN_DEVF_LINK))
    {
        ++ _rxDropped[itf];
        return;
    }
    pB = nn_bufAlloc(NN_CFG_RX_OFFSET);
    if(pB == NULL  ||  len > nn_bufTailroom(pB)  ||  len < NN_ETH_HDR_LEN)
    {
        if(pB != NULL)
            nn_bufFree(pB);
        ++ _rxDropped[itf];
        return;
    }
    memcpy(nn_bufPut(pB, (uint16_t)len), buf, len);
    ++ _rxFrames[itf];
    if(buf[0] & 1)
        ++ _rxGroup;
    nn_net_rx(&_dev[itf], pB);
}

struct nn_netdev *nw_netdev(void)
{
    return nwc_netdevOf(CYW43_ITF_STA);
}

uint32_t nw_netdev_rxGroup(void) { return _rxGroup; }

#else

void cyw43_cb_process_ethernet(void *cb_data, int itf, size_t len, const uint8_t *buf)
{
    (void)cb_data; (void)itf; (void)len; (void)buf;     /* no stack to hand them to */
}

#endif  /* NW_CFG_NORNNET */

/* The driver can send an lwIP pbuf chain (is_pbuf); nornWIFI never does, and lwIP is
   not here: the symbol the driver references, never called. */
struct pbuf;
uint16_t pbuf_copy_partial(const struct pbuf *p, void *dataptr, uint16_t len, uint16_t offset);
uint16_t pbuf_copy_partial(const struct pbuf *p, void *dataptr, uint16_t len, uint16_t offset)
{
    (void)p; (void)dataptr; (void)len; (void)offset;
    return 0;
}

/* ---- the driver's link callbacks ------------------------------------------------------- */

void cyw43_cb_tcpip_init(cyw43_t *self, int itf)
{
    (void)self; (void)itf;
}

void cyw43_cb_tcpip_deinit(cyw43_t *self, int itf)
{
    (void)self; (void)itf;
}

void cyw43_cb_tcpip_set_link_up(cyw43_t *self, int itf)
{
    (void)self;
    if(itf == CYW43_ITF_STA)
        nwc_staLinkChanged(true);
#if NW_CFG_SOFTAP
    else
        nwc_apLinkChanged(true);
#endif
}

void cyw43_cb_tcpip_set_link_down(cyw43_t *self, int itf)
{
    (void)self;
    if(itf == CYW43_ITF_STA)
        nwc_staLinkChanged(false);
#if NW_CFG_SOFTAP
    else
        nwc_apLinkChanged(false);
#endif
}

int cyw43_tcpip_link_status(cyw43_t *self, int itf)
{
    return cyw43_wifi_link_status(self, itf);
}
