/* A PC sampler, for machines without perf.
 *   gcc -O2 -shared -fPIC -o pcsample.so pcsample.c
 *   PCSAMPLE_OUT=pcs.bin LD_PRELOAD=./pcsample.so ./ico ; pcsample.py ico pcs.bin
 * PCSAMPLE_SKIP: seconds of CPU time ignored at the start. */
#define _GNU_SOURCE
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <ucontext.h>

#define MAX_SAMPLES (1u << 20)
static uint64_t samples[MAX_SAMPLES];
static uint32_t count;
static uint64_t base, limit, text_end;
#define CALLED (1ull << 62)

static void on_prof(int sig, siginfo_t* si, void* uc) {
    (void)sig; (void)si;
    uint32_t i = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
    if (i >= MAX_SAMPLES) return;
#if defined(__x86_64__)
    const greg_t* r = ((ucontext_t*)uc)->uc_mcontext.gregs;
    uint64_t pc = (uint64_t)r[REG_RIP];
    /* Outside the executable: charge the caller, the first stack word that points into it. */
    if (pc < base || pc >= limit) {
        const uint64_t* sp = (const uint64_t*)r[REG_RSP];
        for (int k = 0; k < 48; k++)
            if (sp[k] >= base && sp[k] < text_end) { pc = sp[k] | CALLED; break; }
    }
    samples[i] = pc - base;
#else
    samples[i] = (uint64_t)((ucontext_t*)uc)->uc_mcontext.pc - base;
#endif
}

static int first_module(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size; (void)data;
    base = info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr)* p = &info->dlpi_phdr[i];
        uint64_t end = base + p->p_vaddr + p->p_memsz;
        if (p->p_type == PT_LOAD && end > limit) limit = end;
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X)) text_end = end;
    }
    return 1;
}

__attribute__((constructor)) static void start(void) {
    if (!getenv("PCSAMPLE_OUT")) return;
    dl_iterate_phdr(first_module, NULL);
    struct sigaction sa = {0};
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    const char* skip = getenv("PCSAMPLE_SKIP");
    struct itimerval it = {{0, 1000}, {skip ? atoi(skip) : 0, 1000}};
    setitimer(ITIMER_PROF, &it, NULL);
}

__attribute__((destructor)) static void stop(void) {
    const char* out = getenv("PCSAMPLE_OUT");
    if (!out) return;
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_PROF, &off, NULL);
    FILE* f = fopen(out, "wb");
    if (!f) return;
    fwrite(samples, 8, count < MAX_SAMPLES ? count : MAX_SAMPLES, f);
    fclose(f);
}
