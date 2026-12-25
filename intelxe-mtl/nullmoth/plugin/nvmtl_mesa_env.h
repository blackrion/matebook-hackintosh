/* nvmtl_mesa_env.h - Mesa driconf & stderr log environment policy for NVMTLDriver.
   Pure header so nullmoth/plugin/tests/mesa_env_test.c can verify the policy offline under ASAN/UBSan. */
#ifndef NVMTL_MESA_ENV_H
#define NVMTL_MESA_ENV_H

#include <stdlib.h>
#include <string.h>

/* Applies the GuC low-latency driconf environment variable.
   ANV's built-in driconf default for force_guc_low_latency is false. When off, we unset force_guc_low_latency
   instead of setting "false" so Mesa xmlconfig does not emit
   "ATTENTION: default value of option force_guc_low_latency overridden by environment." to stderr and child
   processes do not inherit a redundant force_guc_low_latency=false variable.
   Returns 1 when low-latency is active (env set to "true" or explicitly enabled by caller), 0 when off. */
static inline int nvmtl_apply_guc_hint_env(const char *proc_name, int low_latency_file_present, const char **why_out)
{
    static const char *const ui[] = { "WindowServer", "loginwindow", "Dock", "com.apple.dock.extra", "SystemUIServer",
        "ControlCenter", "NotificationCenter", "WindowManager", "ScreenSaverEngine", "legacyScreenSaver" };
    const char *o = getenv("NVMTL_GUC_LOW_LATENCY");
    const char *why = "default";
    int on = 0, system_ui = 0;
    for (size_t i = 0; proc_name && i < sizeof ui / sizeof *ui; i++)
        system_ui |= !strcmp(proc_name, ui[i]);
    if (o && *o) {
        on = *o != '0';
        why = "NVMTL_GUC_LOW_LATENCY";
    } else if (system_ui) {
        on = 0;
        why = "the system's interface";
    } else if (low_latency_file_present) {
        on = 1;
        why = "turned on (NVMTLDriver.low-latency)";
    } else {
        const char *cur = getenv("force_guc_low_latency");
        if (cur && *cur && strcmp(cur, "false") && strcmp(cur, "0")) {
            if (why_out) *why_out = "inherited";
            return 1;
        }
        on = 0;
        why = "default";
    }
    if (on) setenv("force_guc_low_latency", "true", 1);
    else unsetenv("force_guc_low_latency");
    if (why_out) *why_out = why;
    return on;
}

/* Silences non-fatal Mesa startup warnings (e.g. "Support for this platform is experimental with Xe KMD") on stderr
   while preserving MESA: error messages and respecting any explicit user MESA_LOG_LEVEL override. */
static inline void nvmtl_apply_mesa_log_env(void)
{
    const char *cur = getenv("MESA_LOG_LEVEL");
    if (!cur || !*cur) setenv("MESA_LOG_LEVEL", "error", 1);
}

#endif /* NVMTL_MESA_ENV_H */
