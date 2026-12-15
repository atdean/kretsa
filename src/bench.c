/*
 * Kretsa bus benchmark (build with -DKRETSA_BENCH=ON).
 *
 * Times 8 KB moves between work RAM, the cart and sound RAM by each route the
 * decks could use, and how much CPU is left over while a DMA runs: the count
 * of a tight register/cache loop and of one that writes to work RAM, as a
 * percentage of the same loop with no DMA running.
 */
#include <yaul.h>

#include <stdint.h>

#define N      8192
#define SND    0x25A40000UL                /* clear of the deck rings */
#define CART   0x22700000UL
#define TICKS_PER_MS CPU_FRT_NTSC_320_128_COUNT_1MS

static uint32_t src_wram[N / 4] __aligned(16);
static volatile uint32_t sink;

static uint32_t us(uint16_t ticks) { return (uint32_t)ticks * 1000 / TICKS_PER_MS; }

static void cpu_copy16(uint32_t dst, uint32_t src)
{
        volatile uint16_t *d = (volatile uint16_t *)dst;
        const volatile uint16_t *s = (const volatile uint16_t *)src;
        for (uint32_t i = 0; i < N / 2; i++) *d++ = *s++;
}

static void cpu_copy32(uint32_t dst, uint32_t src)
{
        volatile uint32_t *d = (volatile uint32_t *)dst;
        const volatile uint32_t *s = (const volatile uint32_t *)src;
        for (uint32_t i = 0; i < N / 4; i++) *d++ = *s++;
}

static void scu_start(uint32_t dst, uint32_t src, uint32_t add)
{
        volatile uint32_t * const r = (volatile uint32_t *)0x25FE0000UL; /* level 0 */
        r[4] = 0;
        r[0] = src; r[1] = dst; r[2] = N; r[3] = add; r[5] = 0x00010107;
        r[4] = 0x101;
}

static bool scu_busy(void) { return (*(volatile uint32_t *)0x25FE007CUL & 0x30) != 0; }

static void dmac_start(uint32_t dst, uint32_t src, cpu_dmac_stride_t stride)
{
        const cpu_dmac_cfg_t cfg = {
                .channel = 0, .src_mode = CPU_DMAC_SOURCE_INCREMENT, .src = src,
                .dst_mode = CPU_DMAC_DESTINATION_INCREMENT, .dst = dst, .len = N,
                .stride = stride, .bus_mode = CPU_DMAC_BUS_MODE_CYCLE_STEAL
        };
        cpu_dmac_channel_config_set(&cfg);
        cpu_dmac_channel_start(0);
}

static bool dmac_busy(void) { return (*(volatile uint32_t *)0xFFFFFF8CUL & 3) == 1; }
static bool never(void) { return false; }

/* Spin until done() or `limit` ticks from *ticks; returns loops per ms. */
static uint32_t spin(bool (*busy)(void), uint16_t limit, bool mem, uint16_t *ticks)
{
        const uint16_t t0 = *ticks;        /* taken before the DMA starts */
        uint32_t n = 0;
        uint16_t t;
        do {
                for (uint32_t k = 0; k < 50; k++) {
                        if (mem) sink = k; else __asm__ volatile ("nop");
                }
                n++;
                t = (uint16_t)(cpu_frt_count_get() - t0);
        } while ((busy == never) ? (t < limit) : (busy() && t < 60000));
        *ticks = t;
        return n * TICKS_PER_MS * 10 / (t ? t : 1);
}

/* Get one sector from the CD buffer ready on the data port. */
static void cd_sector_open(void)
{
        while (cd_block_cmd_sector_number_get(0) == 0) { }
        *(volatile uint16_t *)0x25890008UL = (uint16_t)~2;        /* clear DRDY */
        cd_block_cmd_sector_data_get_delete(0, 0, 1);
        while ((*(volatile uint16_t *)0x25890008UL & 2) == 0) { }
}

static void cd_dmac(uint32_t dst, uint32_t port, cpu_dmac_stride_t stride)
{
        const cpu_dmac_cfg_t cfg = {
                .channel = 0, .src_mode = CPU_DMAC_SOURCE_FIXED, .src = port,
                .dst_mode = CPU_DMAC_DESTINATION_INCREMENT, .dst = dst, .len = 2048,
                .stride = stride, .bus_mode = CPU_DMAC_BUS_MODE_CYCLE_STEAL
        };
        cpu_dmac_channel_config_set(&cfg);
        cpu_dmac_channel_start(0);
}

static void cd_scu(uint32_t dst)
{
        volatile uint32_t * const r = (volatile uint32_t *)0x25FE0000UL;
        r[4] = 0;
        r[0] = 0x25818000UL; r[1] = dst; r[2] = 2048; r[3] = 0x001; r[5] = 0x00010107;
        r[4] = 0x101;
}

