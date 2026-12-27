
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <machinarium/machinarium.h>
#include <machinarium/fd.h>
#include <machinarium/event_mgr.h>
#include <machinarium/socket.h>
#include <machinarium/machine.h>

static void mm_eventmgr_on_read(mm_fd_t *handle)
{
	mm_eventmgr_t *mgr = handle->on_read_arg;

	uint64_t id;
	int rc;
#if defined(__linux__)
	rc = read(mgr->fd.fd, &id, sizeof(id));
	(void)rc;
	assert(rc == sizeof(id));
#else
	/* drain pipe completely */
	char buf[256];
	while ((rc = read(mgr->fd.fd, buf, sizeof(buf))) > 0) {
		if ((size_t)rc < sizeof(buf)) {
			break;
		}
	}
	(void)id;
#endif

	/* wakeup event waiters */
	mm_sleeplock_lock(&mgr->lock);

	if (!mgr->count_ready) {
		mm_sleeplock_unlock(&mgr->lock);
		return;
	}

	mm_list_t *i;
	mm_list_foreach (&mgr->list_ready, i) {
		mm_event_t *event;
		event = mm_container_of(i, mm_event_t, link);
		assert(event->state == MM_EVENT_READY);
		event->state = MM_EVENT_ACTIVE;
		mm_scheduler_wakeup(&mm_self->scheduler, event->call.coroutine);
	}
	mm_list_init(&mgr->list_ready);
	mgr->count_ready = 0;

	mm_sleeplock_unlock(&mgr->lock);
}

int mm_eventmgr_init(mm_eventmgr_t *mgr, mm_loop_t *loop)
{
	mm_sleeplock_init(&mgr->lock);

	mm_list_init(&mgr->list_ready);
	mm_list_init(&mgr->list_wait);
	mgr->count_ready = 0;
	mgr->count_wait = 0;

	memset(&mgr->fd, 0, sizeof(mgr->fd));
#if defined(__linux__)
	mgr->fd.fd = mm_socket_eventfd(0, NULL);
#else
	mgr->fd.fd = mm_socket_eventfd(0, &mgr->wakeup_fd);
#endif
	if (mgr->fd.fd == -1) {
		return -1;
	}
	int rc;

	rc = mm_loop_add_ro(loop, &mgr->fd, mm_eventmgr_on_read, mgr);
	if (rc == -1) {
		close(mgr->fd.fd);
#if !defined(__linux__)
		close(mgr->wakeup_fd);
#endif
		mgr->fd.fd = -1;
		return -1;
	}
	return 0;
}

void mm_eventmgr_free(mm_eventmgr_t *mgr, mm_loop_t *loop)
{
	if (mgr->fd.fd == -1) {
		return;
	}
	mm_loop_delete(loop, &mgr->fd);
	close(mgr->fd.fd);
#if !defined(__linux__)
	close(mgr->wakeup_fd);
#endif
	mgr->fd.fd = -1;
}

void mm_eventmgr_add(mm_eventmgr_t *mgr, mm_event_t *event)
{
	mm_list_init(&event->link);
	event->state = MM_EVENT_WAIT;
	event->event_mgr = mgr;

	/* add event to wait list */
	mm_sleeplock_lock(&mgr->lock);

	mm_list_append(&mgr->list_wait, &event->link);
	mgr->count_wait++;

	mm_sleeplock_unlock(&mgr->lock);
}

void mm_eventmgr_remove(mm_eventmgr_t *mgr, mm_event_t *event)
{
	mm_sleeplock_lock(&mgr->lock);

	/*
	 * The event is expected to be in WAIT state here: it was added
	 * via mm_eventmgr_add() and was neither waited upon nor signaled.
	 */
	assert(event->state == MM_EVENT_WAIT);

	mm_list_unlink(&event->link);
	mgr->count_wait--;
	event->state = MM_EVENT_NONE;

	mm_sleeplock_unlock(&mgr->lock);
}

int mm_eventmgr_wait(mm_eventmgr_t *mgr, mm_event_t *event, uint32_t time_ms)
{
	/* wait for event */
	mm_call(&event->call, MM_CALL_EVENT, time_ms);

	/* maybe remove from wait list */
	mm_sleeplock_lock(&mgr->lock);

	int complete = 0;
	switch (event->state) {
	case MM_EVENT_WAIT:
		mm_list_unlink(&event->link);
		mgr->count_wait--;
		break;
	case MM_EVENT_READY:
		mm_list_unlink(&event->link);
		mgr->count_ready--;
		break;
	case MM_EVENT_ACTIVE:
		complete = 1;
		break;
	case MM_EVENT_NONE:
		assert(0);
		break;
	}
	event->state = MM_EVENT_NONE;

	mm_sleeplock_unlock(&mgr->lock);
	return complete;
}

int mm_eventmgr_signal(mm_event_t *event)
{
	mm_eventmgr_t *mgr = event->event_mgr;

	mm_sleeplock_lock(&mgr->lock);

	/*
	 * NONE: the event is not registered, nothing to signal.
	 * ACTIVE: the waiter is already runnable on this machine.
	 * READY: the event is already queued for dispatch on the event
	 *        loop of the waiter machine, and the wakeup write was
	 *        initiated by the first signaler. This happens when
	 *        several wait lists shared by one waiter are signalled
	 *        concurrently, e.g. by mm_wait_list_waitv() or mm_wait_list_select2().
	 */
	if (event->state == MM_EVENT_NONE || event->state == MM_EVENT_ACTIVE ||
	    event->state == MM_EVENT_READY) {
		mm_sleeplock_unlock(&mgr->lock);
		return 0;
	}
	assert(event->state == MM_EVENT_WAIT);
	mm_list_unlink(&event->link);
	mgr->count_wait--;

	if (mm_self != NULL && mgr == &mm_self->event_mgr) {
		/*
		 * same machine: wake the coroutine directly, the
		 * eventfd round trip is not needed - this thread runs
		 * the scheduler before it can sleep in the poll, and
		 * the waiter resumes with the event active
		 */
		event->state = MM_EVENT_ACTIVE;
		mm_scheduler_wakeup(&mm_self->scheduler, event->call.coroutine);
		mm_sleeplock_unlock(&mgr->lock);
		return 0;
	}

	int fd = 0;
	if (mgr->count_ready == 0) {
		fd = mm_eventmgr_wakeup_fd(mgr);
	}
	event->state = MM_EVENT_READY;
	mm_list_append(&mgr->list_ready, &event->link);
	mgr->count_ready++;

	mm_sleeplock_unlock(&mgr->lock);
	return fd;
}

void mm_eventmgr_wakeup(int fd)
{
	uint64_t id = 1;
	int rc;
	rc = write(fd, &id, sizeof(id));
	(void)rc;
	assert(rc == sizeof(id));
}
