/*
 * The SCU's interrupts (VBlank, SCU DMA, SMPC) are dispatched by the BIOS,
 * which saves every register except MACH and MACL before it calls the handler.
 * Those hold the result of each multiplication until it is read, an
 * instruction or more later. A handler that multiplies - and ours do, a lot -
 * would now and then change the result of a multiplication in the main program:
 * a wrong address, and a crash or a glitch, once in a blue moon.
 *
 * So each handler libyaul has installed gets a wrapper that saves the two.
 */
#include <yaul.h>

#include "irq.h"

#define GUARDED(X)                                                              \
        X(0, SCU_IC_INTERRUPT_VBLANK_IN)                                        \
        X(1, SCU_IC_INTERRUPT_VBLANK_OUT)                                       \
        X(2, SCU_IC_INTERRUPT_SYSTEM_MANAGER)                                   \
        X(3, SCU_IC_INTERRUPT_LEVEL_0_DMA_END)                                  \
        X(4, SCU_IC_INTERRUPT_LEVEL_1_DMA_END)                                  \
        X(5, SCU_IC_INTERRUPT_LEVEL_2_DMA_END)

static scu_ic_ihr_t handlers[6];

/* (To the compiler these are ordinary functions: it expects the call to change
 * MACH and MACL, so it keeps nothing of its own in them.) */
#define WRAPPER(n, vector)                                                      \
static void guard_##n(void)                                                     \
{                                                                               \
        uint32_t h, l;                                                          \
        __asm__ volatile ("sts mach, %0\n\tsts macl, %1" : "=&r" (h), "=&r" (l)); \
        handlers[n]();                                                          \
        __asm__ volatile ("lds %0, mach\n\tlds %1, macl" : : "r" (h), "r" (l)); \
}
GUARDED(WRAPPER)

void irq_guard_init(void)
{
        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        #define INSTALL(n, vector)                                              \
                handlers[n] = scu_ic_ihr_get(vector);                           \
                scu_ic_ihr_set(vector, guard_##n);
        GUARDED(INSTALL)
        cpu_intc_mask_set(mask);
}
