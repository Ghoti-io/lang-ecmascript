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
 * The kernels of Date (clauses 21.4 and B.2.3; documentation/design.md, "Date"). A Date is an ordinary object whose
 * [[DateValue]] is a Number in an internal slot. The arithmetic is date/date.h's, the zone and the clock are the current
 * realm's, which is the running function's, and the parsing and the fixed forms of text are chron's.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "date/date.h"
#include "interp/interp.h"
#include "object/islots.h"
#include "object/object.h"
#include "realm/realm.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/chron/ecmascript.h>
#include <ghoti.io/chron/format.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/locale/date_names.h>
#include <ghoti.io/locale/dates.h>
#include <ghoti.io/locale/zone_names.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

/** The longest string Date.parse reads: a date is short, and only a comment in parentheses can be this long. */
#define PARSE_LIMIT (UINT32_C(1) << 20)

/* The native stack chron's pattern formatter may use (it documents under 12 KiB), with room for the frames around it. */
#define FORMAT_STACK (16u * 1024u)

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

static double number(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value v = operand(call, i);
  return glecma_value_is_number(v) ? glecma_number_value(v) : (double)NAN;
}

/* Which of `count` forms or setters operand `i` chooses. False when it chooses none: a Number that is none of them, or no
 * Number, which C's conversion to an integer is not defined for. */
static bool selector(const GLECMA_KernelCall * call, uint32_t i, uint32_t count, uint32_t * out) {
  const double d = number(call, i);
  if (!(d >= 0.0 && d < (double)count)) {
    return false;
  }
  *out = (uint32_t)d;
  return true;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

static GLECMA_KernelStatus done_number(GLECMA_KernelCall * call, double d) {
  return done(call, glecma_number(d));
}

/* The [[DateValue]] of a value that is a Date (RequireInternalSlot). */
static bool date_value(const GLECMA_KernelCall * call, GLECMA_Value object, double * out) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!glecma_value_is_object(object) || !glecma_islot_get(call->agent, object, GLECMA_ISLOT_DATE_VALUE, &v) ||
      !glecma_value_is_number(v)) {
    return false;
  }
  *out = glecma_number_value(v);
  return true;
}

/* date_now(): the current time of the realm (clause 21.4.3.1). */
GLECMA_KernelStatus glecma_kernel_date_now(GLECMA_KernelCall * call) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  const GLECMA_Result r = glecma_realm_current(call->agent, &realm, NULL);
  return r == GLECMA_OK ? done_number(call, glecma_realm_now(call->agent, realm)) : refused(call, r);
}

/* ---- The getters (clauses 21.4.4 and B.2.3.1) ------------------------------------------------------------------- */

typedef enum {
  GET_TIME,
  GET_YEAR, // getYear of Annex B: the year less 1900
  GET_FULL_YEAR,
  GET_MONTH,
  GET_DATE,
  GET_DAY,
  GET_HOURS,
  GET_MINUTES,
  GET_SECONDS,
  GET_MILLISECONDS,
  GET_TIMEZONE_OFFSET
} Field;

