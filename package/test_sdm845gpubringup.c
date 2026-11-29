/*
 * test_sdm845gpubringup.c -- host test for the board bring-up order.
 *
 * The four modules have their own register-level host tests; this one proves the property they
 * cannot: that the steps run in the order the hardware needs, that a failed step stops the
 * sequence before the next one touches a window that is not ready, and that the completed mask and
 * the reported stage name the step that actually failed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Sdm845GpuBringUp.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

enum { Gcc, Gpucc, Smmu, Gmu, Calls };

static int call_order[Calls];
static int call_count;
static Sdm845GpuBringUpStage fail_stage;

static Sdm845GccStatus gcc_step(const Sdm845GccIo *io, Sdm845GccResult *r) {
    (void)io;
    call_order[call_count++] = Gcc;
    r->writes = 11;
    return fail_stage == Sdm845GpuBringUpGcc ? Sdm845GccTimeout : Sdm845GccSuccess;
}

static Sdm845GpuccStatus gpucc_step(const Sdm845GpuccIo *io, Sdm845GpuccResult *r) {
    (void)io;
    call_order[call_count++] = Gpucc;
    r->polls = 22;
    return fail_stage == Sdm845GpuBringUpGpucc ? Sdm845GpuccClockNotLocked : Sdm845GpuccSuccess;
}

static int smmu_step(const Sdm845GmuSmmuIo *io, const Sdm845GmuSmmuConfig *c, Sdm845GmuSmmuResult *r) {
    (void)io;
    (void)c;
    call_order[call_count++] = Smmu;
    r->numcb = 8;
    return fail_stage == Sdm845GpuBringUpSmmu ? 0 : 1;
}

static Sdm845GmuStatus gmu_step(Sdm845GmuDevice *d, const Sdm845GmuConfig *c,
                                const AdrenoHfiStartupConfig *s, const Sdm845GmuStartupLimits *l,
                                Sdm845GmuStartupResult *r) {
    (void)d;
    (void)c;
    (void)s;
    (void)l;
    call_order[call_count++] = Gmu;
    r->load.phase = 8;
    return fail_stage == Sdm845GpuBringUpGmu ? Sdm845GmuTimeout : Sdm845GmuSuccess;
}

static const Sdm845GpuBringUpOps kStubOps = {gcc_step, gpucc_step, smmu_step, gmu_step};

typedef struct {
    Sdm845GccIo gcc;
    Sdm845GpuccIo gpucc;
    Sdm845GmuSmmuIo smmu;
    Sdm845GmuDevice gmu;
    Sdm845GmuConfig gmu_config;
    AdrenoHfiStartupConfig startup;
    Sdm845GmuStartupLimits limits;
    Sdm845GmuSmmuConfig smmu_config;
} Fixture;

static Sdm845GpuBringUpConfig wrap(Fixture *f) {
    Sdm845GpuBringUpConfig config;
    config.gcc = &f->gcc;
    config.gpucc = &f->gpucc;
    config.smmu = &f->smmu;
    config.gmu = &f->gmu;
    config.gmu_config = &f->gmu_config;
    config.startup = &f->startup;
    config.limits = &f->limits;
    config.smmu_config = &f->smmu_config;
    return config;
}

static Fixture fresh(void) {
    Fixture f;
    memset(&f, 0, sizeof f);
    return f;
}

static void reset(void) {
    call_count = 0;
    fail_stage = Sdm845GpuBringUpStageCount;
    for (int i = 0; i < Calls; i++)
        call_order[i] = -1;
}

static void expect_order(int a, int b, int c, int d) {
    CHECK(call_count == 4);
    CHECK(call_order[0] == a && call_order[1] == b && call_order[2] == c && call_order[3] == d);
}

static void expect_success(void) {
    Fixture f = fresh();
    Sdm845GpuBringUpConfig config = wrap(&f);
    Sdm845GpuBringUpResult result;
    reset();
    Sdm845GpuBringUpStatus status = Sdm845GpuBringUp(&config, &kStubOps, &result);
    CHECK(status == Sdm845GpuBringUpSuccess);
    expect_order(Gcc, Gpucc, Smmu, Gmu);
    CHECK(result.stage == Sdm845GpuBringUpStageCount);
    CHECK(result.completed == 0xfu);
    CHECK(result.gcc_status == Sdm845GccSuccess);
    CHECK(result.gpucc_status == Sdm845GpuccSuccess);
    CHECK(result.smmu_status == 1);
    CHECK(result.gmu_status == Sdm845GmuSuccess);
    /* The per-stage results are the modules' own structures, passed through untouched. */
    CHECK(result.gcc.writes == 11);
    CHECK(result.gpucc.polls == 22);
    CHECK(result.smmu.numcb == 8);
    CHECK(result.gmu.load.phase == 8);
}

