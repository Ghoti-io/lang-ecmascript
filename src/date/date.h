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
 * @stability free
 *
 * The arithmetic of time values (clause 21.4.1): making a day, a time and a date, clipping, the fields of a time value, and
 * local time in a realm's zone. Never installed.
 *
 * The calendar and the zone rules are chron's; nothing here reads the machine. Times are in milliseconds since the epoch,
 * held in doubles as the text holds them.
 */

#ifndef GHOTI_IO_GLECMA_SRC_DATE_DATE_H
#define GHOTI_IO_GLECMA_SRC_DATE_DATE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/chron/ecmascript.h>
#include <ghoti.io/chron/zone.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The last time value, in milliseconds (clause 21.4.1.1). */
#define GLECMA_TIME_MAX 8.64e15

/** @brief Milliseconds in a day. */
#define GLECMA_MS_PER_DAY 86400000.0

/** @brief The bounds of the year and the month MakeDay takes; beyond either the day is NaN. */
#define GLECMA_MAKE_DAY_YEAR_MAX 1000000.0
#define GLECMA_MAKE_DAY_MONTH_MAX 10000000.0

/**
 * @brief The interval of one zone in which the offset from UTC is one value: what the last search of a time's offset
 *   found. All zero, it covers no time. Plain data, not written to an image.
 */
typedef struct {
  int64_t from;       ///< The first millisecond of the interval.
  int64_t until;      ///< The first millisecond past it.
  int32_t offset_sec; ///< The offset in force in it.
} GLECMA_ZoneCache;

/** @brief A realm's local time: the zone (NULL is UTC) and the realm's cache for it (NULL: none). */
typedef struct {
  const GCHRON_Zone * zone;
  GLECMA_ZoneCache * cache;
} GLECMA_LocalZone;

/** @brief The fields of a time value (clause 21.4.1). */
typedef struct {
  int32_t year;
  int32_t month;   ///< 0 to 11.
  int32_t day;     ///< 1 to 31.
  int32_t weekday; ///< 0 is Sunday.
  int32_t hour;
  int32_t minute;
  int32_t second;
  int32_t millisecond;
} GLECMA_DateFields;

/** @brief ToIntegerOrInfinity of a Number: 0 for NaN, never -0. */
GLECMA_INTERNAL_API double glecma_date_integer(double x);

/** @brief TimeClip (clause 21.4.1.31): an integral time value, never -0, or NaN. */
GLECMA_INTERNAL_API double glecma_date_clip(double time);

/** @brief MakeTime (clause 21.4.1.27). */
GLECMA_INTERNAL_API double glecma_date_make_time(double hour, double minute, double second, double millisecond);

/**
 * @brief MakeDay (clause 21.4.1.28). NaN for an argument that is not finite, and for a year beyond
 *   ::GLECMA_MAKE_DAY_YEAR_MAX or a month beyond ::GLECMA_MAKE_DAY_MONTH_MAX in magnitude. The first of the month may be
 *   outside the range of time values: April of the year -271821 begins before it.
 */
GLECMA_INTERNAL_API double glecma_date_make_day(double year, double month, double date);

/** @brief MakeDate (clause 21.4.1.29). */
GLECMA_INTERNAL_API double glecma_date_make_date(double day, double time);

/** @brief MakeFullYear (clause 21.4.1.30): 0 to 99 is that many years after 1900. */
GLECMA_INTERNAL_API double glecma_date_full_year(double year);

/** @brief The fields of a time: an integral number of milliseconds of magnitude at most 9e15, which every time value and
 *  every local time of one is. */
GLECMA_INTERNAL_API void glecma_date_fields(double time, GLECMA_DateFields * out);

/** @brief The offset from UTC in force at a time value, in seconds. */
GLECMA_INTERNAL_API int32_t glecma_date_offset_at(GLECMA_LocalZone local, double time);

/** @brief LocalTime (clause 21.4.1.25) of a time value. */
GLECMA_INTERNAL_API double glecma_date_local_time(GLECMA_LocalZone local, double time);

/**
 * @brief UTC (clause 21.4.1.26) of a local time, which may be any Number: a local time the zone repeats is its earlier
 *   instant, and one it skips is read with the offset in force before the transition. NaN for what is not finite, and for a
 *   time so far outside the range of time values that no offset brings it in.
 */
GLECMA_INTERNAL_API double glecma_date_utc(GLECMA_LocalZone local, double time);

#ifdef __cplusplus
}
#endif

#endif
