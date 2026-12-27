// SPDX-License-Identifier: LGPL-3.0-only
//
// Date (clause 21.4): the zone and the clock a realm is given, and nothing of the machine's.

#include "../agent_fixture.h"
#include "../date_zones.h"
#include "../object_helpers.h"
#include "../script_machine.h"

#include "realm/realm.h"

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <string>

using namespace glecma_test;

namespace {

GLECMA_Handle make_with(GLECMA_Agent * a, const GLECMA_RealmOptions * options) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, options, &h, &f), GLECMA_OK)
      << (f.message ? f.message : "");
  return h;
}

GLECMA_RealmOptions with(const GCHRON_Zone * zone, const GCHRON_Clock * clock) {
  GLECMA_RealmOptions o = GLECMA_REALM_OPTIONS_INIT;
  o.zone = zone;
  o.clock = clock;
  return o;
}

GCHRON_Result broken_now(const GCHRON_Clock *, GCHRON_Instant *) {
  return GCHRON_ERR_IO;
}

// A machine whose script runs in a realm of the given zone and clock.
struct DateMachine {
  Machine m;
  ZoneDb db;
  explicit DateMachine(const char * zone = nullptr, const GCHRON_Clock * clock = nullptr) {
    GLECMA_RealmOptions o = with(zone == nullptr ? nullptr : db.zone(zone), clock);
    m.realm = make_with(m.w.agent, &o);
    EXPECT_EQ(glecma_realm_set_current(m.w.agent, m.realm, nullptr), GLECMA_OK);
    Eval(m, "var log = ''; function t(f) { try { return String(f()); } catch (e) { return '!' + (e instanceof Error ? e.name : e); } }"
            " function n(name, value) { return {valueOf: function () { log += name; return value; }}; } 0;");
  }
  std::string operator()(const std::string & source) {
    return Eval(m, std::string("log = ''; var __r = t(function () { ") + source + " }); log + __r;");
  }
};

struct Case {
  const char * source;
  const char * value;
};

template <size_t N>
void check(const char * zone, const Case (&cases)[N], const GCHRON_Clock * clock = nullptr) {
  for (const bool general : {false, true}) {
    DateMachine d(zone, clock);
    glecma_agent_set_slow_paths_only(d.m.w.agent, general);
    for (const Case & c : cases) {
      EXPECT_EQ(d(c.source), c.value) << c.source << " in " << (zone == nullptr ? "no zone" : zone) << (general ? " (general)" : "");
    }
  }
}

} // namespace

/* ---- The object, in script ------------------------------------------------------------------------- */

