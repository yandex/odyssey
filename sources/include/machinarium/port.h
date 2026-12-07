
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 *
 * portability helpers: compiler and platform specific bits that do not
 * deserve a separate header
 */

#pragma once

#include <assert.h>
#include <stdint.h>

#if defined(__linux__)
#define MM_OS_LINUX 1
#elif defined(__APPLE__)
#define MM_OS_DARWIN 1
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || \
	defined(__DragonFly__)
#define MM_OS_BSD 1
#else
#error "machinarium: unsupported target OS"
#endif

/*
 * Index of the least significant set bit, undefined for zero input.
 */
static inline int mm_ctz64(uint64_t bits)
{
	assert(bits != 0);

#if defined(__GNUC__) || defined(__clang__)
	return __builtin_ctzll(bits);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
	unsigned long index;

	_BitScanForward64(&index, bits);
	return (int)index;
#else
	int index = 0;

	while ((bits & 1) == 0) {
		bits >>= 1;
		index++;
	}
	return index;
#endif
}
