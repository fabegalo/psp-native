// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <cstdlib>

// FFmpeg compatibility definitions required by the separately licensed decoder.
#if defined(_MSC_VER)
#define DECLARE_ALIGNED(n,t,v) __declspec(align(n)) t v
#define av_restrict __restrict
#else
#define DECLARE_ALIGNED(n,t,v) t __attribute__((aligned(n))) v
#define av_restrict __restrict__
#endif
#define av_alias
#define av_unused
#define AV_HAVE_FAST_UNALIGNED 0
#define AV_INPUT_BUFFER_PADDING_SIZE 64
#define av_assert0(c) do { if (!(c)) throw std::runtime_error("ATRAC internal invariant failed: " #c); } while (false)
#define av_assert1(c) av_assert0(c)
#define av_assert2(c) av_assert0(c)
#define avpriv_report_missing_feature(context,...) av_log(16, __VA_ARGS__)
#define AVERROR(e) (-(e))
#define AVERROR_INVALIDDATA (-0x41444e49)
#define AVERROR_PATCHWELCOME (-0x45574150)
#define AV_LOG_ERROR 16
#define AV_LOG_WARNING 24
#define AV_LOG_INFO 32
#define AV_LOG_VERBOSE 40
#define AV_LOG_DEBUG 48
#define AV_LOG_TRACE 56
#define FFABS(a) ((a)<0 ? -(a) : (a))
#define FFMIN(a,b) ((a)<(b) ? (a) : (b))
#define FFMAX(a,b) ((a)>(b) ? (a) : (b))
#define FFSWAP(t,a,b) do {t temporary=(a); (a)=(b); (b)=temporary;} while(false)
#define FF_ARRAY_ELEMS(a) (sizeof(a)/sizeof((a)[0]))
inline std::uint32_t atrac_swap32(std::uint32_t v) {
    return (v>>24) | ((v>>8)&0xff00) | ((v<<8)&0xff0000) | (v<<24);
}
#define av_be2ne32(v) atrac_swap32(v)
void av_log(int level,const char* format,...);