TEST(Date, TheConstructorAndUTC) {
  const Case cases[] = {
      {"return new Date(0).getTime();", "0"},
      {"return new Date(2025, 5, 3, 10, 20, 30, 4).toISOString();", "2025-06-03T10:20:30.004Z"},
      {"return Date.UTC(70) + ' ' + Date.UTC(99, 11) + ' ' + Date.UTC(2000, 0, 1, 0, 0, 0, 1);", "0 944006400000 946684800001"},
      {"return Date.UTC() + ' ' + Date.length + Date.UTC.length + Date.parse.length + Date.now.length;", "NaN 7710"},
      {"return new Date(8.64e15).getTime() + ' ' + new Date(8.64e15 + 1).getTime() + ' ' + new Date(-8.64e15).getTime();",
          "8640000000000000 NaN -8640000000000000"},
      {"return Object.is(new Date(-0).getTime(), 0) + ' ' + Object.is(new Date(1.9).getTime(), 1) + ' ' + new Date(-1.9).getTime();",
          "true true -1"},
      // MakeDay: a day count that comes back into range, and the bounds of the year and the month.
      {"return new Date(1e6, 0, -3e8).getTime() === Date.UTC(1e6, 0, -3e8);", "true"},
      {"return Date.UTC(-271821, 3, 20) + ' ' + Date.UTC(-271821, 3, 19);", "-8640000000000000 NaN"},
      // Every argument of the field form is converted left to right, at most seven, then the prototype is read.
      {"var F = new Proxy(Date, {get: function (o, k) { log += String(k) + ' '; return o[k]; }});"
       " new F(n('y', 1), n('m', 2), n('d', 3), n('h', 4), n('M', 5), n('s', 6), n('l', 7), n('x', 8)); return '';",
          "ymdhMslprototype "},
      {"Date.UTC(n('y', 1), n('m', 2), n('d', 3), n('h', 4), n('M', 5), n('s', 6), n('l', 7), n('x', 8)); return '';", "ymdhMsl"},
      // One argument: a Date by its slot with no call; a string is parsed; else ToNumber.
      {"var a = new Date(5); a.valueOf = function () { log += 'no'; return 9; }; return new Date(a).getTime();", "5"},
      {"return new Date({toString: function () { return '1970-01-02'; }, valueOf: null}).getTime();", "86400000"},
      {"return new Date({[Symbol.toPrimitive]: function (h) { log += h + ' '; return 7; }}).getTime();", "default 7"},
      {"return new Date('1970-01-01T00:00:01Z').getTime() + ' ' + new Date(undefined).getTime() + ' ' + new Date(null).getTime();",
          "1000 NaN 0"},
      {"return new Date(1n);", "!TypeError"},
      {"return new Date(Symbol());", "!TypeError"},
      {"class D extends Date {} var d = new D(3); return Object.getPrototypeOf(d) === D.prototype && d.getTime();", "3"},
  };
  check(nullptr, cases);
}

TEST(Date, NowIsTheRealmsClockAndARealmWithoutOneAnswersNaN) {
  FixedClock fixed(1700000000, 123999999);
  const Case with_clock[] = {
      {"return Date.now() + ' ' + new Date().getTime();", "1700000000123 1700000000123"},
      {"return Date(n('a', 1), 2);", "Tue Nov 14 2023 17:13:20 GMT-0500 (Eastern Standard Time)"},
      // The clock is read before the prototype.
      {"var F = new Proxy(Date, {get: function (o, k) { log += String(k) + ' '; return o[k]; }}); return new F().getTime();",
          "prototype 1700000000123"},
  };
  check("America/New_York", with_clock, fixed.get());
  const Case without[] = {
      {"return Date.now() + ' ' + new Date().getTime() + ' ' + Date();", "NaN NaN Invalid Date"},
  };
  check("America/New_York", without);
}

TEST(Date, TheFixedForms) {
  const Case york[] = {
      {"return new Date(0).toString();", "Wed Dec 31 1969 19:00:00 GMT-0500 (Eastern Standard Time)"},
      {"return new Date(Date.UTC(2025, 6, 1)).toString();", "Mon Jun 30 2025 20:00:00 GMT-0400 (Eastern Daylight Time)"},
      {"var d = new Date(0); return d.toDateString() + '|' + d.toTimeString();",
          "Wed Dec 31 1969|19:00:00 GMT-0500 (Eastern Standard Time)"},
      {"var d = new Date(0); return d.toUTCString() + '|' + d.toISOString();", "Thu, 01 Jan 1970 00:00:00 GMT|1970-01-01T00:00:00.000Z"},
      {"var d = new Date(NaN); return [d.toString(), d.toDateString(), d.toTimeString(), d.toUTCString()].join();",
          "Invalid Date,Invalid Date,Invalid Date,Invalid Date"},
      {"return new Date(NaN).toISOString();", "!RangeError"},
      {"return Date.prototype.toGMTString === Date.prototype.toUTCString;", "true"},
      {"return new Date(-8.64e15).toISOString();", "-271821-04-20T00:00:00.000Z"},
  };
  check("America/New_York", york);
  // Ireland's flag marks the winter; the names are those of the season with clocks ahead.
  const Case dublin[] = {
      {"return new Date(Date.UTC(2025, 0, 1)).toTimeString();", "00:00:00 GMT+0000 (Greenwich Mean Time)"},
      {"return new Date(Date.UTC(2025, 6, 1)).toTimeString();", "01:00:00 GMT+0100 (Irish Standard Time)"},
  };
  check("Europe/Dublin", dublin);
  // A move to another standard time out of a summer is not a summer.
  const Case tallinn[] = {
      {"return new Date(Date.UTC(1975, 0, 1)).toTimeString();", "03:00:00 GMT+0300 (Eastern European Standard Time)"},
  };
  check("Europe/Tallinn", tallinn);
  // The name is UTF-8 and is decoded.
  const Case istanbul[] = {
      {"return new Date(0).toTimeString().slice(-23) === '(T\\u00fcrkiye Standard Time)';", "true"},
  };
  check("Europe/Istanbul", istanbul);
  const Case offset[] = {
      {"return new Date(0).toString();", "Wed Dec 31 1969 19:00:00 GMT-0500 (GMT-05:00)"},
  };
  check("Etc/GMT+5", offset);
  const Case none[] = {
      {"return new Date(0).toString();", "Thu Jan 01 1970 00:00:00 GMT+0000 (Coordinated Universal Time)"},
  };
  check(nullptr, none);
  check("UTC", none);
}

