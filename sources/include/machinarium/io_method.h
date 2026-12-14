#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <string.h>
#include <strings.h>

#include <machinarium/build.h>
#include <machinarium/port.h>

#define MM_IO_METHOD_EPOLL_NAME "epoll"
#define MM_IO_METHOD_KQUEUE_NAME "kqueue"
#define MM_IO_METHOD_IO_URING_NAME "io_uring"

typedef enum {
	MM_IO_METHOD_EPOLL,
	MM_IO_METHOD_KQUEUE,
	MM_IO_METHOD_IO_URING,

#if defined(MM_OS_LINUX)
	MM_IO_METHOD_DEFAULT = MM_IO_METHOD_EPOLL,
#elif defined(MM_OS_DARWIN) || defined(MM_OS_BSD)
	MM_IO_METHOD_DEFAULT = MM_IO_METHOD_KQUEUE,
#else
#error "io method could not be recognized"
#endif

	MM_IO_METHOD_UNDEF,
} mm_io_method_t;

static inline int mm_io_method_available(mm_io_method_t method)
{
	switch (method) {
	case MM_IO_METHOD_DEFAULT:
		return 1;
#ifdef HAVE_IO_URING
	case MM_IO_METHOD_IO_URING:
		return 1;
#endif
	default:
		return 0;
	}
}

static inline const char *mm_io_method_name(mm_io_method_t method)
{
	switch (method) {
	case MM_IO_METHOD_EPOLL:
		return MM_IO_METHOD_EPOLL_NAME;
	case MM_IO_METHOD_KQUEUE:
		return MM_IO_METHOD_KQUEUE_NAME;
	case MM_IO_METHOD_IO_URING:
		return MM_IO_METHOD_IO_URING_NAME;
	default:
		return "<unknown>";
	}
}

static inline mm_io_method_t mm_io_method_parse(const char *name)
{
	mm_io_method_t method;

	if (name == NULL) {
		return MM_IO_METHOD_UNDEF;
	}

	if (strcasecmp(name, MM_IO_METHOD_EPOLL_NAME) == 0) {
		method = MM_IO_METHOD_EPOLL;
	} else if (strcasecmp(name, MM_IO_METHOD_KQUEUE_NAME) == 0) {
		method = MM_IO_METHOD_KQUEUE;
	} else if (strcasecmp(name, MM_IO_METHOD_IO_URING_NAME) == 0) {
		method = MM_IO_METHOD_IO_URING;
	} else {
		return MM_IO_METHOD_UNDEF;
	}

	return mm_io_method_available(method) ? method : MM_IO_METHOD_UNDEF;
}

static inline void mm_io_method_available_names(char *buf, size_t size)
{
	mm_io_method_t i;
	size_t len = 0;

	if (size == 0) {
		return;
	}
	buf[0] = '\0';
	for (i = MM_IO_METHOD_EPOLL; i < MM_IO_METHOD_UNDEF; i++) {
		const char *name;
		size_t name_len;

		if (!mm_io_method_available(i)) {
			continue;
		}

		name = mm_io_method_name(i);
		name_len = strlen(name) + (len ? 2 : 0);
		if (len + name_len + 1 > size) {
			break;
		}
		if (len) {
			buf[len++] = ',';
			buf[len++] = ' ';
		}
		strcpy(buf + len, name);
		len += strlen(name);
	}
}
