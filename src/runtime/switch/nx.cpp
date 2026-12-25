#include "nx.h"

#include "../guest/menu_nav.h"
#include "../host/input.h"
#include "../runtime.h"

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <sys/stat.h>
#include <vector>

/* ---- process ------------------------------------------------------------- */

extern "C" {

extern char __start__;

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

/* env.txt: one KEY=VALUE a line, the same variables the desktop build reads. */
static void load_env() {
    char path[64], line[512];
    std::snprintf(path, sizeof path, "%s/env.txt", RT_NX_DIR);
    std::FILE* f = std::fopen(path, "r");
    if (!f) return;
    while (std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        char* eq = std::strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
    }
    std::fclose(f);
}

/* tour.txt: stage numbers, one a line. Takes the first one out of the file for
 * this run, which logs to tour/<stage>.log, and asks hbloader to start the
 * program again while some are left. */
static bool g_tour = false;
static void take_tour_stage() {
    char path[64], stage[16] = "", rest[1024], log[64];
    std::snprintf(path, sizeof path, "%s/tour.txt", RT_NX_DIR);
    std::FILE* f = std::fopen(path, "r");
    if (!f) return;
    const bool got = std::fgets(stage, sizeof stage, f) != nullptr;
    const size_t left = std::fread(rest, 1, sizeof rest, f);
    std::fclose(f);
    std::remove(path);
    if (!got) return;
    stage[std::strcspn(stage, "\r\n")] = 0;
    std::snprintf(log, sizeof log, "%s/tour", RT_NX_DIR);
    mkdir(log, 0777);
    std::snprintf(log, sizeof log, "%s/tour/%s.log", RT_NX_DIR, stage);
    g_tour = true;
    setenv("ICORECOMP_STAGE", stage, 1);
    setenv("ICORECOMP_LOG", log, 1);
    if (!left || !(f = std::fopen(path, "w"))) return;
    std::fwrite(rest, 1, left, f);
    std::fclose(f);
    std::snprintf(path, sizeof path, "%s/ico.nro", RT_NX_DIR);
    envSetNextLoad(path, path);
}

void userAppInit(void) {
    mkdir("sdmc:/switch", 0777);
    mkdir(RT_NX_DIR, 0777);
    load_env();
    take_tour_stage();
}

/* Offsets are from the start of the NRO, which is what addr2line wants
 * against the ELF of the same build. */
void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    char path[64];
    std::snprintf(path, sizeof path, "%s/crash.txt", RT_NX_DIR);
    std::FILE* f = std::fopen(path, "w");
    if (!f) return;
    const u64 base = (u64)&__start__;
    std::fprintf(f, "error 0x%x pc +0x%lx lr +0x%lx far 0x%lx sp 0x%lx base 0x%lx\n",
        ctx->error_desc, ctx->pc.x - base, ctx->lr.x - base, ctx->far.x, ctx->sp.x, base);
    for (int i = 0; i < 29; ++i) std::fprintf(f, "x%d 0x%lx\n", i, ctx->cpu_gprs[i].x);
    u64 fp = ctx->fp.x;
    for (int i = 0; i < 32 && fp && !(fp & 7); ++i) {
        MemoryInfo info;
        u32 page;
        if (R_FAILED(svcQueryMemory(&info, &page, fp)) || !(info.perm & Perm_R)) break;
        const u64* frame = (const u64*)fp;
        std::fprintf(f, "frame +0x%lx\n", frame[1] - base);
        if (frame[0] <= fp) break;
        fp = frame[0];
    }
    std::fclose(f);
}

} // extern "C"

/* ---- threads -------------------------------------------------------------- */

void rt_nx_place_thread(const char* name) {
    int core = 2;
    if (std::strstr(name, "EE")) core = 0;
    else if (std::strstr(name, "GS")) core = 1;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
}

/* ---- audio ---------------------------------------------------------------- */