TEST(Date, TheGetters) {
  const Case cases[] = {
      {"var d = new Date(Date.UTC(2025, 0, 1, 2, 3, 4, 5));"
       " return [d.getFullYear(), d.getMonth(), d.getDate(), d.getDay(), d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds(),"
       " d.getYear(), d.getTimezoneOffset(), d.getTime(), d.valueOf()].join();",
          "2024,11,31,2,21,3,4,5,124,300,1735696984005,1735696984005"},
      {"var d = new Date(Date.UTC(2025, 0, 1, 2, 3, 4, 5));"
       " return [d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.getUTCHours(), d.getUTCMinutes(), d.getUTCSeconds(),"
       " d.getUTCMilliseconds()].join();",
          "2025,0,1,3,2,3,4,5"},
      {"var d = new Date(NaN); return [d.getFullYear(), d.getUTCDay(), d.getTime(), d.getTimezoneOffset(), d.getYear()].join();",
          "NaN,NaN,NaN,NaN,NaN"},
      // Local mean time has seconds, and they stay.
      {"return new Date(Date.UTC(1800, 0, 1)).getTimezoneOffset() + ' ' + new Date(Date.UTC(1800, 0, 1)).getSeconds();",
          "296.03333333333336 58"},
      {"return Date.prototype.getTime();", "!TypeError"},
      {"return Date.prototype.getHours.call({});", "!TypeError"},
      {"return Date.prototype.toString.call(Date.prototype);", "!TypeError"},
  };
  check("America/New_York", cases);
}

