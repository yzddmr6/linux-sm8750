// SPDX-License-Identifier: GPL-2.0-only
/*
 * KUnit tests for the Erhai buck supervisor's response to a charger output
 * the firmware stopped on its own (erhai_buck_stalled()).
 *
 * The recorded samples are the AP buck samples (cell mV, mA, 0.1 C) logged
 * once a minute by tablet-charge on a OnePlus Pad 2 Pro charging from a
 * USB 2.0 SDP port, kernel 0.12.2+g658c139dd9f3, 2026-12-02: the last
 * minutes before the firmware stopped charging at 07:12:49 and the first
 * minutes after it, and a stretch at 77 % where the system load swung
 * around the whole 500 mA input while charging stayed enabled.
 */
#include <kunit/test.h>
#include <linux/jiffies.h>

#include "erhai_buck.h"
#include "erhai_cell_envelope.h"

struct erhai_stall_sample {
	unsigned int t;		/* seconds */
	int mv, ma;
};

static unsigned long erhai_stall_jiffies(unsigned int t)
{
	return msecs_to_jiffies(t * 1000) + 1;
}

/* Attached at t = 0 s. */
static void erhai_stall_ready(struct erhai_buck *b)
{
	*b = (struct erhai_buck){};
	erhai_buck_start(b, erhai_stall_jiffies(0));
	b->temp_region = 5;	/* 16..35 C */
	b->cutoff_mv = 4440;
}

static bool erhai_stall_at(struct erhai_buck *b, unsigned int t, int mv, int ma,
			   bool enabled)
{
	struct erhai_buck_sample s = { .mv = mv, .ma = ma, .temp = 200 };

	return erhai_buck_stalled(b, &s, enabled, erhai_stall_jiffies(t));
}

/* 4 s supervisor ticks with no charge current: one cycle after 60 s. */
static void erhai_stall_waits_two_heartbeats(struct kunit *test)
{
	struct erhai_buck b;
	unsigned int t, fired = 0, first = 0;

	erhai_stall_ready(&b);
	for (t = 0; t <= 64; t += 4) {
		if (erhai_stall_at(&b, t, 3816, -3, true) && !fired++)
			first = t;
	}
	KUNIT_EXPECT_EQ(test, fired, 1);
	KUNIT_EXPECT_EQ(test, first, 60);
	KUNIT_EXPECT_EQ(test, b.rearms, 1);
}

/* A cycle that does not bring current back is repeated at 2, 4, 8, 16, 16 min. */
static void erhai_stall_backs_off(struct kunit *test)
{
	static const unsigned int expect[] = { 60, 184, 428, 912, 1876, 2840, 3804 };
	unsigned int t, n = 0;
	struct erhai_buck b;

	erhai_stall_ready(&b);
	for (t = 0; t <= 3900; t += 4) {
		if (erhai_stall_at(&b, t, 3816, 0, true)) {
			KUNIT_ASSERT_LT(test, n, ARRAY_SIZE(expect));
			KUNIT_EXPECT_EQ(test, t, expect[n]);
			n++;
		}
	}
	KUNIT_EXPECT_EQ(test, n, ARRAY_SIZE(expect));
}

/* Current after a cycle ends the stall; the next one starts at 60 s again. */
static void erhai_stall_resets_on_current(struct kunit *test)
{
	struct erhai_buck b;
	unsigned int t;

	erhai_stall_ready(&b);
	for (t = 0; t <= 60; t += 4)
		erhai_stall_at(&b, t, 3816, 0, true);
	KUNIT_EXPECT_EQ(test, b.stall_retries, 1);
	KUNIT_EXPECT_FALSE(test, erhai_stall_at(&b, 64, 3830, 413, true));
	KUNIT_EXPECT_EQ(test, b.stall_retries, 0);
	for (t = 68; t < 128; t += 4)
		KUNIT_EXPECT_FALSE(test, erhai_stall_at(&b, t, 3816, 0, true));
	KUNIT_EXPECT_TRUE(test, erhai_stall_at(&b, 128, 3816, 0, true));
	KUNIT_EXPECT_EQ(test, b.rearms, 2);
}

