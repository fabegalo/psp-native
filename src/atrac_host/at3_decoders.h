// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdint>
struct ATRAC3Context;
struct ATRAC3PContext;
#define ATRAC3_ERROR_JOINT_STEREO_MARKER (-0x183)
ATRAC3Context* atrac3_alloc(int,int*,const std::uint8_t*,int);
void atrac3_free(ATRAC3Context*);
void atrac3_flush_buffers(ATRAC3Context*);
int atrac3_decode_frame(ATRAC3Context*,float*[2],int*,const std::uint8_t*,int);
ATRAC3PContext* atrac3p_alloc(int,int*);
void atrac3p_free(ATRAC3PContext*);
void atrac3p_flush_buffers(ATRAC3PContext*);
int atrac3p_decode_frame(ATRAC3PContext*,float*[2],int*,const std::uint8_t*,int);
