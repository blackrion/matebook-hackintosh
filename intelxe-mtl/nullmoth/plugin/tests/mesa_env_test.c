/* Offline unit test for nvmtl_mesa_env.h (GuC low-latency driconf & MESA_LOG_LEVEL stderr hygiene). */
#include "nvmtl_mesa_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

int main(void)
{
    const char *why = NULL;

    /* 1. Default CLI process: unsets inherited force_guc_low_latency=false so Mesa stays silent */
    unsetenv("NVMTL_GUC_LOW_LATENCY");
    setenv("force_guc_low_latency", "false", 1);
    CHECK(nvmtl_apply_guc_hint_env("vt_roundtrip", 0, &why) == 0);
    CHECK(getenv("force_guc_low_latency") == NULL);

    /* 2. Inherited force_guc_low_latency=0 also unset */
    setenv("force_guc_low_latency", "0", 1);
    CHECK(nvmtl_apply_guc_hint_env("mtlprobe", 0, &why) == 0);
    CHECK(getenv("force_guc_low_latency") == NULL);

    /* 3. Explicit caller force_guc_low_latency=true preserved on non-UI process */
    setenv("force_guc_low_latency", "true", 1);
    CHECK(nvmtl_apply_guc_hint_env("vkcube", 0, &why) == 1);
    CHECK(getenv("force_guc_low_latency") && !strcmp(getenv("force_guc_low_latency"), "true"));

    /* 4. System UI process always unsets force_guc_low_latency even when opt-in file or env exists */
    setenv("force_guc_low_latency", "true", 1);
    CHECK(nvmtl_apply_guc_hint_env("WindowServer", 1, &why) == 0);
    CHECK(getenv("force_guc_low_latency") == NULL);

    /* 5. Opt-in file enables low-latency on regular app */
    unsetenv("force_guc_low_latency");
    CHECK(nvmtl_apply_guc_hint_env("Geekbench", 1, &why) == 1);
    CHECK(getenv("force_guc_low_latency") && !strcmp(getenv("force_guc_low_latency"), "true"));

    /* 6. NVMTL_GUC_LOW_LATENCY=0 overrides opt-in file and unsets env */
    setenv("NVMTL_GUC_LOW_LATENCY", "0", 1);
    CHECK(nvmtl_apply_guc_hint_env("Geekbench", 1, &why) == 0);
    CHECK(getenv("force_guc_low_latency") == NULL);

    /* 7. NVMTL_GUC_LOW_LATENCY=1 enables even on UI process (explicit override) */
    setenv("NVMTL_GUC_LOW_LATENCY", "1", 1);
    CHECK(nvmtl_apply_guc_hint_env("WindowServer", 0, &why) == 1);
    CHECK(getenv("force_guc_low_latency") && !strcmp(getenv("force_guc_low_latency"), "true"));
    unsetenv("NVMTL_GUC_LOW_LATENCY");
    unsetenv("force_guc_low_latency");

    /* 8. MESA_LOG_LEVEL defaults to "error" when unset or empty, preserves explicit override */
    unsetenv("MESA_LOG_LEVEL");
    nvmtl_apply_mesa_log_env();
    CHECK(getenv("MESA_LOG_LEVEL") && !strcmp(getenv("MESA_LOG_LEVEL"), "error"));

    setenv("MESA_LOG_LEVEL", "", 1);
    nvmtl_apply_mesa_log_env();
    CHECK(getenv("MESA_LOG_LEVEL") && !strcmp(getenv("MESA_LOG_LEVEL"), "error"));

    setenv("MESA_LOG_LEVEL", "warning", 1);
    nvmtl_apply_mesa_log_env();
    CHECK(getenv("MESA_LOG_LEVEL") && !strcmp(getenv("MESA_LOG_LEVEL"), "warning"));

    if (g_fail) { fprintf(stderr, "mesa_env_test: %d failure(s)\n", g_fail); return 1; }
    printf("mesa_env_test: ok\n");
    return 0;
}