TEST(Date, TheSetters) {
  const Case cases[] = {
      {"var d = new Date(2000, 0, 15, 1, 2, 3, 4); d.setMilliseconds(5); d.setSeconds(6); d.setMinutes(7); d.setHours(8); d.setDate(9);"
       " d.setMonth(10); d.setFullYear(2011); return d.toISOString();",
          "2011-11-09T13:07:06.005Z"},
      {"var d = new Date(0); d.setUTCHours(1, 2, 3, 4); d.setUTCDate(5); d.setUTCMonth(6, 7); d.setUTCFullYear(2008, 8, 9); return d.toISOString();",
          "2008-09-09T01:02:03.004Z"},
      {"var d = new Date(0); d.setUTCMinutes(1, 2, 3); d.setUTCSeconds(4, 5); d.setUTCMilliseconds(6); return d.toISOString();",
          "1970-01-01T00:01:04.006Z"},
      {"var d = new Date(0); return d.setTime(n('t', 99)) + ' ' + d.getTime();", "t99 99"},
      // Each argument present is converted, in order; one passed as undefined is present.
      {"new Date(0).setHours(n('h', 1), n('m', 2), n('s', 3), n('l', 4), n('x', 5)); return '';", "hmsl"},
      {"return new Date(0).setHours(1, undefined);", "NaN"},
      {"return new Date(0).setHours();", "NaN"},
      // A NaN date: the arguments are converted, NaN is answered and nothing is stored, though a conversion set the date.
      {"var d = new Date(NaN); var r = d.setHours({valueOf: function () { log += 'v '; d.setTime(5); return 1; }}); return r + ' ' + d.getTime();",
          "v NaN 5"},
      {"var d = new Date(NaN); return [d.setDate(n('a', 1)), d.setMonth(n('b', 1)), d.setMinutes(n('c', 1)), d.setSeconds(n('e', 1)),"
       " d.setMilliseconds(n('f', 1)), d.setUTCDate(1), d.setUTCMonth(1), d.setUTCHours(1), d.getTime()].join();",
          "abcefNaN,NaN,NaN,NaN,NaN,NaN,NaN,NaN,NaN"},
      // setFullYear and setYear go on from +0, not from the local time of +0.
      {"var d = new Date(NaN); d.setFullYear(2000); return d.toString().slice(0, 24);", "Sat Jan 01 2000 00:00:00"},
      {"var d = new Date(NaN); d.setUTCFullYear(2000); return d.toISOString();", "2000-01-01T00:00:00.000Z"},
      {"var d = new Date(NaN); d.setYear(99); return d.toString().slice(0, 24) + ' ' + (d.setYear(NaN) + ' ' + d.getTime());",
          "Fri Jan 01 1999 00:00:00 NaN NaN"},
      // The time value is the one read before the conversions.
      {"var d = new Date(Date.UTC(2000, 0, 1)); d.setUTCHours({valueOf: function () { d.setTime(0); return 1; }}); return d.toISOString();",
          "2000-01-01T01:00:00.000Z"},
      // A throwing argument stops the conversions and stores nothing.
      {"var d = new Date(0); t(function () { d.setHours(n('a', 1), {valueOf: function () { throw 1; }}, n('c', 1)); }); return d.getTime();", "a0"},
      {"return Date.prototype.setHours.call({}, n('a', 1));", "!TypeError"},
      {"return Date.prototype.setTime.call(null, n('a', 1));", "!TypeError"},
      // A time the zone skips takes the offset before; one it repeats is the earlier.
      {"return new Date(2025, 2, 9, 2, 30).toISOString() + ' ' + new Date(2025, 10, 2, 1, 30).toISOString();",
          "2025-03-09T07:30:00.000Z 2025-11-02T05:30:00.000Z"},
      {"return [Date.prototype.setFullYear.length, Date.prototype.setHours.length, Date.prototype.setMinutes.length,"
       " Date.prototype.setMonth.length, Date.prototype.setSeconds.length, Date.prototype.setDate.length, Date.prototype.setYear.length].join('');",
          "3432211"},
  };
  check("America/New_York", cases);
}

TEST(Date, ParseReadsItsOwnTextAndLocalTimesInTheRealmsZone) {
  const Case york[] = {
      {"return Date.parse('2025-06-03') + ' ' + Date.parse('2025-06-03T10:00');", "1748908800000 1748959200000"},
      {"var d = new Date(2025, 5, 3, 10, 20, 30); return [d.toString(), d.toUTCString(), d.toISOString()]"
       ".every(function (s) { return Date.parse(s) === d.getTime(); });", "true"},
      {"var d = new Date(Date.UTC(1800, 0, 1)); return Date.parse(d.toString()) === d.getTime();", "true"},
      {"var d = new Date(Date.UTC(-1, 0, 1)); var e = new Date(Date.UTC(5, 0, 1)); e.setUTCFullYear(5);"
       " return [d, e].every(function (x) { return Date.parse(x.toString()) === x.getTime() && Date.parse(x.toUTCString()) === x.getTime(); });",
          "true"},
      {"return Date.parse('') + ' ' + Date.parse('nonsense') + ' ' + Date.parse() + ' ' + Date.parse('\\u0100');", "NaN NaN NaN NaN"},
      {"return Date.parse({toString: function () { log += 's '; return '1970-01-01T00:00:00Z'; }});", "s 0"},
      {"return Date.parse(Symbol());", "!TypeError"},
      // Only a comment can be long: at the cap it is read, one past it is not.
      {"var a = '1970-01-01T00:00:00Z'; var h = 'Jan 1 1970 00:00 GMT ('; var s = h + 'x'.repeat((1 << 20) - h.length - 1) + ')';"
       " return Date.parse(s) + ' ' + Date.parse(s + ' ');", "0 NaN"},
      // A code unit above 0xFF in a comment sends the string through the 16-bit reader.
      {"return Date.parse('Jan 1 1970 00:00 GMT (\\ud800\\u0100)');", "0"},
  };
  check("America/New_York", york);
}

