// SPDX-License-Identifier: GPL-2.0-only
/*
 * KUnit tests for Erhai 9 V fixed-PD VBUS-reset back-off (erhai_pd_backoff.h).
 *
 * Replays the timing from yzddmr6/onepluspad-2pro-macos issue #785 (commit
 * 5150f923): a PD monitor drops VBUS ~750 ms after each 9 V request and
 * restores it 1100 ms later (within the 1925 ms USB PD hard-reset window).
 */
#include <kunit/test.h>
#include <linux/ktime.h>

#include "erhai_pd_backoff.h"

/*
 * Monitor cuts VBUS 750 ms after each 9 V request and returns 1100 ms later
 * (<= 1925 ms). Back-off holds at 5 V for 15 s, 30 s, ..., 480 s, then clears
 * on a genuine unplug (> 1925 ms).
 */
static void erhai_pd_reset_backoff_replay_785(struct kunit *test)
{
	static const unsigned int expected_ms[] = {
		15000, 30000, 60000, 120000, 240000, 480000, 480000
	};
	struct erhai_pd_backoff b = {};
	unsigned int i, wait_ms;
	s64 t = 0;

	for (i = 0; i < ARRAY_SIZE(expected_ms); i++) {
		/* 9 V requested at t; monitor cuts VBUS 750 ms later in PD_WAIT. */
		t += 750;
		KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(t)),
				expected_ms[i]);

		/* Repeated offline / detach polls must not double-count or shift lost_at. */
		KUNIT_EXPECT_EQ(test,
				erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(t + 500)), 0U);

		/* Monitor returns 1100 ms after drop (<= 1925 ms): keep back-off. */
		t += 1100;
		erhai_pd_backoff_on_online(&b, ms_to_ktime(t));
		KUNIT_EXPECT_TRUE(test, b.active);
		wait_ms = erhai_pd_backoff_wait_ms(&b, ms_to_ktime(t), 30000);
		KUNIT_EXPECT_GT(test, wait_ms, 0U);

		/* Still held at 5 V just before back-off expires. */
		wait_ms = erhai_pd_backoff_wait_ms(&b,
						   ms_to_ktime(t - 1100 + expected_ms[i] - 100),
						   30000);
		KUNIT_EXPECT_GT(test, wait_ms, 0U);

		/* At expiry, release back-off while keeping backoff_ms for next doubling. */
		t = t - 1100 + expected_ms[i];
		wait_ms = erhai_pd_backoff_wait_ms(&b, ms_to_ktime(t), 30000);
		KUNIT_EXPECT_EQ(test, wait_ms, 0U);
		KUNIT_EXPECT_FALSE(test, b.active);
		KUNIT_EXPECT_EQ(test, b.backoff_ms, expected_ms[i]);
	}

	/* Genuine unplug (> 1925 ms, e.g. 3000 ms) clears back-off for a new source. */
	t += 750;
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(t)), 480000U);
	t += 3000;
	erhai_pd_backoff_on_online(&b, ms_to_ktime(t));
	KUNIT_EXPECT_FALSE(test, b.active);
	KUNIT_EXPECT_EQ(test, b.backoff_ms, 0U);
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_wait_ms(&b, ms_to_ktime(t), 30000), 0U);
}

/*
 * Exact 1925 ms boundary is inclusive (preserved), 1926 ms clears, PD_ACTIVE
 * clear resets all state including lost, and detach-while-online followed by
 * offline does not double-count.
 */
static void erhai_pd_reset_backoff_boundaries(struct kunit *test)
{
	struct erhai_pd_backoff b = {};

	/* Return at exactly 1925 ms preserves back-off. */
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(1000)), 15000U);
	erhai_pd_backoff_on_online(&b, ms_to_ktime(1000 + ERHAI_PD_SOURCE_RESET_MS));
	KUNIT_EXPECT_TRUE(test, b.active);
	KUNIT_EXPECT_GT(test,
			erhai_pd_backoff_wait_ms(&b, ms_to_ktime(1000 + ERHAI_PD_SOURCE_RESET_MS),
						 30000),
			0U);

	/* Return at 1926 ms (> 1925 ms) clears back-off. */
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, false, ms_to_ktime(3000)), 0U);
	erhai_pd_backoff_on_online(&b, ms_to_ktime(3000 + ERHAI_PD_SOURCE_RESET_MS + 1));
	KUNIT_EXPECT_FALSE(test, b.active);
	KUNIT_EXPECT_EQ(test, b.backoff_ms, 0U);

	/* Successful 9 V rise clears back-off; later brief unplug does not back off. */
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(5000)), 15000U);
	erhai_pd_backoff_clear(&b);
	KUNIT_EXPECT_FALSE(test, b.lost);
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, false, ms_to_ktime(6000)), 0U);
	erhai_pd_backoff_on_online(&b, ms_to_ktime(7100));
	KUNIT_EXPECT_EQ(test, b.backoff_ms, 0U);
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_wait_ms(&b, ms_to_ktime(7100), 30000), 0U);

	/* PD_EVENT_DETACH while online=1 followed by online=0 50 ms later: single 15 s step. */
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, true, ms_to_ktime(10000)), 15000U);
	erhai_pd_backoff_on_online(&b, ms_to_ktime(10000));
	KUNIT_EXPECT_EQ(test, b.backoff_ms, 15000U);
	KUNIT_EXPECT_EQ(test, erhai_pd_backoff_on_drop(&b, false, ms_to_ktime(10050)), 0U);
	erhai_pd_backoff_on_online(&b, ms_to_ktime(11150));
	KUNIT_EXPECT_EQ(test, b.backoff_ms, 15000U);
	KUNIT_EXPECT_GT(test, erhai_pd_backoff_wait_ms(&b, ms_to_ktime(11150), 30000), 0U);
}

static struct kunit_case erhai_pd_backoff_test_cases[] = {
	KUNIT_CASE(erhai_pd_reset_backoff_replay_785),
	KUNIT_CASE(erhai_pd_reset_backoff_boundaries),
	{}
};

static struct kunit_suite erhai_pd_backoff_test_suite = {
	.name = "erhai-pd-backoff",
	.test_cases = erhai_pd_backoff_test_cases,
};

kunit_test_suite(erhai_pd_backoff_test_suite);

MODULE_DESCRIPTION("Erhai PD 9 V reset back-off tests");
MODULE_LICENSE("GPL");
