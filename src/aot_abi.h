#pragma once
#include <stdint.h>

// Only this C descriptor crosses the discovery boundary. Generated C++ code
// additionally requires the exact core/compiler fingerprint before activation.
#define PSP_NATIVE_AOT_ABI 1u
typedef struct PspAotModuleV1 {
    uint32_t size;
    uint32_t abi;
    uint32_t load_base;
    char source_sha256[65];
    char core_id[65];
    int (*install)(void *runtime);
} PspAotModuleV1;
typedef const PspAotModuleV1 *(*PspAotQuery)(uint32_t abi);
