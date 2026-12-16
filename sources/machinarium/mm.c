
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <machinarium/machinarium.h>
#include <machinarium/mm.h>
#include <machinarium/io_method.h>
#include <machinarium/tls.h>
#include <machinarium/uring.h>

#if defined(MM_OS_LINUX)
#include <machinarium/epoll.h>
#define MM_DEFAULT_POLL_IF mm_epoll_if
#elif defined(MM_OS_DARWIN) || defined(MM_OS_BSD)
#include <machinarium/kqueue.h>
#define MM_DEFAULT_POLL_IF mm_kqueue_if
#endif

#ifdef HAVE_IO_URING
#include <machinarium/uring_loop.h>
#endif

static int machinarium_stack_size = 0;
static int machinarium_system_stack_size = 0;
static int machinarium_pool_size = 0;
static mm_io_method_t machinarium_io_method = MM_IO_METHOD_DEFAULT;
static int machinarium_io_uring_queue_depth = MM_IO_URING_QUEUE_DEPTH_DEFAULT;
static int machinarium_coroutine_cache_size = 0;
static int machinarium_msg_cache_gc_size = 0;
static int machinarium_msg_cache_gc_count = 0;
static int machinarium_initialized = 0;
static int machinarium_dns_ttl_ms = -1;
mm_t machinarium;

static inline size_t machinarium_page_size(void)
{
	return sysconf(_SC_PAGESIZE);
}

MACHINE_API void machinarium_set_stack_size(int size)
{
	machinarium_stack_size = size;
}

MACHINE_API void machinarium_set_system_stack_size(int size)
{
	machinarium_system_stack_size = size;
}

MACHINE_API void machinarium_set_pool_size(int size)
{
	machinarium_pool_size = size;
}

MACHINE_API int machinarium_set_io_method(mm_io_method_t method)
{
	if (!mm_io_method_available(method)) {
		return -1;
	}
	machinarium_io_method = method;
	return 0;
}

MACHINE_API int machinarium_set_io_uring_queue_depth(int depth)
{
	if (depth < 1 || depth > MM_IO_URING_QUEUE_DEPTH_MAX) {
		return -1;
	}
	machinarium_io_uring_queue_depth = depth;
	return 0;
}

MACHINE_API void machinarium_set_coroutine_cache_size(int size)
{
	machinarium_coroutine_cache_size = size;
}

MACHINE_API void machinarium_set_msg_cache_gc_size(int size)
{
	machinarium_msg_cache_gc_size = size;
}

MACHINE_API void machinarium_set_msg_cache_gc_count(int count)
{
	machinarium_msg_cache_gc_count = count;
}

MACHINE_API void machinarium_set_dns_ttl_ms(int ttl_ms)
{
	machinarium_dns_ttl_ms = ttl_ms;
}

MACHINE_API int machinarium_init(void)
{
	if (machinarium_initialized) {
		return -1;
	}

	if (machinarium_stack_size <= 0) {
		machinarium_stack_size = 4;
	}

	if (machinarium_system_stack_size <= 0) {
		machinarium_system_stack_size = 32;
	}

	if (machinarium_pool_size == 0) {
		machinarium_pool_size = 1;
	}

	if (machinarium_dns_ttl_ms < 0) {
		machinarium_dns_ttl_ms = 30 * 1000;
	}

	machinarium.config.page_size = machinarium_page_size();
	machinarium.config.stack_size = machinarium_stack_size;
	machinarium.config.system_stack_size = machinarium_system_stack_size;
	machinarium.config.pool_size = machinarium_pool_size;
	machinarium.config.io_method = machinarium_io_method;
	machinarium.config.io_uring_queue_depth =
		machinarium_io_uring_queue_depth;
	machinarium.config.poll_if = &MM_DEFAULT_POLL_IF;
#ifdef HAVE_IO_URING
	if (machinarium_io_method == MM_IO_METHOD_IO_URING) {
		machinarium.config.poll_if = &mm_uring_if;
	}
#endif
	mm_pollif_t *poll_if = machinarium.config.poll_if;
	if (poll_if->create == NULL || poll_if->free == NULL ||
	    poll_if->shutdown == NULL || poll_if->step == NULL ||
	    poll_if->add == NULL || poll_if->del == NULL) {
		errno = ENOSYS;
		return -1;
	}
	machinarium.config.coroutine_cache_size =
		machinarium_coroutine_cache_size;
	machinarium.config.msg_cache_gc_size = machinarium_msg_cache_gc_size;
	machinarium.config.msg_cache_gc_count = machinarium_msg_cache_gc_count;
	machinarium.config.dns_ttl_ms = machinarium_dns_ttl_ms;

	if (mm_tls_engine_init() == -1) {
		mm_tls_engine_free();
		return -1;
	}
	mm_machinemgr_init(&machinarium.machine_mgr);
	mm_taskmgr_init(&machinarium.task_mgr);
	mm_taskmgr_start(&machinarium.task_mgr, machinarium.config.pool_size,
			 machinarium.config.dns_ttl_ms);
	machinarium_initialized = 1;
	return 0;
}

MACHINE_API void machinarium_free(void)
{
	if (!machinarium_initialized) {
		return;
	}
	mm_taskmgr_stop(&machinarium.task_mgr);
	mm_machinemgr_free(&machinarium.machine_mgr);
	mm_tls_engine_free();
	machinarium_initialized = 0;
}
