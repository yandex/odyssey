#include <odyssey.h>

#include <rules.h>
#include <tests/odyssey_test.h>

static void test_spiffe_id_syntax(void)
{
	const char *valid[] = {
		"spiffe://td",
		"spiffe://td/ns/a/sa/b",
		"spiffe://td-1.example_2/ns/a.b/sa/c-d_e",
	};
	const char *invalid[] = {
		"spiffe://td/",	     "spiffe://td//x",
		"spiffe://td/./x",   "spiffe://td/../x",
		"spiffe://td/x?y",   "spiffe://td/x#z",
		"spiffe://td:443/x", "spiffe://u@td/x",
		"SPIFFE://td/x",     "spiffe://",
		"spiffe:///x",	     "spiffe://TD/x",
		"https://td/x",	     "",
	};

	for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
		test(od_rules_spiffe_id_valid(valid[i]) == 1);
	}
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		test(od_rules_spiffe_id_valid(invalid[i]) == 0);
	}
	test(od_rules_spiffe_id_valid(NULL) == 0);
}

static od_rule_t *test_spiffe_rule_add(od_rules_t *rules, const char *user)
{
	od_address_range_t address_range = od_address_range_create_default();
	od_rule_t *rule =
		od_rules_add_new_rule(rules, "db", 0, user, 0, &address_range,
				      OD_RULE_CONN_TYPE_DEFAULT, 0);
	od_address_range_destroy(&address_range);
	test(rule != NULL);

	rule->auth = od_strdup("cert");
	test(rule->auth != NULL);
	rule->auth_mode = OD_RULE_AUTH_CERT;
	rule->storage_name = od_strdup("postgres_server");
	test(rule->storage_name != NULL);

	return rule;
}

static od_rule_auth_spiffe_id_t *test_spiffe_id_add(od_rule_t *rule,
						    const char *spiffe_id)
{
	od_rule_auth_spiffe_id_t *auth = od_rules_auth_spiffe_id_add(rule);
	test(auth != NULL);
	auth->spiffe_id = od_strdup(spiffe_id);
	test(auth->spiffe_id != NULL);
	return auth;
}

static void test_spiffe_rule_compare(void)
{
	od_rules_t rules;
	od_rules_init(&rules);

	od_rule_t *a = test_spiffe_rule_add(&rules, "user_a");
	od_rule_t *b = test_spiffe_rule_add(&rules, "user_b");
	test_spiffe_id_add(a, "spiffe://td/ns/a/sa/x");
	test_spiffe_id_add(b, "spiffe://td/ns/a/sa/x");
	test(od_rules_rule_compare(a, b) == 1);

	/* same rule, different spiffe id value */
	od_rule_t *c = test_spiffe_rule_add(&rules, "user_c");
	test_spiffe_id_add(c, "spiffe://td/ns/a/sa/y");
	test(od_rules_rule_compare(a, c) == 0);

	/* extra spiffe id in one rule */
	od_rule_t *d = test_spiffe_rule_add(&rules, "user_d");
	test_spiffe_id_add(d, "spiffe://td/ns/a/sa/x");
	test_spiffe_id_add(d, "spiffe://td/ns/a/sa/y");
	test(od_rules_rule_compare(a, d) == 0);

	/* case-sensitive match */
	od_rule_t *e = test_spiffe_rule_add(&rules, "user_e");
	test_spiffe_id_add(e, "spiffe://td/ns/A/sa/x");
	test(od_rules_rule_compare(a, e) == 0);

	od_rules_free(&rules);
}

void odyssey_test_spiffe(void)
{
	test_spiffe_id_syntax();
	test_spiffe_rule_compare();
}