TEST(Date, ToJSONToPrimitiveAndTheTag) {
  const Case cases[] = {
      {"return JSON.stringify([new Date(0), new Date(NaN)]);", "[\"1970-01-01T00:00:00.000Z\",null]"},
      {"return Date.prototype.toJSON.call({valueOf: function () { log += 'v '; return 1; }, toISOString: function () { return 'iso'; }});", "v iso"},
      {"return Date.prototype.toJSON.call({valueOf: function () { return -Infinity; }});", "null"},
      {"return Date.prototype.toJSON.call({valueOf: function () { return 'x'; }, toISOString: 1});", "!TypeError"},
      {"return Date.prototype.toJSON.call(undefined);", "!TypeError"},
      {"var p = Date.prototype[Symbol.toPrimitive]; var o = {toString: function () { return 's'; }, valueOf: function () { return 'v'; }};"
       " return p.call(o, 'default') + p.call(o, 'string') + p.call(o, 'number') + p.name;", "ssv[Symbol.toPrimitive]"},
      {"return Date.prototype[Symbol.toPrimitive].call({}, 'Number');", "!TypeError"},
      {"return Date.prototype[Symbol.toPrimitive].call({});", "!TypeError"},
      {"return Date.prototype[Symbol.toPrimitive].call(1, 'number');", "!TypeError"},
      {"var d = new Date(0); return (d + 0).slice(0, 3) + ' ' + (d - 0) + ' ' + +d;", "Thu 0 0"},
      {"return Object.prototype.toString.call(new Date()) + Object.prototype.toString.call(Date.prototype);", "[object Date][object Object]"},
  };
  check(nullptr, cases);
}

TEST(Date, TheLocaleFormsAreAmericanEnglishInTheRealmsZone) {
  const Case york[] = {
      {"var d = new Date(Date.UTC(2025, 0, 2, 3, 4, 5)); return [d.toLocaleString(), d.toLocaleDateString(), d.toLocaleTimeString()].join('|');",
          "1/1/2025, 10:04:05 PM|1/1/2025|10:04:05 PM"},
      // A year before 1 is its year of the era, with no era written, and local mean time keeps its seconds.
      {"var d = new Date(-62198755200000); return d.toLocaleString() + '|' + d.getFullYear();", "12/31/3, 7:03:58 PM|-2"},
      // An array writes each Date with no argument.
      {"return [new Date(0), new Date(NaN)].toLocaleString();", "12/31/1969, 7:00:00 PM,Invalid Date"},
      {"var d = new Date(NaN); return [d.toLocaleString(), d.toLocaleDateString(), d.toLocaleTimeString()].join();",
          "Invalid Date,Invalid Date,Invalid Date"},
      {"return new Date(0).toLocaleString({toString: function () { log += 'no'; }}, n('no', 1));", "12/31/1969, 7:00:00 PM"},
      {"return Date.prototype.toLocaleString.call({});", "!TypeError"},
  };
  check("America/New_York", york);
}

