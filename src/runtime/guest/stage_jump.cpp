/* guest/stage_jump.cpp: starts a new game in the stage ICORECOMP_STAGE names.
 *
 * Does what the game does to resume a save (layout_action, 0x001BBDB4): asks
 * the stage manager for the stage, then ACTGame_SetActors_Debug(stage, 0)
 * places the actors at the stage's entrance. The scripted-scene word is
 * cleared first, as debug_SelectStageMain (0x001B0540) does: the new game
 * raises it for its opening, and Ico ignores the pad while it is set. The
 * progress bits are those of a new game: doors that an earlier stage opens
 * stay shut.
 *
 * Every request goes through stgmgrForceSwitchWithFadeColor (0x001A8DD8), so
 * that is the function replaced, once. The numbers are the rows of the stage
 * table at 0x005F5DD0; docs/stages.md lists them. */
#include "stage_jump.h"

#include "../ee/kernel.h"
#include "../runtime.h"

#include "recomp_api.h"

#include <cstdlib>

namespace {

constexpr uint32_t kForceSwitch = 0x001A8DD8;
constexpr uint32_t kLoadStage = 0x001A85E0;
constexpr uint32_t kSetActors = 0x00146F40;
constexpr uint32_t kSceneGp = 0xFFFF9F18; /* offset from $gp */
constexpr int kNewGameStage = 41; /* STGOP2, the ride through the forest */

int g_stage = 0;
recomp_fn_t g_switch = nullptr;
recomp_fn_t g_load = nullptr;

void switch_stage(R5900Context* ctx) {
    const int asked = ctx->r[4].s32x[0];
    if (!g_stage || asked != kNewGameStage) { g_switch(ctx); return; }
    const uint64_t stage = (uint64_t)g_stage;
    g_stage = 0;
    rt_gwrite32(ctx->r[28].u32x[0] + kSceneGp, 0);
    ctx->r[4].u64x[0] = stage;
    g_switch(ctx);
    ctx->r[4].u64x[0] = stage;
    ctx->r[5].u64x[0] = 0;
    g_functab[RECOMP_FUNC_IDX(kSetActors)](ctx);
    rt_log_info("stage", "new game opens stage %d (ICORECOMP_STAGE)", (int)stage);
}

/* start_stage_Load_thread, which every stage goes through: the log says where
 * the game went on to by itself. */
void load_stage(R5900Context* ctx) {
    rt_log_info("stage", "stage %d loads", ctx->r[4].s32x[0]);
    g_load(ctx);
}

} // namespace

void rt_stage_jump_install() {
    const char* v = std::getenv("ICORECOMP_STAGE");
    if (!v || !*v) return;
    g_stage = std::atoi(v);
    g_switch = g_functab[RECOMP_FUNC_IDX(kForceSwitch)];
    g_load = g_functab[RECOMP_FUNC_IDX(kLoadStage)];
    if (!g_switch || !g_load) return;
    rt_override(kForceSwitch, switch_stage);
    rt_override(kLoadStage, load_stage);
}
