/* Private helpers of the VS2012 CRT (msvcr110.dll) used by the Miles DLLs.
 * Everything with a ucrtbase/vcruntime140 equivalent links to the recompiled
 * runtime by name; only these have no counterpart. */
#include "hle.h"

static uint64_t ucrt_fn(const char *name)
{
    static LoadedModule *u;
    if (!u) u = xr_module_by_name("ucrt");
    return xr_export_lookup(u, name, 0);
}
HLE(_malloc_crt) { RET(GCALL(c, ucrt_fn("malloc"), A1)); }
HLE(_calloc_crt) { RET(GCALL(c, ucrt_fn("calloc"), A1, A2)); }
/* DLL atexit tables: the modules are never unloaded, so registration only reports success */
HLE(__dllonexit) { RET(A1); }
HLE(_onexit) { RET(A1); }
HLE(__clean_type_info_names_internal) { RET(0); }
/* CRT internal locks (_lock(n) / _unlock(n)); msvcr110 has 36 */
static OsMutex crt_locks[64];
static int crt_locks_init;
static OsMutex *crt_lock(uint32_t n)
{
    if (!crt_locks_init) { for (int i = 0; i < 64; i++) os_mutex_init(&crt_locks[i]); crt_locks_init = 1; }
    return &crt_locks[n & 63];
}
HLE(_lock) { os_mutex_lock(crt_lock((uint32_t)A1)); RET(0); }
HLE(_unlock) { os_mutex_unlock(crt_lock((uint32_t)A1)); RET(0); }
HLE(_amsg_exit) { xr_fatal(c, "msvcr110 _amsg_exit(%u)", (uint32_t)A1); }
void hle_msvcr_init(void) { crt_lock(0); }
HLE(__CppXcptFilter) { RET(0); }   /* EXCEPTION_CONTINUE_SEARCH */

const HleEntry hle_msvcr_table[] = {
    {"msvcr110.dll!_malloc_crt", hle__malloc_crt}, {"msvcr110.dll!_calloc_crt", hle__calloc_crt},
    {"msvcr110.dll!__dllonexit", hle___dllonexit}, {"msvcr110.dll!_onexit", hle__onexit},
    {"msvcr110.dll!__clean_type_info_names_internal", hle___clean_type_info_names_internal},
    {"msvcr110.dll!__CppXcptFilter", hle___CppXcptFilter},
    {"msvcr110.dll!_lock", hle__lock}, {"msvcr110.dll!_unlock", hle__unlock}, {"msvcr110.dll!_amsg_exit", hle__amsg_exit},
    {0, 0}};