/* The formatter uses native stack; with too little left, or too little allowed, it is a RangeError and not a crash. */
TEST(Date, TooLittleNativeStackIsARangeError) {
  DateMachine d("America/New_York");
  d.m.w.agent->run_limits_set = true; // as a host's glecma_engine_set_run_time_limits sets them
  d.m.w.agent->run_limits.native_stack_bytes = 16 * 1024 - 1;
  EXPECT_EQ(d("return new Date(0).toLocaleString();"), "!RangeError");
  EXPECT_EQ(d("return new Date(NaN).toLocaleString() + new Date(0).toISOString().length;"), "Invalid Date24");
}

#if defined(_WIN32)
static int SetTz(const char * value) { return _putenv_s("TZ", value); }
static void ClearTz() { (void)_putenv_s("TZ", ""); } // an empty value removes it
#else
static int SetTz(const char * value) { return setenv("TZ", value, 1); }
static void ClearTz() { (void)unsetenv("TZ"); }
#endif

/* The machine's own zone is not looked at: a realm given none is in UTC whatever TZ says. */
TEST(Date, ARealmGivenNoZoneIsInUTCWhateverTheEnvironmentSays) {
  const char * before = std::getenv("TZ");
  const std::string held = before == nullptr ? "" : before;
  ASSERT_EQ(SetTz("Asia/Tokyo"), 0);
  tzset();
  const Case cases[] = {
      {"return new Date(0).getHours() + ' ' + new Date(0).getTimezoneOffset() + ' ' + Date.parse('1970-01-01T00:00');", "0 0 0"},
      {"return new Date(0).toString();", "Thu Jan 01 1970 00:00:00 GMT+0000 (Coordinated Universal Time)"},
  };
  check(nullptr, cases);
  if (before == nullptr) {
    ClearTz();
  }
  else {
    SetTz(held.c_str());
  }
  tzset();
}

/* A method reads the zone and the clock of its own realm, whoever calls it. */
TEST(Date, AMethodAnswersForItsOwnRealm) {
  FixedClock here(1000), there(2000);
  DateMachine d("America/New_York", here.get());
  GLECMA_Agent * a = d.m.w.agent;
  GLECMA_RealmOptions o = with(d.db.zone("Asia/Tokyo"), there.get());
  const GLECMA_Handle tokyo = make_with(a, &o);
  GLECMA_Handle global = GLECMA_NO_HANDLE, other = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(a, tokyo, &other, nullptr), GLECMA_OK);
  GLECMA_GetResult got = {};
  ASSERT_EQ(glecma_object_get(a, other, name_key(a, "Date"), other, &got, nullptr), GLECMA_OK);
  value = got.handle;
  ASSERT_EQ(glecma_realm_global_object(a, d.m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(a, global, name_key(a, "Other"), data_desc(value)));
  EXPECT_EQ(d("return Date.now() + ' ' + Other.now() + ' ' + new Other().getTime() + ' ' + new Date().getTime();"),
      "1000000 2000000 2000000 1000000");
  EXPECT_EQ(d("return new Date(0).getHours() + ' ' + Other.prototype.getHours.call(new Date(0)) + ' ' + new Other(0).getHours()"
              " + ' ' + Date.prototype.getHours.call(new Other(0));"),
      "19 9 9 19");
  EXPECT_EQ(d("return Other.parse('1970-01-01T09:00') + ' ' + Date.parse('1970-01-01T09:00');"), "0 50400000");
}

/* ---- The clock and the zone of a realm ------------------------------------------------------------ */

TEST(DateRealm, TheTimeIsTheRealmsClocksAndARealmWithoutOneDoesNotKnowIt) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  EXPECT_TRUE(std::isnan(glecma_realm_now(a, make_with(a, nullptr)))) << "no clock: the library reads none by itself";
  FixedClock fixed(1700000000, 123999999), before(-1, 500000000), far(INT64_C(8640000000000), 1000000),
      edge(-INT64_C(8640000000000));
  GLECMA_RealmOptions o = with(nullptr, fixed.get());
  EXPECT_EQ(glecma_realm_now(a, make_with(a, &o)), 1700000000123.0) << "rounded down to the millisecond";
  o = with(nullptr, before.get());
  EXPECT_EQ(glecma_realm_now(a, make_with(a, &o)), -500.0);
  o = with(nullptr, far.get());
  EXPECT_TRUE(std::isnan(glecma_realm_now(a, make_with(a, &o)))) << "past the last time value";
  o = with(nullptr, edge.get());
  EXPECT_EQ(glecma_realm_now(a, make_with(a, &o)), -8.64e15);
  GCHRON_Clock broken = {broken_now, nullptr, nullptr};
  o = with(nullptr, &broken);
  EXPECT_TRUE(std::isnan(glecma_realm_now(a, make_with(a, &o))));
}

