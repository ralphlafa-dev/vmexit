/*
 * uart.c - 16550 UART emulation
 *
 * Offset  Read                  Write
 *   0     RBR (DLL if DLAB)     THR (DLL if DLAB)
 *   1     IER (DLM if DLAB)     IER (DLM if DLAB)
 *   2     IIR                   FCR
 *   3     LCR                   LCR
 *   4     MCR                   MCR
 *   5     LSR                   -
 *   6     MSR                   -
 *   7     SCR                   SCR
 */
#include <string.h>

#include "console.h"
#include "uart.h"

enum { REG_DATA, REG_IER, REG_IIR_FCR, REG_LCR, REG_MCR, REG_LSR, REG_MSR, REG_SCR };

#define IER_RX           0x01   /* received data available */
#define IER_THRE         0x02   /* transmit holding register empty */
#define IER_LINE         0x04   /* line status (errors) */
#define IER_MODEM        0x08   /* modem status changed */

#define IIR_MODEM        0x00
#define IIR_NO_INT       0x01   /* no interrupt pending (active low) */
#define IIR_THRE         0x02
#define IIR_RX           0x04
#define IIR_LINE         0x06
#define IIR_FIFO_ENABLED 0xc0

#define FCR_ENABLE       0x01
#define FCR_CLEAR_RX     0x02

#define LCR_DLAB         0x80   /* offsets 0 and 1 access the divisor */

#define MCR_DTR          0x01
#define MCR_RTS          0x02
#define MCR_OUT1         0x04
#define MCR_OUT2         0x08
#define MCR_LOOP         0x10   /* connect the transmitter to the receiver */

#define LSR_DR           0x01   /* received data ready */
#define LSR_OE           0x02   /* overrun error */
#define LSR_THRE         0x20   /* transmit holding register empty */
#define LSR_TEMT         0x40   /* transmitter completely idle */

#define MSR_DDCD         0x08   /* DCD changed since the last read */
#define MSR_CTS          0x10
#define MSR_DSR          0x20
#define MSR_RI           0x40
#define MSR_DCD          0x80   /* carrier detect: the other side is connected */

void uart_init(struct uart *u, uart_irq_fn set_irq, void *irq_opaque)
{
    memset(u, 0, sizeof(*u));
    pthread_mutex_init(&u->lock, NULL);
    pthread_cond_init(&u->rx_changed, NULL);
    u->set_irq    = set_irq;
    u->irq_opaque = irq_opaque;
}

/* Highest priority interrupt that is both enabled and pending */
static uint8_t pending_interrupt(const struct uart *u)
{
    if ((u->ier & IER_LINE) && u->overrun)
        return IIR_LINE;
    if ((u->ier & IER_RX) && u->rx_count > 0)
        return IIR_RX;
    if ((u->ier & IER_THRE) && u->thre_pending)
        return IIR_THRE;
    if ((u->ier & IER_MODEM) && u->dcd_changed)
        return IIR_MODEM;
    return IIR_NO_INT;
}

/* Drive the IRQ line from the current state. Call after every state change. */
static void update_irq(struct uart *u)
{
    /* On a PC, OUT2 gates the UART's IRQ line. Loopback disconnects OUT2. */
    int connected = (u->mcr & MCR_OUT2) && !(u->mcr & MCR_LOOP);
    int level = connected && pending_interrupt(u) != IIR_NO_INT;

    if (level != u->irq_level) {
        u->irq_level = level;
        u->set_irq(u->irq_opaque, level);
    }
}

static unsigned rx_capacity(const struct uart *u)
{
    return u->fifo_enabled ? UART_FIFO_SIZE : 1;
}

static void rx_push(struct uart *u, uint8_t byte)
{
    if (u->rx_count >= rx_capacity(u)) {
        u->overrun = 1;
        return;
    }
    u->rx[(u->rx_head + u->rx_count) % UART_FIFO_SIZE] = byte;
    u->rx_count++;
}

static uint8_t rx_pop(struct uart *u)
{
    if (u->rx_count == 0)
        return 0;
    uint8_t byte = u->rx[u->rx_head];
    u->rx_head = (u->rx_head + 1) % UART_FIFO_SIZE;
    u->rx_count--;
    return byte;
}

static uint8_t read_iir(struct uart *u)
{
    uint8_t id = pending_interrupt(u);
    if (id == IIR_THRE)
        u->thre_pending = 0;    /* acknowledged by reading IIR */
    return id | (u->fifo_enabled ? IIR_FIFO_ENABLED : 0);
}

static uint8_t read_lsr(struct uart *u)
{
    /* Output completes instantly, so the transmitter is always ready */
    uint8_t lsr = LSR_THRE | LSR_TEMT;
    if (u->rx_count > 0)
        lsr |= LSR_DR;
    if (u->overrun)
        lsr |= LSR_OE;
    u->overrun = 0;     /* cleared by reading LSR */
    return lsr;
}

