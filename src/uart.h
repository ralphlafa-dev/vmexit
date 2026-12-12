#ifndef UART_H
#define UART_H

#include <pthread.h>
#include <stdint.h>

#define UART_NUM_REGS  8
#define UART_FIFO_SIZE 16

typedef void (*uart_irq_fn)(void *opaque, int level);

/* 16550 UART state, shared by the vCPU thread and the input thread */
struct uart {
    pthread_mutex_t lock;
    pthread_cond_t rx_changed;  /* signaled when the receiver may have room */

    uint8_t ier, lcr, mcr, scr;
    uint8_t dll, dlm;           /* baud rate divisor, stored but has no effect */
    int fifo_enabled;
    int overrun;                /* a byte was lost because the FIFO was full */
    int hangup;                 /* host input has ended */
    int dcd_changed;            /* DCD changed since the last MSR read */
    int thre_pending;           /* "transmitter empty" interrupt not yet seen */

    uint8_t rx[UART_FIFO_SIZE]; /* ring buffer */
    unsigned rx_head, rx_count;

    uart_irq_fn set_irq;
    void *irq_opaque;
    int irq_level;
};

void uart_init(struct uart *u, uart_irq_fn set_irq, void *irq_opaque);

/* Guest side, called on the vCPU thread. reg is the offset from the base port, 0-7. */
uint8_t uart_read(struct uart *u, unsigned reg);
void uart_write(struct uart *u, unsigned reg, uint8_t val);

/* Host side, called on the input thread. Both block until the guest is ready. */
void uart_receive(struct uart *u, uint8_t byte);
void uart_hangup(struct uart *u);

#endif