static void expect_stop(Sdm845GpuBringUpStage stage, Sdm845GpuBringUpStatus status,
                        unsigned completed, int last_call) {
    Fixture f = fresh();
    Sdm845GpuBringUpConfig config = wrap(&f);
    Sdm845GpuBringUpResult result;
    reset();
    fail_stage = stage;
    Sdm845GpuBringUpStatus observed = Sdm845GpuBringUp(&config, &kStubOps, &result);
    CHECK(observed == status);
    CHECK(result.stage == stage);
    CHECK(result.completed == completed);
    /* The failing stage ran, and no later stage ran. */
    CHECK(call_count == last_call + 1);
    CHECK(call_order[last_call] == last_call);
}

static void expect_arguments(void) {
    Fixture f = fresh();
    Sdm845GpuBringUpConfig config = wrap(&f);
    Sdm845GpuBringUpResult result;
    reset();

    CHECK(Sdm845GpuBringUp(NULL, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    CHECK(Sdm845GpuBringUp(&config, NULL, &result) == Sdm845GpuBringUpArgument);
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, NULL) == Sdm845GpuBringUpArgument);
    CHECK(call_count == 0);

    config.gcc = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.gpucc = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.smmu = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.gmu = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.gmu_config = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.startup = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.limits = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    config = wrap(&f);
    config.smmu_config = NULL;
    CHECK(Sdm845GpuBringUp(&config, &kStubOps, &result) == Sdm845GpuBringUpArgument);
    CHECK(call_count == 0);

    /* A partial ops table is an argument error, not a half sequence. */
    Sdm845GpuBringUpOps ops = kStubOps;
    config = wrap(&f);
    ops.gcc = NULL;
    CHECK(Sdm845GpuBringUp(&config, &ops, &result) == Sdm845GpuBringUpArgument);
    ops = kStubOps;
    ops.gmu = NULL;
    CHECK(Sdm845GpuBringUp(&config, &ops, &result) == Sdm845GpuBringUpArgument);
    CHECK(call_count == 0);
}

static void expect_default_ops(void) {
    CHECK(Sdm845GpuBringUpDefaultOps.gcc == Sdm845GccEnableGpu);
    CHECK(Sdm845GpuBringUpDefaultOps.gpucc == Sdm845GpuccBringUp);
    CHECK(Sdm845GpuBringUpDefaultOps.smmu == Sdm845GmuSmmuInstall);
    CHECK(Sdm845GpuBringUpDefaultOps.gmu == Sdm845GmuColdStart);
    CHECK(Sdm845GpuBringUpStageName(Sdm845GpuBringUpGcc)[0] == 'g');
    CHECK(Sdm845GpuBringUpStageName(Sdm845GpuBringUpGmu)[0] == 'g');
    CHECK(Sdm845GpuBringUpStageName(Sdm845GpuBringUpGpucc)[1] == 'p');
    CHECK(Sdm845GpuBringUpStageName(Sdm845GpuBringUpSmmu)[0] == 's');
    CHECK(Sdm845GpuBringUpStageName(Sdm845GpuBringUpStageCount)[0] == 'c');
    CHECK(Sdm845GpuBringUpStageName((Sdm845GpuBringUpStage)9)[0] == 'u');
}

int main(void) {
    expect_success();
    expect_stop(Sdm845GpuBringUpGcc, Sdm845GpuBringUpGccError, 0x0u, Gcc);
    expect_stop(Sdm845GpuBringUpGpucc, Sdm845GpuBringUpGpuccError, 0x1u, Gpucc);
    expect_stop(Sdm845GpuBringUpSmmu, Sdm845GpuBringUpSmmuError, 0x3u, Smmu);
    expect_stop(Sdm845GpuBringUpGmu, Sdm845GpuBringUpGmuError, 0x7u, Gmu);
    expect_arguments();
    expect_default_ops();
    puts("sdm845-gpu-bringup: the four-step order, the stop-at-first-failure rule and eight "
         "argument controls passed");
    return 0;
}