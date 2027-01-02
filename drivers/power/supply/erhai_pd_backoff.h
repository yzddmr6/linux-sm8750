/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _ERHAI_PD_BACKOFF_H
#define _ERHAI_PD_BACKOFF_H

#include <linux/ktime.h>
#include <linux/minmax.h>
#include <linux/types.h>
#include <linux/usb/pd.h>

/*
 * Longest time USB PD gives a source to restore VBUS after a hard reset:
 * tSafe0V (650 ms) + tSrcRecover (1000 ms) + tSrcTurnOn (275 ms) = 1925 ms.
 */
#define ERHAI_PD_SOURCE_RESET_MS \
	(PD_T_SAFE_0V + PD_T_SRC_RECOVER_MAX + PD_T_SRC_TURN_ON)
/* Initial 15 s back-off doubling up to 8 min (matches upstream 5150f923). */
#define ERHAI_PD_RESET_BACKOFF_MIN_MS	15000U
#define ERHAI_PD_RESET_BACKOFF_MAX_MS	480000U

/*
 * Tracks back-off for a PD source that drops VBUS while a 9 V fixed-PDO
 * request is in flight (PD_WAIT) and returns within the USB PD hard-reset
 * recovery window. Uses CLOCK_BOOTTIME (ktime_get_boottime()) so system
 * suspend during a real unplug still exceeds ERHAI_PD_SOURCE_RESET_MS.
 */
struct erhai_pd_backoff {
	bool lost;
	bool active;
	unsigned int backoff_ms;
	ktime_t lost_at;
	ktime_t until;
};

static inline void erhai_pd_backoff_clear(struct erhai_pd_backoff *b)
{
	*b = (struct erhai_pd_backoff){};
}

static inline unsigned int erhai_pd_backoff_on_drop(struct erhai_pd_backoff *b,
						    bool waiting_fixed_pd,
						    ktime_t now)
{
	if (b->lost)
		return 0;
	if (!waiting_fixed_pd) {
		if (b->backoff_ms) {
			b->lost = true;
			b->lost_at = now;
		}
		return 0;
	}
	b->lost = true;
	b->lost_at = now;
	b->backoff_ms = b->backoff_ms ?
		min(b->backoff_ms * 2, ERHAI_PD_RESET_BACKOFF_MAX_MS) :
		ERHAI_PD_RESET_BACKOFF_MIN_MS;
	b->until = ktime_add_ms(now, b->backoff_ms);
	b->active = true;
	return b->backoff_ms;
}

static inline void erhai_pd_backoff_on_online(struct erhai_pd_backoff *b,
					      ktime_t now)
{
	if (!b->lost)
		return;
	b->lost = false;
	if (b->backoff_ms &&
	    ktime_ms_delta(now, b->lost_at) > ERHAI_PD_SOURCE_RESET_MS)
		erhai_pd_backoff_clear(b);
}

static inline unsigned int erhai_pd_backoff_wait_ms(struct erhai_pd_backoff *b,
						    ktime_t now,
						    unsigned int max_ms)
{
	s64 left;

	if (!b->active)
		return 0;
	left = ktime_ms_delta(b->until, now);
	if (left > 0)
		return min_t(u64, left, max_ms);
	b->active = false;
	return 0;
}

#endif /* _ERHAI_PD_BACKOFF_H */
