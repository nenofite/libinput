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

#define DEFAULT_THRESHOLD v_usec_from_millis(0.4)		/* in 1000dpi units/us */
#define MINIMUM_THRESHOLD v_usec_from_millis(0.2)		/* in 1000dpi units/us */
#define DEFAULT_ACCELERATION 2.0		/* unitless factor */
#define DEFAULT_INCLINE 1.1			/* unitless factor */
#define MOUSE_MAGIC_SLOWDOWN 0.5		/* unitless factor */

struct pointer_accelerator {
	struct motion_filter base;

	accel_profile_func_t profile;

	double velocity;      /* units/us */
	double last_velocity; /* units/us */

	struct pointer_trackers trackers;

	double threshold; /* 1000dpi units/us */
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
 * Calculate the acceleration factor for the given delta with the timestamp.
 *
 * @param accel The acceleration filter
 * @param unaccelerated The raw delta in the device's dpi
 * @param data Caller-specific data
 * @param time Current time in µs
 *
 * @return A unitless acceleration factor, to be applied to the delta
 */
static inline double
calculate_acceleration_factor(struct pointer_accelerator *accel,
			      const struct normalized_coords *unaccelerated,
			      void *data,
			      usec_t time)
{
	double velocity; /* units/us in normalized 1000dpi units*/
	double accel_factor;

	/* The trackers API need device_float_coords, but note that we have
	 * normalized coordinates */
	const struct device_float_coords unaccel = {
		.x = unaccelerated->x,
		.y = unaccelerated->y,
	};
	trackers_feed(&accel->trackers, &unaccel, time);
	velocity = trackers_velocity(&accel->trackers, time);
	/* This will call into our pointer_accel_profile_linear() profile func */
	accel_factor = calculate_acceleration_simpsons(
		&accel->base,
		accel->profile,
		data,
		velocity,             /* normalized coords */
		accel->last_velocity, /* normalized coords */
		time);
	accel->last_velocity = velocity;

	return accel_factor;
}

static struct normalized_coords
accelerator_filter_linear(struct motion_filter *filter,
			  const struct device_float_coords *unaccelerated,
			  void *data,
			  usec_t time)
{
	struct pointer_accelerator *accel = (struct pointer_accelerator *)filter;

	/* Accelerate for normalized units and return normalized units */
	const struct normalized_coords normalized =
		normalize_for_dpi(unaccelerated, accel->dpi);
	double accel_factor =
		calculate_acceleration_factor(accel, &normalized, data, time);
	struct normalized_coords accelerated = {
		.x = normalized.x * accel_factor,
		.y = normalized.y * accel_factor,
	};
	return accelerated;
}

/**
 * Generic filter that does nothing beyond converting from the device's
 * native dpi into normalized coordinates.
 *
 * @param filter The acceleration filter
 * @param unaccelerated The raw delta in the device's dpi
 * @param data Caller-specific data
 * @param time Current time in µs
 *
 * @return An accelerated tuple of coordinates representing normalized
 * motion
 */
static struct normalized_coords
accelerator_filter_constant(struct motion_filter *filter,
			    const struct device_float_coords *unaccelerated,
			    void *data,
			    usec_t time)
{
	struct pointer_accelerator *accel = (struct pointer_accelerator *)filter;

	return normalize_for_dpi(unaccelerated, accel->dpi);
}

static struct normalized_coords
accelerator_filter_scroll(struct motion_filter *filter,
			  const struct device_float_coords *unaccelerated,
			  void *data,
			  usec_t time,
			  enum filter_scroll_type type)
{
	/* Scroll wheels were not historically accelerated and have different
	 * units than button scrolling. Maintain the status quo and do not
	 * accelerate wheel events.
	 */
	if (type == FILTER_SCROLL_TYPE_WHEEL) {
		return (struct normalized_coords){
			.x = unaccelerated->x,
			.y = unaccelerated->y,
		};
	}

	return accelerator_filter_constant(filter, unaccelerated, data, time);
}

static void
accelerator_restart(struct motion_filter *filter, void *data, usec_t time)
{
	struct pointer_accelerator *accel = (struct pointer_accelerator *)filter;

	trackers_reset(&accel->trackers, time);
}

static void
accelerator_destroy(struct motion_filter *filter)
{
	struct pointer_accelerator *accel = (struct pointer_accelerator *)filter;

	trackers_free(&accel->trackers);
	free(accel);
}

static bool
accelerator_set_speed(struct motion_filter *filter, double speed_adjustment)
{
	struct pointer_accelerator *accel_filter = (struct pointer_accelerator *)filter;

	assert(speed_adjustment >= -1.0 && speed_adjustment <= 1.0);

	filter->speed_adjustment = speed_adjustment;
	accel_filter->speed_factor = speed_factor(speed_adjustment);
	return true;
}

double
pointer_accel_profile_linear(struct motion_filter *filter,
			     void *data,
			     double speed_in, /* in normalized units */
			     usec_t time)
{
	struct pointer_accelerator *accel_filter = (struct pointer_accelerator *)filter;
	double factor; /* unitless */

	/* The Windows Precision Touchpad acceleration curve is defined by a
	 * series of points. Its input is inches/second and its output is an
	 * acceleration factor. The curve data is from the default
	 * SmoothMouseXCurve and SmoothMouseYCurve registry keys.
	 */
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

	/* Mouse motion is normalized to 1000 dpi. */
	speed_in = v_us2s(speed_in) / DEFAULT_MOUSE_DPI;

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

static const struct motion_filter_interface accelerator_interface = {
	.type = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE,
	.filter = accelerator_filter_linear,
	.filter_constant = accelerator_filter_constant,
	.filter_scroll = accelerator_filter_scroll,
	.restart = accelerator_restart,
	.destroy = accelerator_destroy,
	.set_speed = accelerator_set_speed,
};

static struct pointer_accelerator *
create_default_filter(int dpi, bool use_velocity_averaging)
{
	struct pointer_accelerator *filter;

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
create_pointer_accelerator_filter_linear(int dpi, bool use_velocity_averaging)
{
	struct pointer_accelerator *filter;

	filter = create_default_filter(dpi, use_velocity_averaging);
	if (!filter)
		return NULL;

	filter->base.interface = &accelerator_interface;
	filter->profile = pointer_accel_profile_linear;

	return &filter->base;
}
