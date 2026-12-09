// QEMU 7.x linux-user, one ARM guest thread. Lists each instruction the marked callback at block 128 runs, with its
// size, and the guest's file mappings: what tools/sp16-code-order.py needs to count code lines per cache set.
#include <qemu-plugin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
enum { first_block = 48, hit_block = 128 };
struct instruction { uint32_t pc, size; bool ran; struct instruction *next; };
static struct instruction *instructions;
static uint32_t begin_pc, end_pc;
static unsigned callbacks, ran;
static bool in_callback, hit, invalid;

static void mark(unsigned cpu, void *data)
{
    (void)cpu;
    bool begin = data != NULL;
    if (begin == in_callback) invalid = true;
    in_callback = begin;
    hit = begin && first_block + callbacks == hit_block;
    if (!begin) ++callbacks;
}

static void run(unsigned cpu, void *data)
{
    (void)cpu;
    struct instruction *instruction = data;
    if (hit && !instruction->ran) {
        instruction->ran = true;
        ++ran;
    }
}

static void translate(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    (void)id;
    size_t count = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < count; ++i) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        if (pc == begin_pc || pc == end_pc)
            qemu_plugin_register_vcpu_insn_exec_cb(insn, mark, QEMU_PLUGIN_CB_NO_REGS,
                                                   pc == begin_pc ? &begin_pc : NULL);
        struct instruction *instruction = malloc(sizeof *instruction);
        *instruction = (struct instruction){(uint32_t)pc, (uint32_t)qemu_plugin_insn_size(insn), false, instructions};
        instructions = instruction;
        qemu_plugin_register_vcpu_insn_exec_cb(insn, run, QEMU_PLUGIN_CB_NO_REGS, instruction);
    }
}

static void report(qemu_plugin_id_t id, void *data)
{
    (void)id;
    (void)data;
    if (invalid || in_callback || !ran) {
        fprintf(stderr, "Invalid or missing code measurement at block %u\n", hit_block);
        return;
    }
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[512];
    while (maps && fgets(line, sizeof line, maps))
        if (strchr(line, '/')) fprintf(stderr, "MAP %s", line);
    if (maps) fclose(maps);
    // A block translated again lists its instructions again: the reader keeps each address once.
    for (const struct instruction *i = instructions; i; i = i->next)
        if (i->ran) fprintf(stderr, "CODE %08x %u\n", i->pc, i->size);
    fprintf(stderr, "block instructions_listed measured_callbacks\n%u %u %u\n", hit_block, ran, callbacks);
}

static uint32_t marker(const char *arg, const char *prefix)
{
    size_t n = strlen(prefix);
    if (strncmp(arg, prefix, n) || !arg[n] || strspn(arg + n, "0123456789abcdefABCDEF") != strlen(arg + n))
        return 0;
    char *end;
    unsigned long long value = strtoull(arg + n, &end, 16);
    return !*end && value <= UINT32_MAX ? (uint32_t)value : 0;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    if (info->system_emulation || strcmp(info->target_name, "arm") || argc != 2) return -1;
    begin_pc = marker(argv[0], "begin=");
    end_pc = marker(argv[1], "end=");
    if (!begin_pc || !end_pc || begin_pc == end_pc) return -1;
    qemu_plugin_register_vcpu_tb_trans_cb(id, translate);
    qemu_plugin_register_atexit_cb(id, report, NULL);
    return 0;
}