void bench_run(uint32_t fad)
{
        uint16_t t, t0;
        for (uint32_t i = 0; i < N / 4; i++) src_wram[i] = i * 0x01234567UL;
        cpu_copy32(CART, (uint32_t)src_wram);

        dbgio_puts("\x1b[2J\x1b[H KRETSA BUS BENCH (8 KB moves)\n");
        dbgio_flush(); vdp2_sync(); vdp2_sync_wait();

        cpu_intc_mask_set(15);             /* no interrupts while timing */
        t = cpu_frt_count_get(); const uint32_t base_c = spin(never, 5000, false, &t);
        t = cpu_frt_count_get(); const uint32_t base_m = spin(never, 5000, true, &t);

        static char out[20][41];
        uint32_t line = 0;
        #undef CPU
        #define CPU(name, call) do {                                              \
                t0 = cpu_frt_count_get(); call; t = (uint16_t)(cpu_frt_count_get() - t0); \
                snprintf(out[line++], 41, " %-20s %6lu us", name, us(t));         \
        } while (0)
        #define DMA(name, startc, busy) do {                                      \
                t = cpu_frt_count_get(); startc; const uint32_t c = spin(busy, 0, false, &t); \
                while (scu_busy() || dmac_busy()) { }                             \
                uint16_t t2 = cpu_frt_count_get(); startc; const uint32_t m = spin(busy, 0, true, &t2); \
                while (scu_busy() || dmac_busy()) { }                             \
                snprintf(out[line++], 41, " %-20s %6lu us %3lu/%3lu%%", name, us(t), \
                    c * 100 / base_c, m * 100 / base_m);                          \
        } while (0)
        const uint32_t W = 0x20000000UL | (uint32_t)src_wram;

        CPU("CPU16 WRAM>SND", cpu_copy16(SND, (uint32_t)src_wram));
        CPU("CPU32 WRAM>SND", cpu_copy32(SND, (uint32_t)src_wram));
        CPU("CPU32 WRAM>CART", cpu_copy32(CART, (uint32_t)src_wram));
        CPU("CPU32 CART>WRAM", cpu_copy32(W, CART));
        DMA("SCU WRAM>SND", scu_start(SND, W, 0x101), scu_busy);
        DMA("SCU CART>SND", scu_start(SND, CART, 0x101), scu_busy);
        DMA("SCU CART>WRAM", scu_start(W, CART, 0x101), scu_busy);
        DMA("DMAC32 WRAM>SND", dmac_start(SND, W, CPU_DMAC_STRIDE_4_BYTES), dmac_busy);
        DMA("DMAC16 WRAM>SND", dmac_start(SND, W, CPU_DMAC_STRIDE_2_BYTES), dmac_busy);
        DMA("DMAC32 WRAM>CART", dmac_start(CART, W, CPU_DMAC_STRIDE_4_BYTES), dmac_busy);

        /* As above, while the SH-2 DMA does a CD-like A-bus to A-bus copy */
        DMA("+CD: SCU CART>SND", (dmac_start(CART + 0x10000, CART + 0x20000, CPU_DMAC_STRIDE_4_BYTES), scu_start(SND, CART, 0x101)), scu_busy);
        DMA("+CD: SCU WRAM>SND", (dmac_start(CART + 0x10000, CART + 0x20000, CPU_DMAC_STRIDE_4_BYTES), scu_start(SND, W, 0x101)), scu_busy);
        DMA("CD-like copy alone", dmac_start(CART + 0x10000, CART + 0x20000, CPU_DMAC_STRIDE_4_BYTES), dmac_busy);

        /* One 2 KB sector off the CD block's data port, each way */
        cd_block_cmd_selector_reset(0, 0);
        cd_block_cmd_cd_dev_connection_set(0);
        cd_block_cmd_disk_play(0, fad, 64);
        for (uint32_t i = 0; i < 20; i++) { t0 = cpu_frt_count_get(); while ((uint16_t)(cpu_frt_count_get() - t0) < 50000) { } }
        #define CDCPU(name, call) do { cd_sector_open(); CPU(name, call); cd_block_cmd_data_transfer_end(); } while (0)
        #define CDDMA(name, startc, busy) do {                                    \
                cd_sector_open(); t = cpu_frt_count_get(); startc; const uint32_t c = spin(busy, 0, false, &t); \
                while (scu_busy() || dmac_busy()) { } cd_block_cmd_data_transfer_end(); \
                cd_sector_open(); uint16_t t2 = cpu_frt_count_get(); startc; const uint32_t m = spin(busy, 0, true, &t2); \
                while (scu_busy() || dmac_busy()) { } cd_block_cmd_data_transfer_end(); \
                snprintf(out[line++], 41, " %-20s %6lu us %3lu/%3lu%%", name, us(t), \
                    c * 100 / base_c, m * 100 / base_m);                          \
        } while (0)
        CDCPU("CD 2K CPU16 >CART", { volatile uint16_t *d = (volatile uint16_t *)CART; for (int i = 0; i < 1024; i++) *d++ = *(volatile uint16_t *)0x25898000UL; });
        CDCPU("CD 2K CPU32 >CART", { volatile uint32_t *d = (volatile uint32_t *)CART; for (int i = 0; i < 512; i++) *d++ = *(volatile uint32_t *)0x25818000UL; });
        CDDMA("CD 2K DMAC32 >CART", cd_dmac(CART, 0x25818000UL, CPU_DMAC_STRIDE_4_BYTES), dmac_busy);
        CDDMA("CD 2K DMAC32 >WRAM", cd_dmac(W, 0x25818000UL, CPU_DMAC_STRIDE_4_BYTES), dmac_busy);
        CDDMA("CD 2K SCU >WRAM", cd_scu(W), scu_busy);

        /* Did the cart -> sound RAM DMA copy correctly? */
        scu_start(SND, CART, 0x101);
        while (scu_busy()) { }
        uint32_t bad = 0;
        for (uint32_t i = 0; i < N / 4; i++) {
                bad += ((volatile uint32_t *)SND)[i] != src_wram[i];
        }
        snprintf(out[line++], 41, " SCU CART>SND bad words: %lu", bad);
        cpu_intc_mask_set(0);

        dbgio_puts(" route                  time  CPU left\n"
                   "                              cache/mem\n");
        for (uint32_t i = 0; i < line; i++) { dbgio_puts(out[i]); dbgio_puts("\n"); }
        dbgio_puts("\n 2 decks need 352 KB/s = 44 moves/s\n");
        for (;;) { dbgio_flush(); vdp2_sync(); vdp2_sync_wait(); }
}
