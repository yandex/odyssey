/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <soft_oom.h>
#include <tests/odyssey_test.h>

static void check(char *meminfo, int64_t expected_mem_available,
		  int64_t expected_mem_total)
{
	int64_t mem_available, mem_total;

	od_soft_oom_get_system_memory_consumption_from_meminfo(
		meminfo, &mem_available, &mem_total);

	test(mem_available == expected_mem_available);
	test(mem_total == expected_mem_total);
}

static void test_usual(void)
{
	char meminfo[] = "MemTotal:        6052628 kB\n"
			 "MemFree:         4977920 kB\n"
			 "MemAvailable:    5704804 kB\n"
			 "Buffers:           63688 kB\n"
			 "Cached:           789024 kB\n"
			 "SwapCached:            0 kB\n"
			 "Active:           654288 kB\n"
			 "Inactive:         294288 kB\n"
			 "Active(anon):      96612 kB\n"
			 "Inactive(anon):        0 kB\n"
			 "Active(file):     557676 kB\n"
			 "Inactive(file):   294288 kB\n"
			 "Unevictable:           0 kB\n"
			 "Mlocked:               0 kB\n"
			 "SwapTotal:             0 kB\n"
			 "SwapFree:              0 kB\n"
			 "Zswap:                 0 kB\n"
			 "Zswapped:              0 kB\n"
			 "Dirty:                12 kB\n"
			 "Writeback:             0 kB\n"
			 "AnonPages:         95880 kB\n"
			 "Mapped:           152956 kB\n"
			 "Shmem:               732 kB\n"
			 "KReclaimable:      27124 kB\n"
			 "Slab:              72036 kB\n"
			 "SReclaimable:      27124 kB\n"
			 "SUnreclaim:        44912 kB\n"
			 "KernelStack:        2300 kB\n"
			 "ShadowCallStack:     576 kB\n"
			 "PageTables:         2412 kB\n"
			 "SecPageTables:         0 kB\n"
			 "NFS_Unstable:          0 kB\n"
			 "Bounce:                0 kB\n"
			 "WritebackTmp:          0 kB\n"
			 "CommitLimit:     3026312 kB\n"
			 "Committed_AS:     778660 kB\n"
			 "VmallocTotal:   133141626880 kB\n"
			 "VmallocUsed:        7564 kB\n"
			 "VmallocChunk:          0 kB\n"
			 "Percpu:              832 kB\n"
			 "HardwareCorrupted:     0 kB\n"
			 "AnonHugePages:         0 kB\n"
			 "ShmemHugePages:        0 kB\n"
			 "ShmemPmdMapped:        0 kB\n"
			 "FileHugePages:         0 kB\n"
			 "FilePmdMapped:         0 kB\n"
			 "CmaTotal:          32768 kB\n"
			 "CmaFree:           29696 kB\n"
			 "HugePages_Total:       0\n"
			 "HugePages_Free:        0\n"
			 "HugePages_Rsvd:        0\n"
			 "HugePages_Surp:        0\n"
			 "Hugepagesize:       2048 kB\n"
			 "Hugetlb:               0 kB\n";

	check(meminfo, 5841719296LL, 6197891072LL);
}

static void test_equality(void)
{
	char meminfo[] = "MemTotal:        366820906 kB\n"
			 "MemFree:         143430131 kB\n"
			 "MemAvailable:    366820906 kB\n";

	int64_t bytes = 375624607744LL;

	check(meminfo, bytes, bytes);
}

static void test_available_more_total(void)
{
	char meminfo[] = "MemTotal:        246332760 kB\n"
			 "MemFree:         366820906 kB\n"
			 "MemAvailable:    629889926 kB\n";

	check(meminfo, 645007284224LL, 252244746240LL);
}

static void test_empty(void)
{
	char meminfo[] = "";

	check(meminfo, 0, 0);
}

static void test_large_values(void)
{
	char meminfo[] = "MemTotal:        772924930726 kB\n"
			 "MemFree:         471125620524 kB\n"
			 "MemAvailable:    489460279738 kB\n";

	check(meminfo, 501207326451712LL, 791475129063424LL);
}

static void psi_check(char *buf, double expected_full_avg10)
{
	double full_avg10 = -1;

	od_soft_oom_get_psi_memory_pressure_from_buffer(buf, &full_avg10);

	test(full_avg10 == expected_full_avg10);
}

static void test_psi_usual(void)
{
	char psi[] = "some avg10=0.22 avg60=0.17 avg300=1.11 total=58761459\n"
		     "full avg10=0.00 avg60=0.03 avg300=0.05 total=58464525\n";

	psi_check(psi, 0.0);
}