// An older caller's record ends at `extensions_off`; what stands behind it is not the engine's to read.
TEST(DateRealm, AnOptionsRecordOfTheFirstVersionGivesNoZoneAndNoClock) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  ZoneDb db;
  FixedClock fixed(5);
  struct {
    uint32_t size;
    uint32_t extensions_off;
    const GCHRON_Zone * behind_zone;
    const GCHRON_Clock * behind_clock;
  } old_record = {static_cast<uint32_t>(offsetof(GLECMA_RealmOptions, zone)), 0, db.zone("Asia/Tokyo"), fixed.get()};
  const GLECMA_Handle realm = make_with(a, reinterpret_cast<const GLECMA_RealmOptions *>(&old_record));
  EXPECT_EQ(glecma_realm_zone(a, realm), nullptr);
  EXPECT_TRUE(std::isnan(glecma_realm_now(a, realm)));
  // A record that ends between the two new members has the first.
  GLECMA_RealmOptions o = with(db.zone("Asia/Tokyo"), fixed.get());
  o.size = static_cast<uint32_t>(offsetof(GLECMA_RealmOptions, clock));
  const GLECMA_Handle half = make_with(a, &o);
  EXPECT_EQ(glecma_realm_zone(a, half), o.zone);
  EXPECT_TRUE(std::isnan(glecma_realm_now(a, half)));
}

TEST(DateRealm, ALongerOptionsRecordIsTakenOnlyWhenWhatIsNewIsZero) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  ZoneDb db;
  struct {
    GLECMA_RealmOptions known;
    unsigned char later[8];
  } longer = {GLECMA_REALM_OPTIONS_INIT, {0}};
  longer.known.size = sizeof(longer);
  longer.known.zone = db.zone("Asia/Tokyo");
  EXPECT_EQ(glecma_realm_zone(a, make_with(a, &longer.known)), longer.known.zone);
  longer.later[7] = 1;
  GLECMA_Handle none = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, &longer.known, &none, nullptr), GLECMA_ERR_INVALID);
  GLECMA_RealmOptions shorter = GLECMA_REALM_OPTIONS_INIT;
  shorter.size = static_cast<uint32_t>(offsetof(GLECMA_RealmOptions, zone)) - 1u;
  EXPECT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, &shorter, &none, nullptr), GLECMA_ERR_INVALID);
}

/* Two realms of one agent ask about one instant in turn: each answers for its own zone, however often it was asked. */
TEST(DateRealm, EachRealmsCacheIsItsOwn) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  ZoneDb db;
  GLECMA_RealmOptions tokyo = with(db.zone("Asia/Tokyo"), nullptr), york = with(db.zone("America/New_York"), nullptr);
  const GLECMA_Handle one = make_with(a, &tokyo), other = make_with(a, &york);
  for (int i = 0; i < 2; i++) {
    EXPECT_EQ(glecma_date_offset_at(glecma_realm_local_zone(a, one), 0), 9 * 3600);
    EXPECT_EQ(glecma_date_offset_at(glecma_realm_local_zone(a, other), 0), -5 * 3600);
  }
  EXPECT_EQ(glecma_realm_local_zone(a, make_with(a, nullptr)).zone, nullptr);
  EXPECT_EQ(glecma_date_offset_at(glecma_realm_local_zone(a, GLECMA_NO_HANDLE), 0), 0);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