static uint8_t read_msr(struct uart *u)
{
    if (u->mcr & MCR_LOOP) {
        /* Loopback wires the modem outputs to the modem inputs */
        uint8_t msr = 0;
        if (u->mcr & MCR_RTS)  msr |= MSR_CTS;
        if (u->mcr & MCR_DTR)  msr |= MSR_DSR;
        if (u->mcr & MCR_OUT1) msr |= MSR_RI;
        if (u->mcr & MCR_OUT2) msr |= MSR_DCD;
        return msr;
    }

    uint8_t msr = MSR_CTS | MSR_DSR;
    if (!u->hangup)
        msr |= MSR_DCD;
    if (u->dcd_changed)
        msr |= MSR_DDCD;
    u->dcd_changed = 0; /* cleared by reading MSR */
    return msr;
}

static uint8_t read_reg(struct uart *u, unsigned reg)
{
    int dlab = u->lcr & LCR_DLAB;

    switch (reg) {
    case REG_DATA:    return dlab ? u->dll : rx_pop(u);
    case REG_IER:     return dlab ? u->dlm : u->ier;
    case REG_IIR_FCR: return read_iir(u);
    case REG_LCR:     return u->lcr;
    case REG_MCR:     return u->mcr;
    case REG_LSR:     return read_lsr(u);
    case REG_MSR:     return read_msr(u);
    case REG_SCR:     return u->scr;
    default:          return 0xff;
    }
}

static void transmit(struct uart *u, uint8_t val)
{
    /* Writing THR clears the interrupt, and finishing the byte raises it
     * again. Drop the line in between: the PIC only reacts to rising edges. */
    u->thre_pending = 0;
    update_irq(u);

    if (u->mcr & MCR_LOOP)
        rx_push(u, val);
    else
        console_write(&val, 1);
    u->thre_pending = 1;
}

static void write_ier(struct uart *u, uint8_t val)
{
    /* The transmitter is idle, so enabling its interrupt fires it at once */
    if ((val & IER_THRE) && !(u->ier & IER_THRE))
        u->thre_pending = 1;
    u->ier = val & 0x0f;
}

static void write_fcr(struct uart *u, uint8_t val)
{
    int enable = val & FCR_ENABLE;

    /* Toggling the enable bit also clears the FIFO */
    if (enable != u->fifo_enabled || (val & FCR_CLEAR_RX))
        u->rx_head = u->rx_count = 0;
    u->fifo_enabled = enable;
}

static void write_reg(struct uart *u, unsigned reg, uint8_t val)
{
    int dlab = u->lcr & LCR_DLAB;

    switch (reg) {
    case REG_DATA:
        if (dlab)
            u->dll = val;
        else
            transmit(u, val);
        break;
    case REG_IER:
        if (dlab)
            u->dlm = val;
        else
            write_ier(u, val);
        break;
    case REG_IIR_FCR: write_fcr(u, val);    break;
    case REG_LCR:     u->lcr = val;         break;
    case REG_MCR:     u->mcr = val & 0x1f;  break;
    case REG_SCR:     u->scr = val;         break;
    default:          break;    /* LSR and MSR are read-only */
    }
}

uint8_t uart_read(struct uart *u, unsigned reg)
{
    pthread_mutex_lock(&u->lock);
    uint8_t val = read_reg(u, reg);
    update_irq(u);
    pthread_cond_signal(&u->rx_changed);
    pthread_mutex_unlock(&u->lock);
    return val;
}

void uart_write(struct uart *u, unsigned reg, uint8_t val)
{
    pthread_mutex_lock(&u->lock);
    write_reg(u, reg, val);
    update_irq(u);
    pthread_cond_signal(&u->rx_changed);
    pthread_mutex_unlock(&u->lock);
}

/* Hardware flow control: hold input back until the guest driver raises RTS.
 * Otherwise early input would be lost while the guest is still booting. */
static int can_receive(const struct uart *u)
{
    return (u->mcr & MCR_RTS) && !(u->mcr & MCR_LOOP) && u->rx_count < rx_capacity(u);
}

void uart_receive(struct uart *u, uint8_t byte)
{
    pthread_mutex_lock(&u->lock);
    while (!can_receive(u))
        pthread_cond_wait(&u->rx_changed, &u->lock);
    rx_push(u, byte);
    update_irq(u);
    pthread_mutex_unlock(&u->lock);
}

void uart_hangup(struct uart *u)
{
    pthread_mutex_lock(&u->lock);
    /* Let the guest drain the FIFO first, so it never sees DCD drop early */
    while (u->rx_count > 0 || (u->mcr & MCR_LOOP))
        pthread_cond_wait(&u->rx_changed, &u->lock);
    u->hangup = 1;
    u->dcd_changed = 1;
    update_irq(u);
    pthread_mutex_unlock(&u->lock);
}
