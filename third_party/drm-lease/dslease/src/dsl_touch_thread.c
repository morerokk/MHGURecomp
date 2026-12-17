/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 cerroverb
 *
 * A thread around dsl_touch.c for callers without an event loop of their own. No source: a poll loop that hands each
 * change of the first finger to a callback, and opens the device again every 2 s while it is missing (it can go away
 * across a suspend). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dslease.h"

#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct dsl_touch_thread {
	char device_name[256];
	dsl_touch_fn fn;
	void *data;
	atomic_bool stop;
	pthread_t thread;
};

static void read_until_gone(struct dsl_touch_thread *t, struct dsl_touch *touch)
{
	struct dsl_touch_point point;
	while (!atomic_load(&t->stop)) {
		struct pollfd p = {dsl_touch_fd(touch), POLLIN, 0};
		if (poll(&p, 1, 500) <= 0)
			continue;
		if (p.revents & (POLLERR | POLLHUP))
			return;
		while (dsl_touch_read(touch, &point))
			t->fn(&point, t->data);
	}
}

static void *touch_thread(void *arg)
{
	struct dsl_touch_thread *t = arg;
	pthread_setname_np(pthread_self(), "dslease-touch");
	while (!atomic_load(&t->stop)) {
		struct dsl_touch *touch = dsl_touch_open(t->device_name);
		if (!touch) {
			struct timespec pause = {2, 0};
			nanosleep(&pause, NULL);
			continue;
		}
		read_until_gone(t, touch);
		dsl_touch_close(touch);
		struct dsl_touch_point lifted = {0};
		t->fn(&lifted, t->data);
	}
	return NULL;
}

struct dsl_touch_thread *dsl_touch_thread_start(const char *device_name, dsl_touch_fn fn, void *data)
{
	struct dsl_touch_thread *t = calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	snprintf(t->device_name, sizeof(t->device_name), "%s", device_name);
	t->fn = fn;
	t->data = data;
	atomic_init(&t->stop, false);
	if (pthread_create(&t->thread, NULL, touch_thread, t) != 0) {
		fprintf(stderr, "dslease: no thread for the touchscreen\n");
		free(t);
		return NULL;
	}
	return t;
}

void dsl_touch_thread_stop(struct dsl_touch_thread *t)
{
	if (!t)
		return;
	atomic_store(&t->stop, true);
	pthread_join(t->thread, NULL);
	free(t);
}
