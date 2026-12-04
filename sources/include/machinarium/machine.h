#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <stdatomic.h>
#include <stdint.h>

#include <machinarium/build.h>
#include <machinarium/machinarium.h>
#include <machinarium/coroutine.h>
#include <machinarium/scheduler.h>
#include <machinarium/thread.h>
#include <machinarium/signal_mgr.h>
#include <machinarium/event_mgr.h>
#include <machinarium/coroutine_cache.h>
#include <machinarium/msg_cache.h>
#include <machinarium/loop.h>
#include <machinarium/list.h>
#include <machinarium/wait_flag.h>

#define MM_MACHINE_MAX_ATEXIT 8

typedef struct {
	void (*fptr)(void *arg);
	void *arg;
} mm_machine_atexit_entry_t;

typedef struct mm_machine mm_machine_t;

struct mm_machine {
	atomic_int online;
	uint64_t id;
	char *name;
	machine_coroutine_t main;
	void *main_arg;
	mm_thread_t thread;
	void *thread_global_private;
	void (*global_dtor)(void *gl);
	mm_scheduler_t scheduler;
	mm_signalmgr_t signal_mgr;
	mm_eventmgr_t event_mgr;
	mm_msgcache_t msg_cache;
	mm_coroutine_cache_t general_coroutine_cache;
	mm_coroutine_cache_t system_coroutine_cache;
	mm_loop_t loop;
	mm_list_t link;
	mm_machine_atexit_entry_t atexit[MM_MACHINE_MAX_ATEXIT];
	size_t natexit;
	mm_wait_flag_t *join_flag;
	struct mm_tls_ctx *server_tls_ctx;
	struct mm_tls_ctx *client_tls_ctx;
#ifdef MM_MEM_PROF
	uint64_t allocated_bytes;
	uint64_t freed_bytes;
#endif
};

extern __thread mm_machine_t *mm_self;

static inline void mm_errno_set(int value)
{
	mm_scheduler_current(&mm_self->scheduler)->errno_ = value;
}

static inline int mm_errno_get(void)
{
	return mm_scheduler_current(&mm_self->scheduler)->errno_;
}

void mm_machine_atexit(void (*fun)(void *), void *arg);

#ifdef HAVE_IO_URING
int64_t mm_machine_create_uring(char *name, machine_coroutine_t function,
				void *arg);
#endif

int machine_wait_nb(uint64_t machine_id);

void machine_set_global_dtor(void (*dtor)(void *gl));