namespace {

constexpr uint32_t kRing = 1u << 16; /* stereo frames, 1.4 s */
constexpr uint32_t kChunk = 480;     /* 10 ms */
constexpr int kBuffers = 4;

int16_t g_ring[kRing][2];
std::atomic<uint32_t> g_ring_head{0}, g_ring_tail{0};
std::atomic<uint64_t> g_underruns{0};
std::atomic<bool> g_audio_run{false};
Thread g_audio_thread;
bool g_audio_open = false;

void audio_main(void*) {
    const size_t bytes = (kChunk * 4 + 0xFFF) & ~size_t(0xFFF);
    int16_t* mem = (int16_t*)memalign(0x1000, bytes * kBuffers);
    if (!mem) return;
    std::memset(mem, 0, bytes * kBuffers);
    AudioOutBuffer bufs[kBuffers] = {};
    for (int i = 0; i < kBuffers; ++i) {
        bufs[i].buffer = (u8*)mem + bytes * i;
        bufs[i].buffer_size = bytes;
        bufs[i].data_size = kChunk * 4;
        audoutAppendAudioOutBuffer(&bufs[i]);
    }
    bool fed = false;
    while (g_audio_run.load(std::memory_order_relaxed)) {
        AudioOutBuffer* done = nullptr;
        u32 n = 0;
        if (R_FAILED(audoutWaitPlayFinish(&done, &n, 100000000ull)) || !done) continue;
        int16_t* out = (int16_t*)done->buffer;
        const uint32_t tail = g_ring_tail.load(std::memory_order_relaxed);
        const uint32_t have = g_ring_head.load(std::memory_order_acquire) - tail;
        const uint32_t take = std::min(have, kChunk);
        for (uint32_t i = 0; i < take; ++i)
            std::memcpy(out + i * 2, g_ring[(tail + i) & (kRing - 1)], 4);
        std::memset(out + take * 2, 0, (kChunk - take) * 4);
        g_ring_tail.store(tail + take, std::memory_order_release);
        fed |= take != 0;
        if (fed && take < kChunk) g_underruns.fetch_add(1, std::memory_order_relaxed);
        audoutAppendAudioOutBuffer(done);
    }
    audoutStopAudioOut();
    std::free(mem);
}

} // namespace

bool rt_nx_audio_open() {
    if (R_FAILED(audoutInitialize())) return false;
    if (R_FAILED(audoutStartAudioOut())) {
        audoutExit();
        return false;
    }
    g_audio_run = true;
    if (R_FAILED(threadCreate(&g_audio_thread, audio_main, nullptr, nullptr, 0x8000, 0x20, 2)) ||
        R_FAILED(threadStart(&g_audio_thread))) {
        g_audio_run = false;
        audoutExit();
        return false;
    }
    g_audio_open = true;
    return true;
}

void rt_nx_audio_put(const float* lr, uint32_t frames) {
    if (!g_audio_open) return;
    const uint32_t head = g_ring_head.load(std::memory_order_relaxed);
    const uint32_t room = kRing - (head - g_ring_tail.load(std::memory_order_acquire));
    frames = std::min(frames, room);
    for (uint32_t i = 0; i < frames; ++i) {
        int16_t* s = g_ring[(head + i) & (kRing - 1)];
        for (int c = 0; c < 2; ++c)
            s[c] = (int16_t)(std::clamp(lr[i * 2 + c], -1.0f, 1.0f) * 32767.0f);
    }
    g_ring_head.store(head + frames, std::memory_order_release);
}

int rt_nx_audio_queued_frames() {
    if (!g_audio_open) return -1;
    return (int)(g_ring_head.load(std::memory_order_acquire) - g_ring_tail.load(std::memory_order_acquire));
}

uint64_t rt_nx_audio_underruns() { return g_underruns.load(std::memory_order_relaxed); }

void rt_nx_audio_close() {
    if (!g_audio_open) return;
    g_audio_open = false;
    g_audio_run = false;
    threadWaitForExit(&g_audio_thread);
    threadClose(&g_audio_thread);
    audoutExit();
}

/* ---- controllers ----------------------------------------------------------- */

