
#include <machinarium/machinarium.h>
#include <machinarium/mm.h>
#include <tests/odyssey_test.h>
#include <unistd.h>

void machinarium_test_config(void)
{
	machinarium_set_pool_size(1);
	test(machinarium_init() == 0);
	test(machinarium.config.io_uring_queue_depth == 32);
	test(machinarium_init() == -1);
	machinarium_free();

	test(machinarium_set_io_uring_queue_depth(64) == 0);
	test(machinarium_set_io_uring_queue_depth(0) == -1);
	test(machinarium_set_io_uring_queue_depth(32769) == -1);
	test(machinarium_init() == 0);
	test(machinarium.config.io_uring_queue_depth == 64);
	machinarium_free();
	test(machinarium_set_io_uring_queue_depth(32) == 0);
}
