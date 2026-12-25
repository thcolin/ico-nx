/* switch/nx.h: what the runtime needs from Horizon. */
#ifndef ICORECOMP_SWITCH_NX_H
#define ICORECOMP_SWITCH_NX_H

#include <cstdint>

struct RtPadState;

constexpr const char* RT_NX_DIR = "sdmc:/switch/ico";

/* Threads are cooperative on Horizon between equal priorities on one core,
 * and std::thread leaves every thread on the creator's core. Places the
 * calling thread by its runtime name. */
void rt_nx_place_thread(const char* name);

bool rt_nx_audio_open();
void rt_nx_audio_put(const float* lr, uint32_t frames);
int rt_nx_audio_queued_frames();
uint64_t rt_nx_audio_underruns();
void rt_nx_audio_close();

void rt_nx_pad_init();
/* False when the console asks the program to close. */
bool rt_nx_pad_update();
bool rt_nx_pad_read(int port, RtPadState* out);
void rt_nx_pad_rumble(int port, uint8_t small_motor, uint8_t big_motor);

#endif
