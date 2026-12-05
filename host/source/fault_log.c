// SPDX-License-Identifier: MIT
//
// A note in native.log when the process dies of a CPU fault (a null pointer, a bad jump).
//
// Without this, libnx's exception entry finds no handler and the process ends silently. Here
// libnx's handler hook gets the faulting thread's registers: we print the fault, PC, LR, FP, SP and
// FAR, and walk the frame-pointer chain, saying for each address whether it is in the host
// (with its offset from the start of stardew.elf, for tools/symbolize.sh) or in JIT code (a
// managed method), then let the process end as it would have.

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <switch.h>

int switch2_query_jit_mapping(const void *address, void **base, size_t *length);
extern char _start[];
extern char __end__[];

alignas(16) uint8_t __nx_exception_stack[0x10000];
uint64_t __nx_exception_stack_size = sizeof(__nx_exception_stack);
// Without this, libnx's entry gives up (and the process ends silently) whenever the kernel
// reports a debugger attached, which kaiHEN's environment may.
uint32_t __nx_exception_ignoredebug = 1;

static const char *fault_name(uint32_t desc)
{
    switch (desc) {
    case ThreadExceptionDesc_InstructionAbort: return "instruction abort (bad jump)";
    case ThreadExceptionDesc_MisalignedPC: return "misaligned PC";
    case ThreadExceptionDesc_MisalignedSP: return "misaligned SP";
    case ThreadExceptionDesc_SError: return "SError";
    case ThreadExceptionDesc_BadSVC: return "bad SVC";
    case ThreadExceptionDesc_Trap: return "trap (undefined instruction or brk)";
    case ThreadExceptionDesc_Other: return "data abort or other (bad memory access)";
    default: return "unknown";
    }
}

static void describe(char *out, size_t size, uint64_t address)
{
    void *base = NULL;
    size_t length = 0;
    if (address >= (uint64_t)_start && address < (uint64_t)__end__)
        snprintf(out, size, "host+0x%" PRIx64, address - (uint64_t)_start);
    else if (address && switch2_query_jit_mapping((const void *)address, &base, &length))
        snprintf(out, size, "JIT code (mapping %p+0x%" PRIx64 ")", base, (uint64_t)((uint8_t *)address - (uint8_t *)base));
    else
        snprintf(out, size, "?");
}

static void say(const char *text)
{
    write(STDERR_FILENO, text, strlen(text));
}

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    static int entered;
    if (__atomic_fetch_add(&entered, 1, __ATOMIC_RELAXED))
        return;
    char line[256], where[96];
    snprintf(line, sizeof line, "\nCRASH: %s (desc 0x%x) on thread 0x%x\n", fault_name(ctx->error_desc), ctx->error_desc,
             (unsigned)threadGetCurHandle());
    say(line);
    describe(where, sizeof where, ctx->pc.x);
    snprintf(line, sizeof line, "CRASH: pc  0x%016" PRIx64 "  %s\n", ctx->pc.x, where);
    say(line);
    describe(where, sizeof where, ctx->lr.x);
    snprintf(line, sizeof line, "CRASH: lr  0x%016" PRIx64 "  %s\n", ctx->lr.x, where);
    say(line);
    snprintf(line, sizeof line, "CRASH: far 0x%016" PRIx64 " (address it touched)  sp 0x%016" PRIx64 "  fp 0x%016" PRIx64 "\n",
             ctx->far.x, ctx->sp.x, ctx->fp.x);
    say(line);
    for (int i = 0; i < 29; i += 4) {
        int n = snprintf(line, sizeof line, "CRASH: ");
        for (int j = i; j < i + 4 && j < 29; j++)
            n += snprintf(line + n, sizeof line - (size_t)n, "x%-2d %016" PRIx64 "  ", j, ctx->cpu_gprs[j].x);
        snprintf(line + n, sizeof line - (size_t)n, "\n");
        say(line);
    }

    // Frame-pointer chain: [fp] = caller's fp, [fp+8] = return address.
    uint64_t fp = ctx->fp.x;
    for (int depth = 0; depth < 32 && fp && !(fp & 7); depth++) {
        if (fp < ctx->sp.x || fp - ctx->sp.x > 0x1000000)
            break; // left this thread's stack
        uint64_t next = ((uint64_t *)fp)[0];
        uint64_t ret = ((uint64_t *)fp)[1];
        describe(where, sizeof where, ret);
        snprintf(line, sizeof line, "CRASH: #%-2d 0x%016" PRIx64 "  %s\n", depth, ret, where);
        say(line);
        if (next <= fp)
            break;
        fp = next;
    }
    say("CRASH: host+... offsets: tools/symbolize.sh <offset>...; JIT code is a managed method\n");
    fsync(STDERR_FILENO);
}
