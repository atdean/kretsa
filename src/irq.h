/*
 * Makes interrupts safe for multiplications in the main program: see irq.c.
 */
#ifndef KRETSA_IRQ_H
#define KRETSA_IRQ_H

/* Last in user_init(), once libyaul has installed its handlers. */
void irq_guard_init(void);

#endif
