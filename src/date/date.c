/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 *
 * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
 *
 * Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The arithmetic of time values and local time (date.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "date/date.h"

#include <ghoti.io/chron/civil.h>
#include <ghoti.io/chron/instant.h>

#include <math.h>
#include <stddef.h>

#define MS_PER_SECOND 1000
#define SECONDS_PER_DAY 86400

/* How far inside a cached interval a local time's instant must lie for the cache to answer: more than the greatest
 * difference of two offsets, so that no other interval holds an instant of the same local time. */
#define CACHE_MARGIN_MS (INT64_C(2) * SECONDS_PER_DAY * MS_PER_SECOND)

/* A time at or beyond this is no time value and no local time of one. */
#define LOCAL_LIMIT (GLECMA_TIME_MAX + GLECMA_MS_PER_DAY)

double glecma_date_integer(double x) {
  if (__builtin_isnan(x)) {
    return 0.0;
  }
  return trunc(x) + 0.0; // -0 becomes +0
}

double glecma_date_clip(double time) {
  if (!__builtin_isfinite(time) || fabs(time) > GLECMA_TIME_MAX) {
    return (double)NAN;
  }
  return glecma_date_integer(time);
}

double glecma_date_make_time(double hour, double minute, double second, double millisecond) {
  if (!__builtin_isfinite(hour) || !__builtin_isfinite(minute) || !__builtin_isfinite(second) || !__builtin_isfinite(millisecond)) {
    return (double)NAN;
  }
  return ((glecma_date_integer(hour) * 3600000.0 + glecma_date_integer(minute) * 60000.0) +
             glecma_date_integer(second) * 1000.0) +
         glecma_date_integer(millisecond);
}

double glecma_date_make_day(double year, double month, double date) {
  if (!__builtin_isfinite(year) || !__builtin_isfinite(month) || !__builtin_isfinite(date)) {
    return (double)NAN;
  }
  const double y = glecma_date_integer(year);
  const double m = glecma_date_integer(month);
  if (fabs(y) > GLECMA_MAKE_DAY_YEAR_MAX || fabs(m) > GLECMA_MAKE_DAY_MONTH_MAX) {
    return (double)NAN;
  }
  const double ym = y + floor(m / 12.0);
  int mn = (int)fmod(m, 12.0);
  if (mn < 0) {
    mn += 12;
  }
  const GCHRON_Date first = {(int32_t)ym, (uint8_t)(mn + 1), 1};
  int64_t day = 0;
  if (gchron_date_to_epoch_day(&first, &day) != GCHRON_OK) {
    return (double)NAN;
  }
  return (double)day + glecma_date_integer(date) - 1.0;
}

double glecma_date_make_date(double day, double time) {
  if (!__builtin_isfinite(day) || !__builtin_isfinite(time)) {
    return (double)NAN;
  }
  const double value = day * GLECMA_MS_PER_DAY + time;
  return __builtin_isfinite(value) ? value : (double)NAN;
}

double glecma_date_full_year(double year) {
  if (__builtin_isnan(year)) {
    return year;
  }
  const double truncated = glecma_date_integer(year);
  return truncated >= 0.0 && truncated <= 99.0 ? 1900.0 + truncated : truncated;
}

/* The quotient rounded down, for a positive divisor. */
static int64_t floor_div(int64_t a, int64_t b) {
  const int64_t q = a / b;
  return a % b < 0 ? q - 1 : q;
}

static void split(int64_t ms, GCHRON_DateTime * civil, int64_t * out_day) {
  const int64_t seconds = floor_div(ms, MS_PER_SECOND);
  const int64_t day = floor_div(seconds, SECONDS_PER_DAY);
  const int32_t in_day = (int32_t)(seconds - day * SECONDS_PER_DAY);
  if (gchron_date_from_epoch_day(day, &civil->date) != GCHRON_OK) {
    civil->date = (GCHRON_Date){1970, 1, 1}; // no time within the limit comes near chron's years
  }
  civil->time.hour = (uint8_t)(in_day / 3600);
  civil->time.minute = (uint8_t)(in_day / 60 % 60);
  civil->time.second = (uint8_t)(in_day % 60);
  civil->time.nsec = (int32_t)(ms - seconds * MS_PER_SECOND) * 1000000;
  *out_day = day;
}

void glecma_date_fields(double time, GLECMA_DateFields * out) {
  GCHRON_DateTime civil;
  int64_t day = 0;
  split((int64_t)time, &civil, &day);
  out->year = civil.date.year;
  out->month = civil.date.month - 1;
  out->day = civil.date.day;
  out->weekday = (int32_t)((day % 7 + 11) % 7); // day 0 was a Thursday
  out->hour = civil.time.hour;
  out->minute = civil.time.minute;
  out->second = civil.time.second;
  out->millisecond = civil.time.nsec / 1000000;
}

/* ---- Local time ------------------------------------------------------------------------------------------------ */

/* The offset the zone has at an instant given in whole seconds. */
static int32_t offset_of(const GCHRON_Zone * zone, int64_t sec) {
  GCHRON_ZoneInfo info;
  return gchron_zone_offset_at(zone, (GCHRON_Instant){sec, 0}, &info) == GCHRON_OK ? info.offset_sec : 0;
}

int32_t glecma_date_offset_at(GLECMA_LocalZone local, double time) {
  if (local.zone == NULL) {
    return 0;
  }
  const int64_t ms = (int64_t)time;
  GLECMA_ZoneCache * cache = local.cache;
  if (cache != NULL && ms >= cache->from && ms < cache->until) {
    return cache->offset_sec;
  }
  const int64_t sec = floor_div(ms, MS_PER_SECOND);
  const int32_t offset = offset_of(local.zone, sec);
  if (cache == NULL) {
    return offset;
  }
  // The interval is between the transitions on either side; where the zone has none it goes on without end.
  int64_t from = INT64_MIN, until = INT64_MAX;
  GCHRON_Transition transition;
  GCHRON_Result r = gchron_zone_prev_transition(local.zone, (GCHRON_Instant){sec, 0}, &transition);
  if (r == GCHRON_OK) {
    from = transition.at.sec * MS_PER_SECOND;
  } else if (r != GCHRON_ERR_UNSUPPORTED) {
    return offset;
  }
  r = gchron_zone_next_transition(local.zone, (GCHRON_Instant){sec, 0}, &transition);
  if (r == GCHRON_OK) {
    until = transition.at.sec * MS_PER_SECOND;
  } else if (r != GCHRON_ERR_UNSUPPORTED) {
    return offset;
  }
  cache->from = from;
  cache->until = until;
  cache->offset_sec = offset;
  return offset;
}

double glecma_date_local_time(GLECMA_LocalZone local, double time) {
  return time + (double)glecma_date_offset_at(local, time) * 1000.0;
}

double glecma_date_utc(GLECMA_LocalZone local, double time) {
  if (!__builtin_isfinite(time) || fabs(time) > LOCAL_LIMIT) {
    return (double)NAN;
  }
  if (local.zone == NULL) {
    return time;
  }
  const int64_t ms = (int64_t)time;
  const GLECMA_ZoneCache * cache = local.cache;
  if (cache != NULL && cache->from < cache->until) {
    const int64_t instant = ms - (int64_t)cache->offset_sec * MS_PER_SECOND;
    // The bounds may be the ends of int64_t, so the margin is taken from the instant and not added to them.
    if (instant - CACHE_MARGIN_MS >= cache->from && instant + CACHE_MARGIN_MS < cache->until) {
      return (double)instant;
    }
  }
  GCHRON_DateTime civil;
  GCHRON_CivilOffsets offsets;
  int64_t day = 0;
  split(ms, &civil, &day);
  if (gchron_zone_offsets_for_civil(local.zone, civil, &offsets) != GCHRON_OK) {
    return (double)NAN;
  }
  // One instant, or the earlier of two; where the time was skipped, the offset of the second before the transition.
  const int32_t offset = offsets.count > 0 ? offsets.options[0].offset_sec
                                           : offset_of(local.zone, offsets.transition.sec - 1);
  return time - (double)offset * 1000.0;
}
