/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <pool.h>
#include <tests/odyssey_test.h>

void odyssey_test_pool_smart_discard(void)
{
	od_rule_pool_t a = {
		.pool_type = OD_RULE_POOL_TRANSACTION,
		.reserve_prepared_statement = 1,
	};
	od_rule_pool_t b = a;

	test(od_rule_pool_compare(&a, &b));
	b.smart_discard = 1;
	test(!od_rule_pool_compare(&a, &b));
	test(!od_rule_pool_compare(&b, &a));
	a.smart_discard = 1;
	test(od_rule_pool_compare(&a, &b));
}
