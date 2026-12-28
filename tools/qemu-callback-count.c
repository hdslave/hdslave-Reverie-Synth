// QEMU 7.x linux-user, one guest thread. Count instructions between markers in the CLAP fixture.
#include <qemu-plugin.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
static uint64_t count, start, sum, max, blocks;
static uint64_t begin_pc, end_pc;

#ifdef REVERIE_BENCH_PASSAGE
static uint64_t followups[64];
static unsigned followup_count;

static int compare_cost(const void *a, const void *b)
{
    uint64_t left = *(const uint64_t *)a, right = *(const uint64_t *)b;
    return (left > right) - (left < right);
}
#endif

static void capture(unsigned int cpu, void *user)
{
    (void)cpu;
    if (user == &start) {
        start = count;
    } else {
        const uint64_t cost = count - start;
#ifdef REVERIE_BENCH_PASSAGE
        // extended-chords follows every third replacement with another strike 12 samples later.
        // Callbacks are 64 frames; the first counted callback is block 48.
        if (followup_count < 64 && blocks + 48 == (8192u + followup_count * 3u * 1103u + 12u) / 64u)
            followups[followup_count++] = cost;
#endif
#ifdef REVERIE_BENCH_PRESSURE
        fprintf(stderr, "block %" PRIu64 " %" PRIu64 "\n", blocks, cost);
#endif
        sum += cost;
        if (cost > max) max = cost;
        ++blocks;
    }
}

static void translate(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    const size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; ++i) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        const uint64_t addr = qemu_plugin_insn_vaddr(insn);
        if (addr == begin_pc || addr == end_pc)
            qemu_plugin_register_vcpu_insn_exec_cb(insn, capture, QEMU_PLUGIN_CB_NO_REGS,
                                                  addr == begin_pc ? &start : NULL);
        qemu_plugin_register_vcpu_insn_exec_inline(insn, QEMU_PLUGIN_INLINE_ADD_U64, &count, 1);
    }
}

static void report(qemu_plugin_id_t id, void *user)
{
    (void)id;
    (void)user;
    if (blocks)
        fprintf(stderr, "Guest instructions per process call: average %.1f, max %" PRIu64 " (%" PRIu64 " blocks)\n",
                (double)sum / blocks, max, blocks);
#ifdef REVERIE_BENCH_PASSAGE
    if (followup_count == 64) {
        qsort(followups, followup_count, sizeof(*followups), compare_cost);
        // The nearest-rank 95th percentile is the 61st of 64 sorted callback costs.
        fprintf(stderr, "Follow-up callbacks: 64, p95 %" PRIu64 ", max %" PRIu64 "\n",
                followups[60], followups[63]);
    }
#endif
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    (void)info;
    if (argc != 2 || strncmp(argv[0], "begin=", 6) || strncmp(argv[1], "end=", 4)) return -1;
    begin_pc = strtoull(argv[0] + 6, NULL, 16);
    end_pc = strtoull(argv[1] + 4, NULL, 16);
    if (!begin_pc || !end_pc || begin_pc == end_pc) return -1;
    qemu_plugin_register_vcpu_tb_trans_cb(id, translate);
    qemu_plugin_register_atexit_cb(id, report, NULL);
    return 0;
}