/* Only a charge the AP wants, below its full threshold, inside 0..55 C. */
static void erhai_stall_respects_ap_decision(struct kunit *test)
{
	struct erhai_buck b;
	unsigned int t;
	bool fired;

#define ERHAI_STALL_NEVER(setup, mv, enabled)				\
	do {								\
		erhai_stall_ready(&b);					\
		setup;							\
		for (fired = false, t = 0; t <= 600; t += 4)		\
			fired |= erhai_stall_at(&b, t, mv, 0, enabled);	\
		KUNIT_EXPECT_FALSE_MSG(test, fired, #setup);		\
	} while (0)

	ERHAI_STALL_NEVER((void)0, 3816, false);		/* AP disabled output */
	ERHAI_STALL_NEVER(b.disable = true, 3816, true);
	ERHAI_STALL_NEVER(b.phase = ERHAI_BUCK_FULL, 3816, true);
	ERHAI_STALL_NEVER(b.phase = ERHAI_FFC_WAIT, 3816, true);
	ERHAI_STALL_NEVER(b.phase = ERHAI_FFC_IDLE, 3816, true);
	ERHAI_STALL_NEVER(b.temp_region = 1, 3816, true);	/* below 0 C */
	ERHAI_STALL_NEVER(b.temp_region = 8, 3816, true);	/* above 53 C */
	ERHAI_STALL_NEVER((void)0, 4440, true);			/* AP full threshold */
#undef ERHAI_STALL_NEVER
}

/* tablet-charge 07:06:37..07:21:37; the firmware stopped at 07:12:49. */
static const struct erhai_stall_sample erhai_stall_pc_port[] = {
	{   0, 3827, 271 }, {  65, 3823, 126 }, { 130, 3827, 290 },
	{ 192, 3827, 224 }, { 255, 3820, 211 }, { 320, 3827, 201 },
	{ 385, 3819,   0 }, { 450, 3817,  -1 }, { 514, 3817,   0 },
	{ 575, 3817,  -1 }, { 640, 3817,  -6 }, { 705, 3816,  -3 },
	{ 770, 3816,  -5 }, { 835, 3816,  -3 }, { 900, 3816,  -1 },
};

static void erhai_stall_replay_pc_port(struct kunit *test)
{
	const struct erhai_stall_sample *s = erhai_stall_pc_port;
	unsigned int i, first = 0;
	struct erhai_buck b;

	erhai_stall_ready(&b);
	for (i = 0; i < ARRAY_SIZE(erhai_stall_pc_port); i++) {
		if (erhai_stall_at(&b, s[i].t, s[i].mv, s[i].ma, true) && !first)
			first = s[i].t;
	}
	/* First stalled sample 07:13:02, cycle one minute later. */
	KUNIT_EXPECT_EQ(test, first, 450);
}

/*
 * 627b30c0 +1.716..1.999 h, 77 %, charging enabled with the input pinned at
 * 494..500 mA: the AP buck samples of that stretch, one a minute, replayed
 * at the supervisor's 4 s rate.  The load swings the cell current across
 * zero, but never holds it at or below 50 mA for a minute.
 */
static const int erhai_stall_load_swing_ma[] = {
	-45, 202, 23, -38, 172, 218, 52, 197, 226, -8, 138, 162,
	158, 175, 225, -11, -45,
};

static void erhai_stall_ignores_load_swings(struct kunit *test)
{
	unsigned int i, t = 0, fired = 0;
	struct erhai_buck b;

	erhai_stall_ready(&b);
	for (i = 0; i < ARRAY_SIZE(erhai_stall_load_swing_ma); i++, t += 4)
		fired += erhai_stall_at(&b, t, 4110, erhai_stall_load_swing_ma[i], true);
	KUNIT_EXPECT_EQ(test, fired, 0);
	KUNIT_EXPECT_EQ(test, b.rearms, 0);
}

/*
 * The vendor AP charger's 48 h charge time (12140 mAh / 250 mA): it runs out
 * once from plug-in and stops charging for good, it is not checked while
 * the battery is full, a recharge starts it over and so does a new
 * attachment.  Once it has run out the supervisor does not cycle the enable.
 */
static void erhai_stall_vendor_charge_time(struct kunit *test)
{
	const unsigned int limit = ERHAI_BUCK_MAX_CHARGE_S;
	struct erhai_buck_sample s = { .mv = 4300, .ma = 0, .temp = 200, .qualified = true };
	unsigned int t, fired = 0;
	struct erhai_buck b;

	KUNIT_EXPECT_EQ(test, limit, 48 * 3600);
	erhai_stall_ready(&b);
	KUNIT_EXPECT_FALSE(test, erhai_buck_charge_time(&b, erhai_stall_jiffies(limit - 4)));
	for (t = limit; t <= limit + 600; t += 4)
		fired += erhai_buck_charge_time(&b, erhai_stall_jiffies(t));
	KUNIT_EXPECT_EQ(test, fired, 1);
	KUNIT_EXPECT_TRUE(test, b.time_limited);
	/* Even if the firmware leaves its output on, nothing re-enables it. */
	for (t = limit; t <= limit + 600; t += 4)
		KUNIT_EXPECT_FALSE(test, erhai_stall_at(&b, t, 3816, 0, true));

	/* Not checked while full; check_rechg (six samples <= 4390 mV) starts over. */
	erhai_stall_ready(&b);
	b.phase = ERHAI_BUCK_FULL;
	KUNIT_EXPECT_FALSE(test, erhai_buck_charge_time(&b, erhai_stall_jiffies(limit + 10)));
	b.next_sample = erhai_stall_jiffies(limit + 100);
	for (t = limit + 100; !b.recharged; t += 4) {
		KUNIT_ASSERT_LT(test, t, limit + 200);
		erhai_buck_update(&b, &s, erhai_stall_jiffies(t));
	}
	KUNIT_EXPECT_EQ(test, b.phase, ERHAI_BUCK_NORMAL);
	KUNIT_EXPECT_FALSE(test, erhai_buck_charge_time(&b, erhai_stall_jiffies(t + limit - 8)));
	KUNIT_EXPECT_TRUE(test, erhai_buck_charge_time(&b, erhai_stall_jiffies(t + limit)));

	/* A new attachment clears it. */
	erhai_buck_start(&b, erhai_stall_jiffies(t + limit + 4));
	KUNIT_EXPECT_FALSE(test, b.time_limited);
	KUNIT_EXPECT_FALSE(test, erhai_buck_charge_time(&b, erhai_stall_jiffies(t + limit + 8)));
}

/*
 * From 21 to 35 C (210..349 deci-C), higher-SOC plug-ins start at the top of
 * the ladder (svooc_little_cool_high_soc20) so live cell voltage picks the
 * step, matching a charge from low SOC. Below 21 C and at or above 35 C the
 * stock SOC-tiered rows stay intact.
 */
static void erhai_envelope_normal_temp_starts_at_top(struct kunit *test)
{
	static const int normal_temps[] = { 210, 250, 349 };
	static const int high_socs[] = { 58, 60, 80, 100 };
	static const int sample_mvs[] = { 4039, 4150, 4300, 4450 };
	const struct erhai_charge_step *low_soc, *high_soc;
	unsigned int i, j;

	for (i = 0; i < ARRAY_SIZE(sample_mvs); i++) {
		low_soc = erhai_cell_entry(35, 250, sample_mvs[i]);
		KUNIT_ASSERT_NOT_NULL(test, low_soc);
		for (j = 0; j < ARRAY_SIZE(high_socs); j++) {
			unsigned int k;

			for (k = 0; k < ARRAY_SIZE(normal_temps); k++) {
				high_soc = erhai_cell_entry(high_socs[j],
							    normal_temps[k],
							    sample_mvs[i]);
				KUNIT_ASSERT_NOT_NULL(test, high_soc);
				KUNIT_EXPECT_EQ(test, high_soc->mv, low_soc->mv);
				KUNIT_EXPECT_EQ(test, high_soc->ma, low_soc->ma);
				KUNIT_EXPECT_EQ(test, high_soc->last, low_soc->last);
			}
		}
	}

	/* Top ladder steps: 4039/4150 -> 6100 mA, 4300 -> 3900 mA, 4450 -> 2900 mA. */
	high_soc = erhai_cell_entry(58, 300, 4039);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 6100);
	high_soc = erhai_cell_entry(60, 250, 4300);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 3900);
	high_soc = erhai_cell_entry(60, 250, 4450);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 2900);

	/* Below 21 C (18 C / 20.9 C): stock svooc_little_cool_high_soc75 (3000 mA). */
	high_soc = erhai_cell_entry(60, 180, 4150);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 3000);
	high_soc = erhai_cell_entry(60, 209, 4150);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 3000);

	/* At or above 35 C (35.0 C / 38 C): stock svooc_normal_high_soc75 (3500 mA). */
	high_soc = erhai_cell_entry(60, 350, 4150);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 3500);
	high_soc = erhai_cell_entry(60, 380, 4150);
	KUNIT_ASSERT_NOT_NULL(test, high_soc);
	KUNIT_EXPECT_EQ(test, high_soc->ma, 3500);
}

static struct kunit_case erhai_buck_test_cases[] = {
	KUNIT_CASE(erhai_stall_waits_two_heartbeats),
	KUNIT_CASE(erhai_stall_backs_off),
	KUNIT_CASE(erhai_stall_resets_on_current),
	KUNIT_CASE(erhai_stall_respects_ap_decision),
	KUNIT_CASE(erhai_stall_replay_pc_port),
	KUNIT_CASE(erhai_stall_ignores_load_swings),
	KUNIT_CASE(erhai_stall_vendor_charge_time),
	KUNIT_CASE(erhai_envelope_normal_temp_starts_at_top),
	{}
};

static struct kunit_suite erhai_buck_test_suite = {
	.name = "erhai-buck",
	.test_cases = erhai_buck_test_cases,
};
kunit_test_suite(erhai_buck_test_suite);

MODULE_DESCRIPTION("Erhai buck supervisor tests");
MODULE_LICENSE("GPL");