static GLECMA_KernelStatus date_get(GLECMA_KernelCall * call, Field field, bool utc) {
  double t = 0.0;
  if (!date_value(call, operand(call, 0), &t)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  if (field == GET_TIME || __builtin_isnan(t)) {
    return done_number(call, t);
  }
  const double local = utc ? t : glecma_date_local_time(glecma_realm_current_local_zone(call->agent), t);
  if (field == GET_TIMEZONE_OFFSET) {
    return done_number(call, (t - local) / 60000.0);
  }
  GLECMA_DateFields f;
  glecma_date_fields(local, &f);
  int32_t value = 0;
  switch (field) {
  case GET_YEAR: value = f.year - 1900; break;
  case GET_FULL_YEAR: value = f.year; break;
  case GET_MONTH: value = f.month; break;
  case GET_DATE: value = f.day; break;
  case GET_DAY: value = f.weekday; break;
  case GET_HOURS: value = f.hour; break;
  case GET_MINUTES: value = f.minute; break;
  case GET_SECONDS: value = f.second; break;
  case GET_MILLISECONDS: value = f.millisecond; break;
  case GET_TIME:
  case GET_TIMEZONE_OFFSET: break;
  }
  return done_number(call, (double)value);
}

/* date_value_of(this) and date_get_*(this): one getter each, bound directly. */
GLECMA_KernelStatus glecma_kernel_date_value_of(GLECMA_KernelCall * call) {
  return date_get(call, GET_TIME, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_year(GLECMA_KernelCall * call) {
  return date_get(call, GET_YEAR, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_full_year(GLECMA_KernelCall * call) {
  return date_get(call, GET_FULL_YEAR, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_month(GLECMA_KernelCall * call) {
  return date_get(call, GET_MONTH, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_date(GLECMA_KernelCall * call) {
  return date_get(call, GET_DATE, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_day(GLECMA_KernelCall * call) {
  return date_get(call, GET_DAY, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_hours(GLECMA_KernelCall * call) {
  return date_get(call, GET_HOURS, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_minutes(GLECMA_KernelCall * call) {
  return date_get(call, GET_MINUTES, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_seconds(GLECMA_KernelCall * call) {
  return date_get(call, GET_SECONDS, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_milliseconds(GLECMA_KernelCall * call) {
  return date_get(call, GET_MILLISECONDS, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_timezone_offset(GLECMA_KernelCall * call) {
  return date_get(call, GET_TIMEZONE_OFFSET, false);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_full_year(GLECMA_KernelCall * call) {
  return date_get(call, GET_FULL_YEAR, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_month(GLECMA_KernelCall * call) {
  return date_get(call, GET_MONTH, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_date(GLECMA_KernelCall * call) {
  return date_get(call, GET_DATE, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_day(GLECMA_KernelCall * call) {
  return date_get(call, GET_DAY, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_hours(GLECMA_KernelCall * call) {
  return date_get(call, GET_HOURS, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_minutes(GLECMA_KernelCall * call) {
  return date_get(call, GET_MINUTES, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_seconds(GLECMA_KernelCall * call) {
  return date_get(call, GET_SECONDS, true);
}

GLECMA_KernelStatus glecma_kernel_date_get_utc_milliseconds(GLECMA_KernelCall * call) {
  return date_get(call, GET_MILLISECONDS, true);
}

/* ---- Making and setting ------------------------------------------------------------------------------------------- */

/* date_make(y, m, dt, h, min, s, ms, local): the time value the constructor and Date.UTC build from fields (clauses
 * 21.4.2.1 and 21.4.3.4), the year taken as MakeFullYear takes it, the time a local time when `local`. */
GLECMA_KernelStatus glecma_kernel_date_make(GLECMA_KernelCall * call) {
  const double day = glecma_date_make_day(glecma_date_full_year(number(call, 0)), number(call, 1), number(call, 2));
  const double time = glecma_date_make_time(number(call, 3), number(call, 4), number(call, 5), number(call, 6));
  double date = glecma_date_make_date(day, time);
  if (operand(call, 7) == GLECMA_TRUE) {
    date = glecma_date_utc(glecma_realm_current_local_zone(call->agent), date);
  }
  return done_number(call, glecma_date_clip(date));
}

/* date_create(prototype, value): a new Date whose [[DateValue]] is TimeClip(value). */
GLECMA_KernelStatus glecma_kernel_date_create(GLECMA_KernelCall * call) {
  if (!glecma_value_is_object(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle value;
  GLECMA_Result r = glecma_handle_new(call->agent, glecma_number(glecma_date_clip(number(call, 1))), &value, NULL);
  if (r == GLECMA_OK) {
    r = glecma_object_new(call->agent, GLECMA_OBJECT_TYPE_ORDINARY, call->args[0], &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(call->agent, call->result, GLECMA_ISLOT_DATE_VALUE, value, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The setters, as the dialect numbers them (src/builtins/routines.js, builtin_date_set_fields). */
typedef enum {
  SET_FULL_YEAR,
  SET_MONTH,
  SET_DATE,
  SET_HOURS,
  SET_MINUTES,
  SET_SECONDS,
  SET_MILLISECONDS,
  SET_YEAR, // setYear of Annex B
  SET_UTC = 8,
  SET_TIME = 16
} Setter;

/* The new time value of a setter: `t` is the value read before the arguments were converted, `v` the arguments, `count`
 * how many of them were present. False when the setter answers NaN and stores nothing. */
static bool date_new_value(const GLECMA_KernelCall * call, uint32_t setter, double t, const double v[4], uint32_t count,
    double * out) {
  if (setter == SET_TIME) {
    *out = glecma_date_clip(v[0]);
    return true;
  }
  const bool utc = (setter & SET_UTC) != 0u;
  const uint32_t field = setter & ~(uint32_t)SET_UTC;
  GLECMA_LocalZone local = {NULL, NULL};
  if (!utc) {
    local = glecma_realm_current_local_zone(call->agent);
  }
  if (__builtin_isnan(t)) {
    if (field != SET_FULL_YEAR && field != SET_YEAR) {
      return false;
    }
    t = 0.0; // +0, not the local time of +0
  }
  else {
    t = glecma_date_local_time(local, t);
  }
  GLECMA_DateFields f;
  glecma_date_fields(t, &f);
  double day = floor(t / GLECMA_MS_PER_DAY);
  double time = t - day * GLECMA_MS_PER_DAY;
  switch (field) {
  case SET_FULL_YEAR: day = glecma_date_make_day(v[0], count > 1u ? v[1] : f.month, count > 2u ? v[2] : f.day); break;
  case SET_YEAR: day = glecma_date_make_day(glecma_date_full_year(v[0]), f.month, f.day); break;
  case SET_MONTH: day = glecma_date_make_day(f.year, v[0], count > 1u ? v[1] : f.day); break;
  case SET_DATE: day = glecma_date_make_day(f.year, f.month, v[0]); break;
  case SET_HOURS:
    time = glecma_date_make_time(v[0], count > 1u ? v[1] : f.minute, count > 2u ? v[2] : f.second,
        count > 3u ? v[3] : f.millisecond);
    break;
  case SET_MINUTES:
    time = glecma_date_make_time(f.hour, v[0], count > 1u ? v[1] : f.second, count > 2u ? v[2] : f.millisecond);
    break;
  case SET_SECONDS: time = glecma_date_make_time(f.hour, f.minute, v[0], count > 1u ? v[1] : f.millisecond); break;
  default: time = glecma_date_make_time(f.hour, f.minute, f.second, v[0]); break;
  }
  const double date = glecma_date_make_date(day, time);
  *out = glecma_date_clip(utc ? date : glecma_date_utc(local, date));
  return true;
}

/* date_set(object, t, setter, a, b, c, d, count): every setter's work after its arguments are Numbers. */
GLECMA_KernelStatus glecma_kernel_date_set(GLECMA_KernelCall * call) {
  double held = 0.0;
  uint32_t setter = 0, count = 0;
  if (!date_value(call, operand(call, 0), &held) || !selector(call, 2, SET_TIME + 1u, &setter) ||
      !selector(call, 7, 5u, &count)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  // The answer's handle first: nothing is refused after the store.
  const GLECMA_Result r = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const double v[4] = {number(call, 3), number(call, 4), number(call, 5), number(call, 6)};
  double u = (double)NAN;
  const bool store =
      date_new_value(call, setter, number(call, 1), v, count, &u);
  const GLECMA_Value word = glecma_number(u);
  (void)glecma_handle_set(call->agent, call->result, word);
  if (store) {
    glecma_islot_replace(call->agent, operand(call, 0), GLECMA_ISLOT_DATE_VALUE, word);
  }
  return GLECMA_KSTATUS_DONE;
}

/* ---- Text (clauses 21.4.3.2 and 21.4.4) --------------------------------------------------------------------------- */

/* date_parse(string): the time value of a string, or NaN, by chron's grammar of Date.parse, local times in the realm's
 * zone. The work is reported before the one call, which reads the units where they lie. */
GLECMA_KernelStatus glecma_kernel_date_parse(GLECMA_KernelCall * call) {
  if (glecma_string_cell(call->agent, operand(call, 0)) == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t length = glecma_string_value_length(operand(call, 0));
  if (!glecma_kernel_work(call, length < PARSE_LIMIT ? length : PARSE_LIMIT)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(call->agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, glecma_number((double)NAN), &call->result, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (length == 0u || length > PARSE_LIMIT) {
    return GLECMA_KSTATUS_DONE;
  }
  GCHRON_Limits limits;
  gchron_limits_default(&limits);
  limits.max_parse_length = PARSE_LIMIT;
  GCHRON_ParseOptions options;
  gchron_parse_options_date_parse(&options);
  options.limits = &limits;
  const GCHRON_Zone * zone = glecma_realm_zone(call->agent, realm);
  const GLECMA_Value s = operand(call, 0);
  const uint8_t * narrow = glecma_string_value_latin1(s);
  GCHRON_Instant at = {0, 0};
  const GCHRON_Result parsed =
      narrow != NULL
          ? gchron_parse_ecmascript((const char *)narrow, length, zone, &options, &at, NULL)
          : gchron_parse_ecmascript_utf16(glecma_string_value_utf16(s), length, zone, &options, &at, NULL);
  if (parsed == GCHRON_ERR_INVALID) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (parsed == GCHRON_OK) {
    const double t = glecma_date_clip((double)at.sec * 1000.0 + (double)(at.nsec / 1000000));
    (void)glecma_handle_set(call->agent, call->result, glecma_number(t));
  }
  return GLECMA_KSTATUS_DONE;
}

/* The forms date_write makes, as the dialect numbers them. */
typedef enum { WRITE_STRING, WRITE_DATE, WRITE_TIME, WRITE_UTC, WRITE_ISO } Form;

/* The instant of a time value. */
static GCHRON_Instant instant_of(double t) {
  const double sec = floor(t / 1000.0);
  return (GCHRON_Instant){(int64_t)sec, (int32_t)(t - sec * 1000.0) * 1000000};
}

/* Whether the zone's clocks are ahead at `at` of where they are the rest of the year: the season a zone's name is asked
 * for. The database's flag is not that: it marks Ireland's winter, and Morocco's Ramadan, whose clocks are behind. */
static bool clocks_ahead(const GCHRON_Zone * zone, GCHRON_Instant at, const GCHRON_ZoneInfo * now) {
  GCHRON_Transition previous, next;
  const bool has_previous = gchron_zone_prev_transition(zone, at, &previous) == GCHRON_OK;
  const bool has_next = gchron_zone_next_transition(zone, at, &next) == GCHRON_OK;
  if (now->is_dst) {
    return !((has_previous && !previous.before.is_dst && previous.before.offset_sec > now->offset_sec) ||
             (has_next && !next.after.is_dst && next.after.offset_sec > now->offset_sec));
  }
  return has_previous && has_next && previous.before.is_dst && next.after.is_dst &&
         previous.before.offset_sec < now->offset_sec && next.after.offset_sec < now->offset_sec;
}

/* The name toString writes in parentheses (documentation/design.md, "Date"): the zone's long name in English, and where
 * CLDR has none the offset in force, written into `offset`. */
static const char * zone_name(const GCHRON_Zone * zone, GCHRON_Instant at, char offset[16]) {
  static const char utc[] = "Coordinated Universal Time";
  GCHRON_ZoneInfo now;
  if (zone == NULL || gchron_zone_offset_at(zone, at, &now) != GCHRON_OK) {
    return utc;
  }
  const char * id = gchron_zone_id(zone);
  if (id != NULL) {
    const char * name = gloc_english_zone_name(id, clocks_ahead(zone, at, &now));
    if (name != NULL) {
      return name;
    }
  }
  else if (gchron_zone_is_fixed(zone) && now.offset_sec == 0) {
    return utc;
  }
  const uint32_t minutes = (uint32_t)(now.offset_sec < 0 ? -(int64_t)now.offset_sec : now.offset_sec) / 60u;
  (void)snprintf(offset, 16, "GMT%c%02u:%02u", now.offset_sec < 0 && minutes != 0u ? '-' : '+',
      (unsigned)(minutes / 60u % 100u), (unsigned)(minutes % 60u));
  return offset;
}

static GCHRON_Result write_form(Form form, const GCHRON_Instant * at, const GCHRON_Zone * zone, char * out, size_t size,
    size_t * written) {
  char offset[16];
  switch (form) {
  case WRITE_STRING:
    return gchron_write_ecmascript_string(at, zone, zone_name(zone, *at, offset), out, size, written);
  case WRITE_DATE: return gchron_write_ecmascript_date_string(at, zone, out, size, written);
  case WRITE_TIME:
    return gchron_write_ecmascript_time_string(at, zone, zone_name(zone, *at, offset), out, size, written);
  case WRITE_UTC: return gchron_write_ecmascript_utc_string(at, out, size, written);
  case WRITE_ISO: break;
  }
  return gchron_write_ecmascript_iso(at, out, size, written);
}

/* date_write(value, form): the fixed forms of a time value: toString, toDateString, toTimeString, toUTCString and
 * toISOString. NaN is "Invalid Date", and a RangeError from toISOString. */
GLECMA_KernelStatus glecma_kernel_date_write(GLECMA_KernelCall * call) {
  const double t = number(call, 0);
  uint32_t chosen = 0;
  if (!selector(call, 1, (uint32_t)WRITE_ISO + 1u, &chosen)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const Form form = (Form)chosen;
  char text[GCHRON_ECMASCRIPT_STRING_MAX];
  size_t length = 0;
  if (__builtin_isnan(t)) {
    if (form == WRITE_ISO) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INVALID_TIME, NULL);
    }
    static const char invalid[] = "Invalid Date";
    length = sizeof(invalid) - 1u;
    memcpy(text, invalid, length);
  }
  else {
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    const GLECMA_Result r = glecma_realm_current(call->agent, &realm, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    const GCHRON_Instant at = instant_of(t);
    if (write_form(form, &at, glecma_realm_zone(call->agent, realm), text, sizeof(text), &length) != GCHRON_OK) {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
  }
  const GLECMA_Result r =
      glecma_string_from_utf8(call->agent, text, length, GCU_UTF_REFUSE, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* date_format_pattern(value, kind): toLocaleString (0), toLocaleDateString (1) and toLocaleTimeString (2): American
 * English's patterns for ECMA-402's default fields, which is what the browsers write when no locale is chosen, in the
 * realm's zone. NaN is "Invalid Date". */
GLECMA_KernelStatus glecma_kernel_date_format_pattern(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const double t = number(call, 0);
  uint32_t kind = 0;
  if (!selector(call, 1, 3u, &kind)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (__builtin_isnan(t)) {
    const GLECMA_Result r =
        glecma_string_from_latin1(agent, (const uint8_t *)"Invalid Date", 12u, &call->result, NULL);
    return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
  }
  const uint64_t headroom = glecma_interp_native_headroom(agent);
  if ((headroom != 0 && headroom < FORMAT_STACK) ||
      (agent->run_limits_set && agent->run_limits.native_stack_bytes < FORMAT_STACK)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_DATE_FORMAT_STACK, NULL);
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const GLOC_DefaultDatePatterns * patterns = gloc_english_default_date_patterns();
  if (kind > 2u) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLOC_String * pattern = kind == 1u   ? &patterns->date
                                : kind == 2u ? &patterns->time
                                             : &patterns->date_time;
  const GCHRON_Zone * zone = glecma_realm_zone(agent, realm);
  const GCHRON_Instant at = instant_of(t);
  GCHRON_ZoneInfo info = {0, false, "UTC"};
  if (zone != NULL && gchron_zone_offset_at(zone, at, &info) != GCHRON_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GCHRON_FormatContext context = {.names = gloc_root_date_names(),
      .zone = zone,
      .offset_sec = info.offset_sec,
      .abbreviation = info.abbreviation,
      .is_dst = info.is_dst};
  uint16_t units[128]; // the three patterns write under 40 code units for any time value
  GCHRON_FormatOutput out = {.units = units, .unit_capacity = sizeof(units) / sizeof(units[0])};
  if (gchron_format_pattern_utf16(pattern->units, pattern->length, &at, zone, &context, &out, NULL) != GCHRON_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  r = glecma_string_from_utf16(agent, units, out.unit_count, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}
