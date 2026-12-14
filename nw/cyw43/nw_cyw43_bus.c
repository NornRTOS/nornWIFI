/**
 * @file nw_cyw43_bus.c
 * The gSPI bus to the CYW43439 of the Pico 2 W, as the vendored driver wants it: the
 * register and byte transfers of cyw43_internal.h over one transfer primitive, the pins
 * and the chip's reset. The same contract as pico-sdk's cyw43_bus_pio_spi.c (which this
 * file follows in its structure and framing): a transfer clocks \a tx_length bytes out
 * on the single data line and, when a receive is asked for, turns the line around and
 * clocks \a rx_length - tx_length bytes in behind them; the bytes go out most
 * significant bit first in memory order, the chip samples them on the rising edge and
 * drives its own on the rising edge, which the host samples after the falling one.
 *
 * The transfer runs on PIO0's state machine 0 with a six instruction program hand
 * assembled below (pico-sdk's spi_gap01_sample0 is the model), the CPU feeding and
 * draining the FIFOs; NW_CYW43_BUS_BITBANG=1 builds the SIO bit-banged version it was
 * brought up with instead (pico2w_plan.md step 7). The host interrupt shares the data
 * line and is held off around each transfer (nwc_irqSuspend).
 */

#include "cyw43.h"
#include "cyw43_internal.h"
#include "cyw43_spi.h"
#include "port_regs.h"

/* The SIO's set, clear and read of one pin, single cycle each. */
#define PIN_HIGH(n)     (SIO_GPIO_OUT_SET = 1ul << (n))
#define PIN_LOW(n)      (SIO_GPIO_OUT_CLR = 1ul << (n))
#define PIN_READ(n)     ((SIO_GPIO_IN >> (n)) & 1ul)
#define PIN_OUT(n)      (SIO_GPIO_OE_SET = 1ul << (n))
#define PIN_IN(n)       (SIO_GPIO_OE_CLR = 1ul << (n))

#define PADS_DRIVE_12MA (3ul << 4)
#define PADS_SLEWFAST   (1ul << 0)

#ifndef NW_CYW43_BUS_BITBANG
# define NW_CYW43_BUS_BITBANG   0
#endif
#ifndef NW_CYW43_PIO_CLKDIV
# define NW_CYW43_PIO_CLKDIV    3u          /* the state machine at clk_sys / 3, two cycles a bit: 25 MHz at 150 MHz */
#endif

/* PIO0 (RP2350 datasheet 11.7), state machine 0, the whole instruction memory ours. */
#define PIO_BASE        SOC_PIO0_BASE
#define PIO_CTRL        PORT_REG(PIO_BASE + 0x000)
#define PIO_FSTAT       PORT_REG(PIO_BASE + 0x004)
#define PIO_FDEBUG      PORT_REG(PIO_BASE + 0x008)
#define PIO_TXF0        PORT_REG(PIO_BASE + 0x010)
#define PIO_RXF0        PORT_REG(PIO_BASE + 0x020)
#define PIO_SYNC_BYPASS PORT_REG(PIO_BASE + 0x038)
#define PIO_INSTR_MEM(i) PORT_REG(PIO_BASE + 0x048 + 4u * (i))
#define PIO_SM0_CLKDIV  PORT_REG(PIO_BASE + 0x0c8)
#define PIO_SM0_EXECCTRL PORT_REG(PIO_BASE + 0x0cc)
#define PIO_SM0_SHIFTCTRL PORT_REG(PIO_BASE + 0x0d0)
#define PIO_SM0_INSTR   PORT_REG(PIO_BASE + 0x0d8)
#define PIO_SM0_PINCTRL PORT_REG(PIO_BASE + 0x0dc)
#define FSTAT_TXFULL0   (1ul << 16)
#define FSTAT_RXEMPTY0  (1ul << 8)
#define FDEBUG_TXSTALL0 (1ul << 24)
#define CTRL_SM0_ENABLE (1ul << 0)
#define CTRL_SM0_RESTART (1ul << 4)
#define CTRL_CLKDIV0_RESTART (1ul << 8)
#define SHIFTCTRL_FJOIN_RX (1ul << 31)
#define SHIFTCTRL_AUTOPULL (1ul << 17)
#define SHIFTCTRL_AUTOPUSH (1ul << 16)
#define RESETS_RESET    PORT_REG(0x40020000u)
#define RESETS_DONE     PORT_REG(0x40020008u)
#define RESET_PIO0      (1ul << 11)
#define IO_FUNCSEL_PIO0 6ul

