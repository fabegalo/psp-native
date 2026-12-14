#include "aot_abi.h"
#include "psprecomp/runtime.hpp"

static int install(void* runtime) noexcept {
    try {
        psprecomp::register_generated_functions(*static_cast<psprecomp::Runtime*>(runtime));
        return 0;
    } catch(...) { return -1; }
}
#ifdef _WIN32
#define PSP_EXPORT __declspec(dllexport)
#else
#define PSP_EXPORT __attribute__((visibility("default")))
#endif
extern "C" PSP_EXPORT const PspAotModuleV1* psp_aot_query(uint32_t abi) noexcept {
    static const PspAotModuleV1 module{sizeof(PspAotModuleV1),PSP_NATIVE_AOT_ABI,
        PSP_NATIVE_PRX_BASE,PSP_NATIVE_PRX_SHA,PSP_NATIVE_CORE_ID,install};
    return abi==module.abi?&module:nullptr;
}
