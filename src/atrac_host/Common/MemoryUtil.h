// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdlib>
#ifdef _WIN32
#include <malloc.h>
inline void* AllocateAlignedMemory(std::size_t size,std::size_t alignment) {return _aligned_malloc(size,alignment);}
inline void FreeAlignedMemory(void* memory) {_aligned_free(memory);}
#else
inline void* AllocateAlignedMemory(std::size_t size,std::size_t alignment) {
    void* result=nullptr;return posix_memalign(&result,alignment,size)==0 ? result : nullptr;
}
inline void FreeAlignedMemory(void* memory) {std::free(memory);}
#endif