/* The program, one bit of side-set (the clock) in bit 12, no delays:
     0  out pins, 1      side 0      ; a bit onto the line, clock low
     1  jmp x--, 0       side 1      ; clock high: the chip samples; x bits more
     2  set pindirs, 0   side 0      ; turn the line around
     3  nop              side 1
     4  in pins, 1       side 0      ; the chip drove on the rising edge, read after the falling
     5  jmp y--, 4       side 1
   A transmit-only transfer wraps after instruction 1, a transfer with a receive after 5. */
static const uint16_t _program[6] = { 0x6001, 0x1040, 0xE080, 0xB042, 0x4001, 0x1084 };
#define INS_SET_PINDIRS_OUT 0xE081u
#define INS_SET_PINDIRS_IN  0xE080u
#define INS_SET_PINS_1      0xE001u
#define INS_MOV_PINS_NULL   0xA003u
#define INS_OUT_X_32        0x6020u
#define INS_OUT_Y_32        0x6040u
#define INS_JMP_0           0x0000u
#define EXECCTRL_WRAP(top)  (((uint32_t)(top) << 12) | (0ul << 7))

static uint32_t _transfers, _bytesOut, _bytesIn;

static inline uint32_t make_cmd(bool write, bool inc, uint32_t fn, uint32_t addr, uint32_t sz)
{
    return (uint32_t)write << 31 | (uint32_t)inc << 30 | fn << 28 | (addr & 0x1ffffu) << 11 | sz;
}

static inline uint32_t swap16x2(uint32_t a)
{
    __asm__ ("rev16 %0, %0" : "+r"(a));
    return a;
}

/* ---- the transfer -------------------------------------------------------------------- */

#if NW_CYW43_BUS_BITBANG

static void sendBytes(const uint8_t *p, size_t n)
{
    while(n-- > 0)
    {
        uint32_t b = *p++;
        unsigned i;
        for(i = 0; i < 8; ++i)
        {
            PIN_LOW(NWC_PIN_CLK);
            if(b & 0x80u)
                PIN_HIGH(NWC_PIN_DATA);
            else
                PIN_LOW(NWC_PIN_DATA);
            b <<= 1;
            PIN_HIGH(NWC_PIN_CLK);
        }
    }
    PIN_LOW(NWC_PIN_CLK);
}

static void receiveBytes(uint8_t *p, size_t n)
{
    while(n-- > 0)
    {
        uint32_t b = 0;
        unsigned i;
        for(i = 0; i < 8; ++i)
        {
            PIN_HIGH(NWC_PIN_CLK);
            PIN_LOW(NWC_PIN_CLK);
            b = (b << 1) | PIN_READ(NWC_PIN_DATA);
        }
        *p++ = (uint8_t)b;
    }
}

int cyw43_spi_transfer(cyw43_int_t *self, const uint8_t *tx, size_t tx_length, uint8_t *rx, size_t rx_length)
{
    (void)self;
    if(tx == NULL  &&  rx == NULL)
        return -CYW43_EINVAL;
    if(tx == NULL)
        tx = rx;                                    /* the command at the head of the receive buffer */
    nwc_irqSuspend();
    PIN_OUT(NWC_PIN_DATA);
    PIN_LOW(NWC_PIN_CS);
    sendBytes(tx, tx_length);
    _bytesOut += tx_length;
    if(rx != NULL  &&  rx_length > tx_length)
    {
        PIN_IN(NWC_PIN_DATA);                       /* turn the line around */
        receiveBytes(rx + tx_length, rx_length - tx_length);
        _bytesIn += rx_length - tx_length;
        memset(rx, 0, tx_length);                   /* nothing came back during the command */
    }
    PIN_LOW(NWC_PIN_DATA);
    PIN_IN(NWC_PIN_DATA);                           /* the line is the interrupt between transfers */
    PIN_HIGH(NWC_PIN_CS);
    ++ _transfers;
    nwc_irqResume();                                /* a moment after CS, as pico-sdk waits too */
    return 0;
}

static void busPinsInit(void)
{
    IO_BANK0_GPIO_CTRL(NWC_PIN_CLK) = IO_FUNCSEL_SIO;
    PIN_LOW(NWC_PIN_CLK);
    PIN_OUT(NWC_PIN_CLK);
    IO_BANK0_GPIO_CTRL(NWC_PIN_DATA) = IO_FUNCSEL_SIO;
}

#else  /* the PIO */

static inline void smExec(uint16_t ins)
{
    PIO_SM0_INSTR = ins;                            /* runs at once, enabled or not */
}

