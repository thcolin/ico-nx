/* ICORECOMP_STAGE=<n>: a new game starts in stage n. See stage_jump.cpp. */
#ifndef ICORECOMP_GUEST_STAGE_JUMP_H
#define ICORECOMP_GUEST_STAGE_JUMP_H

/* Once, after g_functab_init. Does nothing without the variable. */
void rt_stage_jump_install();

#endif
