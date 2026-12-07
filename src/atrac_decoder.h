// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <stdint.h>
#if defined(_WIN32)
#if defined(PSP_ATRAC_BUILD)
#define PSP_ATRAC_API __declspec(dllexport)
#else
#define PSP_ATRAC_API __declspec(dllimport)
#endif
#else
#define PSP_ATRAC_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
// codec: 0=ATRAC3, 1=ATRAC3+. Output capacity is measured in samples per channel.
PSP_ATRAC_API void* psp_atrac_create(int codec,int channels,int block_bytes,const uint8_t* extra,int extra_bytes);
PSP_ATRAC_API int psp_atrac_decode(void* decoder,const uint8_t* frame,int frame_bytes,float* left,float* right,int capacity,int* samples);
PSP_ATRAC_API void psp_atrac_flush(void* decoder);
PSP_ATRAC_API void psp_atrac_destroy(void* decoder);
#ifdef __cplusplus
}
#endif