static void busPinsInit(void)
{
    unsigned i;
    /* PIO0 out of reset, the program in its memory, the state machine configured once:
       clock divider, both shift registers autoloading 32 bits most significant first,
       the data pin as out, set and in pin, the clock as the side-set pin. */
    SOC_CLR(0x40020000u) = RESET_PIO0;
    while((RESETS_DONE & RESET_PIO0) == 0)
        ;
    for(i = 0; i < 6; ++i)
        PIO_INSTR_MEM(i) = _program[i];
    PIO_SM0_CLKDIV = (uint32_t)NW_CYW43_PIO_CLKDIV << 16;
    PIO_SM0_SHIFTCTRL = SHIFTCTRL_AUTOPULL | SHIFTCTRL_AUTOPUSH;    /* thresholds 0: 32 bits, shift left */
    PIO_SM0_PINCTRL = (1ul << 29) | (1ul << 26) | (1ul << 20)        /* one side-set, set and out pin */
                    | ((uint32_t)NWC_PIN_DATA << 15) | ((uint32_t)NWC_PIN_CLK << 10)
                    | ((uint32_t)NWC_PIN_DATA << 5) | (uint32_t)NWC_PIN_DATA;
    PIO_SM0_EXECCTRL = EXECCTRL_WRAP(5);
    PIO_SYNC_BYPASS |= 1ul << NWC_PIN_DATA;         /* the input without the two cycle synchroniser, as pico-sdk */
    /* The clock pin an output of the state machine (set pindirs through a set base on it). */
    PIO_SM0_PINCTRL = (PIO_SM0_PINCTRL & ~(0x1ful << 5)) | ((uint32_t)NWC_PIN_CLK << 5);
    smExec(INS_SET_PINDIRS_OUT);
    PIO_SM0_PINCTRL = (PIO_SM0_PINCTRL & ~(0x1ful << 5)) | ((uint32_t)NWC_PIN_DATA << 5);
    smExec(INS_SET_PINDIRS_IN);                     /* the data pin an input until a transfer */
    smExec(INS_SET_PINS_1);
    IO_BANK0_GPIO_CTRL(NWC_PIN_CLK) = IO_FUNCSEL_PIO0;
    IO_BANK0_GPIO_CTRL(NWC_PIN_DATA) = IO_FUNCSEL_PIO0;
}

int cyw43_spi_transfer(cyw43_int_t *self, const uint8_t *tx, size_t tx_length, uint8_t *rx, size_t rx_length)
{
    const uint32_t *pTx;
    uint32_t *pRx;
    size_t txWords, rxWords, txDone = 0, rxDone = 0;
    (void)self;
    if(tx == NULL  &&  rx == NULL)
        return -CYW43_EINVAL;
    if(tx == NULL)
        tx = rx;                                    /* the command at the head of the receive buffer */
    if((tx_length & 3u) != 0  ||  (rx_length & 3u) != 0  ||  ((uintptr_t)tx & 3u) != 0  ||  ((uintptr_t)rx & 3u) != 0)
        return -CYW43_EINVAL;
    pTx = (const uint32_t *)(const void *)tx;
    pRx = (uint32_t *)(void *)rx;
    txWords = tx_length / 4u;
    rxWords = rx != NULL  &&  rx_length > tx_length ? (rx_length - tx_length) / 4u : 0;

    nwc_irqSuspend();
    /* The pins to the state machine: the driver's pin configuration calls (the data line
       as the interrupt input, cyw43_init and cyw43_spi_reset) put them back on the SIO. */
    IO_BANK0_GPIO_CTRL(NWC_PIN_DATA) = IO_FUNCSEL_PIO0;
    IO_BANK0_GPIO_CTRL(NWC_PIN_CLK) = IO_FUNCSEL_PIO0;
    PIN_LOW(NWC_PIN_CS);
    PIO_CTRL &= ~CTRL_SM0_ENABLE;
    PIO_SM0_EXECCTRL = EXECCTRL_WRAP(rxWords != 0 ? 5 : 1);
    PIO_SM0_SHIFTCTRL ^= SHIFTCTRL_FJOIN_RX;        /* toggled twice: both FIFOs emptied */
    PIO_SM0_SHIFTCTRL ^= SHIFTCTRL_FJOIN_RX;
    smExec(INS_SET_PINDIRS_OUT);
    PIO_CTRL = CTRL_SM0_RESTART | CTRL_CLKDIV0_RESTART;
    PIO_TXF0 = (uint32_t)tx_length * 8u - 1u;      /* x: the bits out */
    smExec(INS_OUT_X_32);
    PIO_TXF0 = rxWords != 0 ? (uint32_t)rxWords * 32u - 1u : 0u;   /* y: the bits in */
    smExec(INS_OUT_Y_32);
    smExec(INS_JMP_0);
    PIO_CTRL = CTRL_SM0_ENABLE;
    /* The words go out most significant byte first: memory order on the wire. */
    while(txDone < txWords  ||  rxDone < rxWords)
    {
        const uint32_t fstat = PIO_FSTAT;
        if(txDone < txWords  &&  (fstat & FSTAT_TXFULL0) == 0)
            PIO_TXF0 = __builtin_bswap32(pTx[txDone++]);
        if(rxDone < rxWords  &&  (fstat & FSTAT_RXEMPTY0) == 0)
            pRx[txWords + rxDone++] = __builtin_bswap32(PIO_RXF0);
    }
    if(rxWords == 0)
    {
        /* Transmit only: the FIFO drained is not the last bit shifted; the stall is. */
        PIO_FDEBUG = FDEBUG_TXSTALL0;
        while((PIO_FDEBUG & FDEBUG_TXSTALL0) == 0)
            ;
    }
    PIO_CTRL &= ~CTRL_SM0_ENABLE;
    smExec(INS_MOV_PINS_NULL);                      /* the line low ... */
    smExec(INS_SET_PINDIRS_IN);                     /* ... and an input: the interrupt between transfers */
    if(rxWords != 0)
        memset(rx, 0, tx_length);                   /* nothing came back during the command */
    PIN_HIGH(NWC_PIN_CS);
    ++ _transfers;
    _bytesOut += tx_length;
    _bytesIn += rxWords * 4u;
    nwc_irqResume();                                /* a moment after CS, as pico-sdk waits too */
    return 0;
}

