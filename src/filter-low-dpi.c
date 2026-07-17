/*
 * Copyright © 2006-2009 Simon Thum
 * Copyright © 2012 Jonas Ådahl
 * Copyright © 2014-2015 Red Hat, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#include "config.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "filter-private.h"
#include "filter.h"
#include "libinput-util.h"

/*
 * Default parameters for pointer acceleration profiles.
 */

#define DEFAULT_THRESHOLD v_usec_from_millis(0.4)		/* in units/us */
#define MINIMUM_THRESHOLD v_usec_from_millis(0.2)		/* in units/us */
#define DEFAULT_ACCELERATION 2.0		/* unitless factor */
#define DEFAULT_INCLINE 1.1			/* unitless factor */
#define MOUSE_MAGIC_SLOWDOWN 0.5		/* unitless factor */

struct pointer_accelerator_low_dpi {
	struct motion_filter base;

	accel_profile_func_t profile;

	double velocity;      /* units/us */
	double last_velocity; /* units/us */

	struct pointer_trackers trackers;

	double threshold; /* units/us */
	double accel;     /* unitless factor */
	double incline;   /* incline of the function */

	int dpi;

	double speed_factor; /* factor based on speed setting */
};

/* Map the [-1, 1] speed setting into a useful acceleration scale. */
static inline double
speed_factor(double s)
{
	return pow(s + 1, 2.38) * 0.95 + 0.05;
}

/**
 * Custom acceleration function for mice < 1000dpi.
 * At slow motion, a single device unit causes a one-pixel movement.
 * The threshold/max accel depends on the DPI, the smaller the DPI the
 * earlier we accelerate and the higher the maximum acceleration is. Result:
 * at low speeds we get pixel-precision, at high speeds we get approx. the
 * same movement as a high-dpi mouse.
 *
 * Note: data fed to this function is in device units, not normalized.
 */
double
pointer_accel_profile_linear_low_dpi(struct motion_filter *filter,
				     void *data,
				     double speed_in, /* in device units (units/us) */
				     usec_t time)
{
	struct pointer_accelerator_low_dpi *accel_filter =
		(struct pointer_accelerator_low_dpi *)filter;

	double factor; /* unitless */

	static const struct {
		double x; /* input speed in inches/second */
		double y; /* output speed factor */
	} curve[] = {
		{0.43, 1.37 / 0.43},
		{1.25, 5.30 / 1.25},
		{3.86, 24.30 / 3.86},
		{40.0, 568.0 / 40.0},
	};
	const int npoints = ARRAY_LENGTH(curve);

	/* Low-DPI mouse motion is in device units, so use its reported DPI. */
	speed_in = v_us2s(speed_in) / accel_filter->dpi;

	if (speed_in <= curve[0].x) {
		factor = curve[0].y;
	} else if (speed_in >= curve[npoints - 1].x) {
		factor = curve[npoints - 1].y;
	} else {
		int i = 0;
		while (i < npoints - 1 && speed_in > curve[i + 1].x)
			i++;

		const double x0 = curve[i].x;
		const double y0 = curve[i].y;
		const double x1 = curve[i + 1].x;
		const double y1 = curve[i + 1].y;
		const double t = (speed_in - x0) / (x1 - x0);
		factor = y0 + t * (y1 - y0);
	}

	return factor * accel_filter->speed_factor * MOUSE_MAGIC_SLOWDOWN;
}

static inline double
calculate_acceleration_factor(struct pointer_accelerator_low_dpi *accel,
			      const struct device_float_coords *unaccelerated,
			      void *data,
			      usec_t time)
{
	double velocity; /* units/us in device-native dpi*/
	double accel_factor;

	trackers_feed(&accel->trackers, unaccelerated, time);
	velocity = trackers_velocity(&accel->trackers, time);
	accel_factor = calculate_acceleration_simpsons(&accel->base,
						       accel->profile,
						       data,
						       velocity,
						       accel->last_velocity,
						       time);
	accel->last_velocity = velocity;

	return accel_factor;
}

static struct normalized_coords
accelerator_filter_low_dpi(struct motion_filter *filter,
			   const struct device_float_coords *unaccelerated,
			   void *data,
			   usec_t time)
{
	struct pointer_accelerator_low_dpi *accel =
		(struct pointer_accelerator_low_dpi *)filter;

	/* Accelerate for device units and return device units */
	double accel_factor =
		calculate_acceleration_factor(accel, unaccelerated, data, time);
	const struct normalized_coords normalized = {
		.x = accel_factor * unaccelerated->x,
		.y = accel_factor * unaccelerated->y,
	};
	return normalized;
}

static struct normalized_coords
accelerator_filter_constant(struct motion_filter *filter,
			    const struct device_float_coords *unaccelerated,
			    void *data,
			    usec_t time)
{
	const struct normalized_coords normalized = {
		.x = unaccelerated->x,
		.y = unaccelerated->y,
	};
	return normalized;
}

static struct normalized_coords
accelerator_filter_scroll(struct motion_filter *filter,
			  const struct device_float_coords *unaccelerated,
			  void *data,
			  usec_t time,
			  enum filter_scroll_type type)
{
	return accelerator_filter_constant(filter, unaccelerated, data, time);
}

static void
accelerator_restart(struct motion_filter *filter, void *data, usec_t time)
{
	struct pointer_accelerator_low_dpi *accel =
		(struct pointer_accelerator_low_dpi *)filter;

	trackers_reset(&accel->trackers, time);
}

static void
accelerator_destroy(struct motion_filter *filter)
{
	struct pointer_accelerator_low_dpi *accel =
		(struct pointer_accelerator_low_dpi *)filter;

	trackers_free(&accel->trackers);
	free(accel);
}

static bool
accelerator_set_speed(struct motion_filter *filter, double speed_adjustment)
{
	struct pointer_accelerator_low_dpi *accel_filter =
		(struct pointer_accelerator_low_dpi *)filter;

	assert(speed_adjustment >= -1.0 && speed_adjustment <= 1.0);

	filter->speed_adjustment = speed_adjustment;
	accel_filter->speed_factor = speed_factor(speed_adjustment);
	return true;
}

static const struct motion_filter_interface accelerator_interface_low_dpi = {
	.type = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE,
	.filter = accelerator_filter_low_dpi,
	.filter_constant = accelerator_filter_constant,
	.filter_scroll = accelerator_filter_scroll,
	.restart = accelerator_restart,
	.destroy = accelerator_destroy,
	.set_speed = accelerator_set_speed,
};

static struct pointer_accelerator_low_dpi *
create_default_filter(int dpi, bool use_velocity_averaging)
{
	struct pointer_accelerator_low_dpi *filter;

	filter = zalloc(sizeof *filter);
	filter->last_velocity = 0.0;

	trackers_init(&filter->trackers, use_velocity_averaging ? 16 : 2);

	filter->threshold = DEFAULT_THRESHOLD;
	filter->accel = DEFAULT_ACCELERATION;
	filter->incline = DEFAULT_INCLINE;
	filter->dpi = dpi;

	return filter;
}

struct motion_filter *
create_pointer_accelerator_filter_linear_low_dpi(int dpi, bool use_velocity_averaging)
{
	struct pointer_accelerator_low_dpi *filter;

	filter = create_default_filter(dpi, use_velocity_averaging);
	if (!filter)
		return NULL;

	filter->base.interface = &accelerator_interface_low_dpi;
	filter->profile = pointer_accel_profile_linear_low_dpi;

	return &filter->base;
}