namespace {

PadState g_pads[RT_PAD_PORTS];
/* Handheld, dual Joy-Con and full-key each answer to their own handles. */
HidVibrationDeviceHandle g_vib[RT_PAD_PORTS][3][2];

struct Bind {
    u64 nx;
    uint16_t pad;
};
const Bind kBinds[] = {
    {HidNpadButton_A, RT_PAD_CROSS},
    {HidNpadButton_Y, RT_PAD_SQUARE},  {HidNpadButton_X, RT_PAD_TRIANGLE},
    {HidNpadButton_L, RT_PAD_L1},      {HidNpadButton_R, RT_PAD_R1},
    {HidNpadButton_ZL, RT_PAD_L2},     {HidNpadButton_ZR, RT_PAD_R2},
    {HidNpadButton_Plus, RT_PAD_START}, {HidNpadButton_Minus, RT_PAD_SELECT},
    {HidNpadButton_StickL, RT_PAD_L3}, {HidNpadButton_StickR, RT_PAD_R3},
    {HidNpadButton_Up, RT_PAD_UP},     {HidNpadButton_Down, RT_PAD_DOWN},
    {HidNpadButton_Left, RT_PAD_LEFT}, {HidNpadButton_Right, RT_PAD_RIGHT},
};

uint8_t axis(s32 v) { return (uint8_t)std::clamp((v + 32768) >> 8, 0, 255); }

} // namespace

void rt_nx_pad_init() {
    /* Nobody touches the console during a tour. */
    if (g_tour) appletSetAutoSleepDisabled(true);
    padConfigureInput(RT_PAD_PORTS, HidNpadStyleSet_NpadStandard);
    padInitialize(&g_pads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
    padInitialize(&g_pads[1], HidNpadIdType_No2);
    for (int p = 0; p < RT_PAD_PORTS; ++p) {
        const HidNpadIdType id = p ? HidNpadIdType_No2 : HidNpadIdType_No1;
        if (p == 0)
            hidInitializeVibrationDevices(g_vib[p][0], 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
        hidInitializeVibrationDevices(g_vib[p][1], 2, id, HidNpadStyleTag_NpadJoyDual);
        hidInitializeVibrationDevices(g_vib[p][2], 2, id, HidNpadStyleTag_NpadFullKey);
    }
}

bool rt_nx_pad_update() {
    if (!appletMainLoop()) return false;
    for (PadState& p : g_pads) padUpdate(&p);
    return true;
}

bool rt_nx_pad_read(int port, RtPadState* out) {
    /* Port 0 always answers: the console has a player even while a
     * controller is asleep. Port 1 is Yorda's player, when there is one. */
    if (port > 0 && !padIsConnected(&g_pads[port])) return false;
    const PadState& p = g_pads[port];
    const u64 held = padGetButtons(&p);
    *out = RtPadState{};
    for (const Bind& b : kBinds)
        if (held & b.nx) out->buttons |= b.pad;
    /* The game cancels with triangle. B does it on its menus and is circle in
     * play, and keeps the meaning it had when it went down until it comes up. */
    static uint16_t b_as[RT_PAD_PORTS] = {};
    if (!(held & HidNpadButton_B)) b_as[port] = 0;
    else if (!b_as[port]) b_as[port] = rt_guest_menu_active() ? RT_PAD_TRIANGLE : RT_PAD_CIRCLE;
    out->buttons |= b_as[port];
    const HidAnalogStickState l = padGetStickPos(&p, 0), r = padGetStickPos(&p, 1);
    out->lx = axis(l.x);
    out->ly = axis(-l.y);
    out->rx = axis(r.x);
    out->ry = axis(-r.y);
    return true;
}

void rt_nx_pad_rumble(int port, uint8_t small_motor, uint8_t big_motor) {
    static int last[RT_PAD_PORTS] = {};
    const int now = small_motor << 8 | big_motor;
    if (now == last[port]) return;
    last[port] = now;
    HidVibrationValue v[2];
    for (HidVibrationValue& x : v) {
        x.amp_low = big_motor / 255.0f;
        x.freq_low = 160.0f;
        x.amp_high = small_motor ? 0.4f : 0.0f;
        x.freq_high = 320.0f;
    }
    const u32 style = padGetStyleSet(&g_pads[port]);
    const int slot = style & HidNpadStyleTag_NpadHandheld ? 0 : style & HidNpadStyleTag_NpadJoyDual ? 1 : 2;
    if (port > 0 && slot == 0) return;
    hidSendVibrationValues(g_vib[port][slot], v, 2);
}