#endif  /* NW_CYW43_BUS_BITBANG */

/* ---- the pins ------------------------------------------------------------------------ */

int cyw43_spi_init(cyw43_int_t *self)
{
    /* The clock pad strong and fast, the data pad with a pull-down and hysteresis, as
       pico-sdk sets them. */
    PADS_BANK0_GPIO(NWC_PIN_CLK) = PADS_IE | PADS_DRIVE_12MA | PADS_SLEWFAST | PADS_PDE | PADS_SCHMITT;
    PADS_BANK0_GPIO(NWC_PIN_DATA) = PADS_IE | PADS_DRIVE_4MA | PADS_PDE | PADS_SCHMITT;
    busPinsInit();
    self->bus_data = &_transfers;                   /* nothing of ours to keep per instance */
    return 0;
}

void cyw43_spi_deinit(cyw43_int_t *self)
{
    self->bus_data = NULL;
}

void cyw43_spi_gpio_setup(void)
{
    nwc_pinConfig(NWC_PIN_REG_ON, true, true, false);
    nwc_pinWrite(NWC_PIN_REG_ON, false);
    nwc_pinConfig(NWC_PIN_DATA, true, false, false);
    nwc_pinWrite(NWC_PIN_DATA, false);
    nwc_pinConfig(NWC_PIN_CS, true, false, false);
    nwc_pinWrite(NWC_PIN_CS, true);
}

void cyw43_spi_reset(void)
{
    nwc_pinWrite(NWC_PIN_REG_ON, false);
    cyw43_delay_ms(20);
    nwc_pinWrite(NWC_PIN_REG_ON, true);
    cyw43_delay_ms(250);
    nwc_pinConfig(NWC_PIN_DATA, false, false, true);    /* the interrupt line until the first transfer */
}

void cyw43_spi_set_polarity(cyw43_int_t *self, int pol)
{
    (void)self; (void)pol;                          /* the bit-banged clock idles low either way */
}

/* ---- registers and bytes, the framing of pico-sdk's bus ------------------------------ */

uint32_t read_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg)
{
    /* Before the bus is switched to 32 bit little endian words, the chip takes and
       gives its words with the 16 bit halves swapped. */
    uint32_t buf[2] = { 0, 0 };
    int ret;
    buf[0] = swap16x2(make_cmd(false, true, fn, reg, 4));
    ret = cyw43_spi_transfer(self, NULL, 4, (uint8_t *)buf, 8);
    if(ret != 0)
        return (uint32_t)ret;
    return swap16x2(buf[1]);
}

int write_reg_u32_swap(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val)
{
    uint32_t buf[2];
    buf[0] = swap16x2(make_cmd(true, true, fn, reg, 4));
    buf[1] = swap16x2(val);
    return cyw43_spi_transfer(self, (const uint8_t *)buf, 8, NULL, 0);
}

