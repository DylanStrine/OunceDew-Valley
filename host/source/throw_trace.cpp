// SPDX-License-Identifier: MIT
//
// Native backtraces for C++ throws, for finding where CoreCLR raises an exception.
// The host links with -Wl,--wrap=__cxa_throw (see ../Makefile), so every C++ throw in
// the program, CoreCLR's included, comes here first. While CoreCLR tracing is on
// (HelloNative.set_trace) it logs the exception type and the return addresses on the
// stack to stderr (native.log), then throws as usual. The "base" line gives the
// runtime address of coreclr_initialize, so the addresses can be matched to the ELF
// (dotnet-hello.elf) with addr2line after subtracting the load offset.

#include <stdint.h>
#include <stdio.h>
#include <typeinfo>
#include <unwind.h>

extern "C" int hello_trace_enabled(void);
extern "C" int coreclr_initialize(const char *, const char *, int, const char **, const char **, void **, unsigned int *);
extern "C" void __real___cxa_throw(void *object, std::type_info *type, void (*destructor)(void *)) __attribute__((noreturn));

namespace {
struct Trace {
    int count;
};

_Unwind_Reason_Code Frame(struct _Unwind_Context *context, void *argument)
{
    Trace *trace = static_cast<Trace *>(argument);
    uintptr_t pc = _Unwind_GetIP(context);
    if (pc == 0)
        return _URC_END_OF_STACK;
    fprintf(stderr, "THROW   #%d pc 0x%llx\n", trace->count, (unsigned long long)pc);
    if (++trace->count >= 40)
        return _URC_END_OF_STACK;
    return _URC_NO_REASON;
}
}

extern "C" void __wrap___cxa_throw(void *object, std::type_info *type, void (*destructor)(void *))
{
    if (hello_trace_enabled()) {
        fprintf(stderr, "THROW %s (base: coreclr_initialize at %p)\n", type ? type->name() : "?", (void *)coreclr_initialize);
        Trace trace = {0};
        _Unwind_Backtrace(Frame, &trace);
    }
    __real___cxa_throw(object, type, destructor);
}
