#include <odyssey.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <hba.h>
#include <hba_rule.h>
#include <logger.h>
#include <od_memory.h>
#include <pid.h>

#include <tests/odyssey_test.h>

void test_od_hba_reader_prefix(sa_family_t net, char *prefix, char *value)
{
	od_hba_rule_t *hba = NULL;
	char buffer[INET6_ADDRSTRLEN];
	hba = od_hba_rule_create();
	hba->address_range.addr.ss_family = net;
	test(od_address_range_read_prefix(&hba->address_range, prefix) == 0);
	if (net == AF_INET) {
		struct sockaddr_in *addr =
			(struct sockaddr_in *)&hba->address_range.mask;
		inet_ntop(net, &addr->sin_addr, buffer, sizeof(buffer));
	} else {
		struct sockaddr_in6 *addr =
			(struct sockaddr_in6 *)&hba->address_range.mask;
		inet_ntop(net, &addr->sin6_addr, buffer, sizeof(buffer));
	}
	test(memcmp(value, buffer, strlen(buffer)) == 0);
	od_hba_rule_free(hba);
}

static void test_od_hba_add_long_names(od_hba_rule_name_t *name)
{
	for (int i = 0; i < 20; i++) {
		od_hba_rule_name_item_t *item = od_hba_rule_name_item_add(name);
		test(item != NULL);
		item->value =
			od_strdup("long_name_xxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
		test(item->value != NULL);
	}
}

/* the names of a rule do not have to fit into the print buffers */
static void test_od_hba_rules_print_long_names(void)
{
	od_pid_t pid;
	od_logger_t logger;
	memset(&logger, 0, sizeof(logger));
	od_pid_init(&pid);
	od_logger_init(&logger, &pid);
	logger.log_stdout = 0;

	od_hba_t hba;
	od_hba_init(&hba);

	od_hba_rule_t *rule = od_hba_rule_create();
	test(rule != NULL);
	rule->connection_type = OD_CONFIG_HBA_HOST;
	test_od_hba_add_long_names(&rule->database);
	test_od_hba_add_long_names(&rule->user);
	od_hba_rules_add(&hba.rules, rule);

	od_hba_rules_print(&hba, &logger);

	od_hba_free(&hba);
}

void odyssey_test_hba(void)
{
	test_od_hba_rules_print_long_names();
	test_od_hba_reader_prefix(AF_INET, "31", "255.255.255.254");
	test_od_hba_reader_prefix(AF_INET, "24", "255.255.255.0");
	test_od_hba_reader_prefix(AF_INET, "12", "255.240.0.0");
	test_od_hba_reader_prefix(AF_INET, "7", "254.0.0.0");
	test_od_hba_reader_prefix(AF_INET6, "10", "ffc0::");
	test_od_hba_reader_prefix(AF_INET6, "120",
				  "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ff00");
}