static uint32_t readReg(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t size)
{
    /* A backplane read needs the response delay the chip was given (SPI_RESP_DELAY_F1,
       CYW43_BACKPLANE_READ_PAD_LEN_BYTES) between the command and the data. */
    uint32_t buf32[(CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4) + 2];
    const uint32_t padding = fn == BACKPLANE_FUNCTION ? CYW43_BACKPLANE_READ_PAD_LEN_BYTES : 0;
    int ret;
    buf32[0] = make_cmd(false, true, fn, reg, size);
    ret = cyw43_spi_transfer(self, NULL, 4, (uint8_t *)buf32, 8 + padding);
    if(ret != 0)
        return (uint32_t)ret;
    return buf32[1 + padding / 4];
}

uint32_t cyw43_read_reg_u32(cyw43_int_t *self, uint32_t fn, uint32_t reg) { return readReg(self, fn, reg, 4); }
int cyw43_read_reg_u16(cyw43_int_t *self, uint32_t fn, uint32_t reg) { return (int)readReg(self, fn, reg, 2); }
int cyw43_read_reg_u8(cyw43_int_t *self, uint32_t fn, uint32_t reg) { return (int)readReg(self, fn, reg, 1); }

static int writeReg(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val, uint32_t size)
{
    uint32_t buf[2];
    buf[0] = make_cmd(true, true, fn, reg, size);
    buf[1] = val;
    return cyw43_spi_transfer(self, (const uint8_t *)buf, 8, NULL, 0);
}

int cyw43_write_reg_u32(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val) { return writeReg(self, fn, reg, val, 4); }
int cyw43_write_reg_u16(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint16_t val) { return writeReg(self, fn, reg, val, 2); }
int cyw43_write_reg_u8(cyw43_int_t *self, uint32_t fn, uint32_t reg, uint32_t val) { return writeReg(self, fn, reg, val, 1); }

int cyw43_read_bytes(cyw43_int_t *self, uint32_t fn, uint32_t addr, size_t len, uint8_t *buf)
{
    /* The command goes in the header words in front of spid_buf, so that the data lands
       in spid_buf itself: a backplane read with the pad before it, any other right after
       the command. */
    const uint32_t padding = fn == BACKPLANE_FUNCTION ? CYW43_BACKPLANE_READ_PAD_LEN_BYTES : 0;
    const size_t aligned = (len + 3u) & ~3u;
    uint32_t * const hdr = &self->spi_header[padding > 0 ? 0 : CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4];
    int ret;
    if(fn == BACKPLANE_FUNCTION  &&  len > CYW43_BUS_MAX_BLOCK_SIZE)
        return -CYW43_EINVAL;
    *hdr = make_cmd(false, true, fn, addr, len);
    ret = cyw43_spi_transfer(self, NULL, 4, (uint8_t *)hdr, aligned + 4 + padding);
    if(ret != 0)
    {
        CYW43_PRINTF("cyw43_read_bytes error %d\n", ret);
        return ret;
    }
    if(buf != self->spid_buf)
        memcpy(buf, self->spid_buf, len);
    return 0;
}

int cyw43_write_bytes(cyw43_int_t *self, uint32_t fn, uint32_t addr, size_t len, const uint8_t *src)
{
    const size_t aligned = (len + 3u) & ~3u;
    uint32_t * const hdr = &self->spi_header[CYW43_BACKPLANE_READ_PAD_LEN_BYTES / 4];
    if(fn == BACKPLANE_FUNCTION  &&  len > CYW43_BUS_MAX_BLOCK_SIZE)
        return -CYW43_EINVAL;
    if(fn == WLAN_FUNCTION)
    {
        /* The chip's F2 FIFO must have room first. */
        int attempts = 1000;
        while(attempts-- > 0)
            if(cyw43_read_reg_u32(self, BUS_FUNCTION, SPI_STATUS_REGISTER) & STATUS_F2_RX_READY)
                break;
        if(attempts <= 0)
        {
            CYW43_PRINTF("F2 not ready\n");
            return -CYW43_EIO;
        }
    }
    *hdr = make_cmd(true, true, fn, addr, len);
    if(src != self->spid_buf)
        memcpy(self->spid_buf, src, len);
    return cyw43_spi_transfer(self, (const uint8_t *)hdr, aligned + 4, NULL, 0);
}

/** Bus counters for the statistics. */
void nwc_busGetStats(uint32_t *pTransfers, uint32_t *pBytesOut, uint32_t *pBytesIn);
void nwc_busGetStats(uint32_t *pTransfers, uint32_t *pBytesOut, uint32_t *pBytesIn)
{
    *pTransfers = _transfers;
    *pBytesOut = _bytesOut;
    *pBytesIn = _bytesIn;
}
