#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <machinarium/io_method.h>
#include <machinarium/machine_mgr.h>
#include <machinarium/task_mgr.h>

typedef struct mm_config mm_config_t;
typedef struct mm mm_t;

struct mm_config {
	int page_size;
	int stack_size;
	int system_stack_size;
	int pool_size;
	mm_io_method_t io_method;
	int io_uring_queue_depth;
	mm_pollif_t *poll_if;
	int coroutine_cache_size;
	int msg_cache_gc_size;
	int msg_cache_gc_count;
	uint64_t dns_ttl_ms;
};

struct mm {
	mm_config_t config;
	mm_machinemgr_t machine_mgr;
	mm_taskmgr_t task_mgr;
};

extern mm_t machinarium;