static void test_psi_pressure(void)
{
	char psi[] =
		"some avg10=45.31 avg60=20.17 avg300=1.11 total=58761459\n"
		"full avg10=33.27 avg60=10.03 avg300=0.05 total=58464525\n";

	psi_check(psi, 33.27);
}

static void test_psi_missing_full_line(void)
{
	char psi[] =
		"some avg10=45.31 avg60=20.17 avg300=1.11 total=58761459\n";

	psi_check(psi, 0.0);
}

static void test_psi_empty(void)
{
	char psi[] = "";

	psi_check(psi, 0.0);
}

static void test_psi_no_trailing_newline(void)
{
	char psi[] = "some avg10=1.00 avg60=0.00 avg300=0.00 total=1\n"
		     "full avg10=12.5 avg60=0.00 avg300=0.00 total=2";

	psi_check(psi, 12.5);
}

static void test_pgscan_usual(void)
{
	char vmstat[] = "nr_free_pages 2929244\n"
			"pgscan_kswapd 123456\n"
			"pgscan_direct 789\n"
			"pgscan_khugepaged 12\n"
			"pgsteal_kswapd 100000\n"
			"pgsteal_direct 500\n";

	uint64_t pgscan = 0;

	od_soft_oom_get_pgscan_from_buffer(vmstat, &pgscan);

	test(pgscan == 123456 + 789 + 12);
}

static void test_pgscan_empty(void)
{
	char vmstat[] = "";

	uint64_t pgscan = 777;

	od_soft_oom_get_pgscan_from_buffer(vmstat, &pgscan);

	test(pgscan == 0);
}

static void test_pgscan_no_trailing_newline(void)
{
	char vmstat[] = "pgscan_kswapd 42";

	uint64_t pgscan = 0;

	od_soft_oom_get_pgscan_from_buffer(vmstat, &pgscan);

	test(pgscan == 42);
}

static void io_check(char *buf, double expected_full_avg10)
{
	double full_avg10 = -1;

	od_soft_oom_get_io_pressure_from_buffer(buf, &full_avg10);

	test(full_avg10 == expected_full_avg10);
}

static void test_io_usual(void)
{
	char psi[] = "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
		     "full avg10=57.85 avg60=30.11 avg300=10.05 total=12345\n";

	io_check(psi, 57.85);
}

static void test_io_missing_full_line(void)
{
	char psi[] = "some avg10=9.99 avg60=0.00 avg300=0.00 total=0\n";

	io_check(psi, 0.0);
}

static void test_io_empty(void)
{
	char psi[] = "";

	io_check(psi, 0.0);
}

static void stat_check(char *buf, uint64_t expected_cpu_time)
{
	uint64_t cpu_time = 777;

	od_soft_oom_get_cpu_time_from_stat_buffer(buf, &cpu_time);

	test(cpu_time == expected_cpu_time);
}

static void test_stat_usual(void)
{
	/* pid (comm) state ppid pgrp session tty_nr tpgid flags minflt
	 * cminflt majflt cmajflt utime stime ... */
	char stat[] = "58 (kswapd0) S 2 0 0 0 -1 69238880 0 0 0 0 "
		      "12345 678 0 0 25 0 0 0 0 0 0 0 0 0 0 0 0 0\n";

	stat_check(stat, 12345 + 678);
}

static void test_stat_comm_with_spaces(void)
{
	char stat[] = "91 (kswap d 1) S 2 0 0 0 -1 69238880 0 0 0 0 "
		      "10 20 0 0 25 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n";

	stat_check(stat, 30);
}

static void test_stat_empty(void)
{
	char stat[] = "";

	stat_check(stat, 0);
}

static void test_stat_garbage(void)
{
	char stat[] = "garbage data here\n";

	stat_check(stat, 0);
}

void odyssey_test_soft_oom(void)
{
	test_usual();
	test_equality();
	test_available_more_total();
	test_empty();
	test_large_values();
	test_psi_usual();
	test_psi_pressure();
	test_psi_missing_full_line();
	test_psi_empty();
	test_psi_no_trailing_newline();
	test_pgscan_usual();
	test_pgscan_empty();
	test_pgscan_no_trailing_newline();
	test_io_usual();
	test_io_missing_full_line();
	test_io_empty();
	test_stat_usual();
	test_stat_comm_with_spaces();
	test_stat_empty();
	test_stat_garbage();
}
