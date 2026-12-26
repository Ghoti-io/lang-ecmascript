// SPDX-License-Identifier: LGPL-3.0-only
//
// The arithmetic of time values and local time (clause 21.4.1). Local time is checked against a second calculation here,
// which searches the offsets a zone has around a transition one by one and does not ask chron which instants a wall-clock
// reading names.

#include "../date_zones.h"

#include "date/date.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <vector>

using namespace glecma_test;

namespace {

int32_t offset_at(const GCHRON_Zone * zone, int64_t sec) {
  GCHRON_ZoneInfo info{};
  EXPECT_EQ(gchron_zone_offset_at(zone, GCHRON_Instant{sec, 0}, &info), GCHRON_OK);
  return info.offset_sec;
}

// The instant a local time names by the edition's rule, found among the offsets given: the earliest instant whose offset
// makes it, else the reading under the offset in force before the transition.
double expected_utc(const GCHRON_Zone * zone, int64_t local_ms, const std::set<int32_t> & offsets, int32_t before) {
  bool found = false;
  int64_t best = 0;
  for (int32_t offset : offsets) {
    const int64_t instant = local_ms - static_cast<int64_t>(offset) * 1000;
    const int64_t sec = (instant - (instant < 0 ? 999 : 0)) / 1000;
    if (offset_at(zone, sec) == offset && (!found || instant < best)) {
      found = true;
      best = instant;
    }
  }
  return static_cast<double>(found ? best : local_ms - static_cast<int64_t>(before) * 1000);
}

GLECMA_LocalZone uncached(const GCHRON_Zone * zone) {
  return GLECMA_LocalZone{zone, nullptr};
}

double utc_ms(int year, int month, int day, int hour = 0, int minute = 0, int second = 0) {
  return glecma_date_make_date(glecma_date_make_day(year, month - 1, day), glecma_date_make_time(hour, minute, second, 0));
}

const double nan_value = std::nan("");

} // namespace

TEST(DateMath, ClippingGivesAnIntegralTimeValueOrNaNAndNeverMinusZero) {
  EXPECT_EQ(glecma_date_clip(8.64e15), 8.64e15);
  EXPECT_EQ(glecma_date_clip(-8.64e15), -8.64e15);
  EXPECT_TRUE(std::isnan(glecma_date_clip(8.64e15 + 2)));
  EXPECT_TRUE(std::isnan(glecma_date_clip(-8.64e15 - 2)));
  EXPECT_TRUE(std::isnan(glecma_date_clip(HUGE_VAL)));
  EXPECT_TRUE(std::isnan(glecma_date_clip(nan_value)));
  EXPECT_EQ(glecma_date_clip(-1.9), -1.0);
  for (double zero : {-0.0, -0.4, 0.4}) {
    EXPECT_EQ(glecma_date_clip(zero), 0.0);
    EXPECT_FALSE(std::signbit(glecma_date_clip(zero))) << zero;
  }
}

TEST(DateMath, ADayIsMadeOfAnyMonthAndAnyDayWithinTheBounds) {
  EXPECT_EQ(glecma_date_make_day(1970, 0, 1), 0.0);
  EXPECT_EQ(glecma_date_make_day(1970, 12, 1), 365.0);
  EXPECT_EQ(glecma_date_make_day(1970, -1, 31), -1.0);
  EXPECT_EQ(glecma_date_make_day(1970.9, 0.9, 1.9), 0.0);
  EXPECT_EQ(glecma_date_make_day(1970, -0.5, 1), 0.0) << "a month is truncated before it is divided";
  // The smallest time value is 20 April -271821, and 1 April of that year is out of range.
  EXPECT_EQ(glecma_date_make_day(-271821, 3, 20), -1e8);
  EXPECT_EQ(glecma_date_make_day(275760, 8, 13), 1e8);
  // Days that come back into range from far away.
  EXPECT_EQ(glecma_date_make_day(1000000, 0, 1) - glecma_date_make_day(1000000, 0, 1 - 3e8), 3e8);
  EXPECT_TRUE(std::isfinite(glecma_date_make_day(-1000000, 0, 1)));
  EXPECT_TRUE(std::isfinite(glecma_date_make_day(0, 1e7, 1)));
  EXPECT_TRUE(std::isfinite(glecma_date_make_day(0, -1e7, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(1000001, 0, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(-1000001, 0, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(0, 1e7 + 1, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(0, -1e8, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(9007199254740992.0, 0, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(1e300, 0, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(0, HUGE_VAL, 1)));
  EXPECT_TRUE(std::isnan(glecma_date_make_day(0, 0, nan_value)));
  EXPECT_TRUE(std::isnan(glecma_date_make_time(nan_value, 0, 0, 0)));
  EXPECT_EQ(glecma_date_make_time(-1.5, 0, 0, 0), -3600000.0);
  EXPECT_EQ(glecma_date_full_year(0), 1900.0);
  EXPECT_EQ(glecma_date_full_year(99.9), 1999.0);
  EXPECT_EQ(glecma_date_full_year(-0.5), 1900.0);
  EXPECT_EQ(glecma_date_full_year(100), 100.0);
  EXPECT_EQ(glecma_date_full_year(-1), -1.0);
  EXPECT_TRUE(std::isnan(glecma_date_full_year(nan_value)));
}

TEST(DateMath, TheFieldsOfATimeValueAreThoseItWasMadeOfToBothEndsOfTheRange) {
  GLECMA_DateFields f{};
  glecma_date_fields(0, &f);
  EXPECT_EQ(f.year, 1970);
  EXPECT_EQ(f.weekday, 4) << "a Thursday";
  glecma_date_fields(-1, &f);
  EXPECT_EQ(f.year, 1969);
  EXPECT_EQ(f.month, 11);
  EXPECT_EQ(f.day, 31);
  EXPECT_EQ(f.weekday, 3);
  EXPECT_EQ(f.hour, 23);
  EXPECT_EQ(f.millisecond, 999);
  for (double t = -8.64e15; t <= 8.64e15; t += 3.1415926e12) {
    const double v = glecma_date_clip(t);
    glecma_date_fields(v, &f);
    ASSERT_EQ(glecma_date_make_date(glecma_date_make_day(f.year, f.month, f.day),
                  glecma_date_make_time(f.hour, f.minute, f.second, f.millisecond)),
        v);
    ASSERT_EQ(f.weekday, static_cast<int>(std::fmod(std::fmod(std::floor(v / 86400000) + 4, 7) + 7, 7))) << v;
  }
  glecma_date_fields(8.64e15, &f);
  EXPECT_EQ(f.year, 275760);
  EXPECT_EQ(f.month, 8);
  EXPECT_EQ(f.day, 13);
  glecma_date_fields(-8.64e15, &f);
  EXPECT_EQ(f.year, -271821);
  EXPECT_EQ(f.month, 3);
  EXPECT_EQ(f.day, 20);
}

// Both ends of the range and one past, in UTC and in zones ahead of it and behind it.
TEST(DateMath, LocalTimeHoldsAtBothEndsOfTheRange) {
  ZoneDb db;
  EXPECT_EQ(glecma_date_local_time(uncached(nullptr), 8.64e15), 8.64e15);
  EXPECT_EQ(glecma_date_utc(uncached(nullptr), 8.64e15 + 1), 8.64e15 + 1);
  for (const char * id : {"Pacific/Auckland", "America/New_York", "Pacific/Apia", "Etc/GMT+12", "Pacific/Kiritimati"}) {
    const GCHRON_Zone * zone = db.zone(id);
    for (double t : {8.64e15, -8.64e15}) {
      GLECMA_ZoneCache cache{};
      const GLECMA_LocalZone local{zone, &cache};
      const double at = glecma_date_local_time(local, t);
      EXPECT_EQ(at, t + offset_at(zone, static_cast<int64_t>(t / 1000)) * 1000.0) << id << " " << t;
      // UTC takes a local time outside the range of time values, by up to the offset.
      EXPECT_EQ(glecma_date_utc(local, at), t) << id << " " << t;
      EXPECT_EQ(glecma_date_utc(uncached(zone), at), t) << id << " " << t;
      EXPECT_TRUE(std::isnan(glecma_date_clip(glecma_date_utc(uncached(zone), at + (t > 0 ? 1 : -1))))) << id << ": one past";
    }
    EXPECT_TRUE(std::isnan(glecma_date_utc(uncached(zone), 8.64e15 + 86400001.0))) << id;
    EXPECT_TRUE(std::isnan(glecma_date_utc(uncached(zone), nan_value))) << id;
    EXPECT_TRUE(std::isnan(glecma_date_utc(uncached(zone), -HUGE_VAL))) << id;
  }
}

// A day that did not exist, by name: each is read with the offset before the transition.
TEST(DateMath, ADayAZoneSkippedIsReadWithTheOffsetBeforeIt) {
  ZoneDb db;
  const struct {
    const char * id;
    int year, month, day;
    int before_hours;
  } rows[] = {
      {"Pacific/Apia", 2011, 12, 30, -10},
      {"Pacific/Kwajalein", 1993, 8, 20, -12},
      {"Asia/Manila", 1844, 12, 31, 0},
  };
  for (const auto & row : rows) {
    const GCHRON_Zone * zone = db.zone(row.id);
    const double local = utc_ms(row.year, row.month, row.day, 12);
    const int32_t before = offset_at(zone, static_cast<int64_t>(local / 1000) - 2 * 86400);
    const int32_t after = offset_at(zone, static_cast<int64_t>(local / 1000) + 2 * 86400);
    ASSERT_EQ(after - before, 86400) << row.id << ": the database has the day";
    EXPECT_EQ(glecma_date_utc(uncached(zone), local), local - before * 1000.0) << row.id;
  }
}

// Every transition of every zone: the instants around it, and the local times around it under both offsets, which are
// the edges of its gap or overlap.
TEST(DateMath, EveryTransitionOfEveryZoneIsReadByTheEditionsRule) {
  ZoneDb db;
  const char * const * ids = nullptr;
  size_t count = 0;
  ASSERT_EQ(gchron_zonedb_list(db.db, &ids, &count), GCHRON_OK);
  ASSERT_GT(count, 400u);
  std::vector<std::string> names(ids, ids + count);
  size_t transitions = 0, gaps = 0, overlaps = 0;
  for (const std::string & id : names) {
    const GCHRON_Zone * zone = db.zone(id.c_str());
    // The transitions from 1800 to 2100, past which a rule repeats.
    std::vector<int64_t> at;
    GCHRON_Instant from{-5364662400, 0};
    GCHRON_Transition t{};
    while (gchron_zone_next_transition(zone, from, &t) == GCHRON_OK && t.at.sec < 4102444800) {
      at.push_back(t.at.sec);
      from = t.at;
    }
    GLECMA_ZoneCache cache{};
    const GLECMA_LocalZone cached{zone, &cache};
    for (size_t i = 0; i < at.size(); i++) {
      std::set<int32_t> near;
      for (size_t j = i >= 3 ? i - 3 : 0; j < at.size() && j <= i + 3; j++) {
        near.insert(offset_at(zone, at[j] - 1));
        near.insert(offset_at(zone, at[j]));
      }
      const int32_t before = offset_at(zone, at[i] - 1), after = offset_at(zone, at[i]);
      transitions++;
      gaps += after > before;
      overlaps += after < before;
      for (int64_t d : {-1000, -1, 0, 1, 1000}) {
        const int64_t instant = at[i] * 1000 + d;
        const int32_t want = offset_at(zone, (instant - (instant < 0 ? 999 : 0)) / 1000);
        // The cached and the searched offset, and the cache asked again at the far side of its interval.
        ASSERT_EQ(glecma_date_offset_at(cached, static_cast<double>(instant)), want) << id << " " << instant;
        ASSERT_EQ(glecma_date_offset_at(uncached(zone), static_cast<double>(instant)), want) << id << " " << instant;
      }
      for (int32_t offset : {before, after}) {
        for (int64_t d : {-1000, -1, 0, 1, 1000}) {
          const int64_t local = (at[i] + offset) * 1000 + d;
          // The offset in force before the transition that skips a time is the one before this transition.
          const double want = expected_utc(zone, local, near, before);
          ASSERT_EQ(glecma_date_utc(uncached(zone), static_cast<double>(local)), want) << id << " " << local;
          (void)glecma_date_offset_at(cached, want);
          ASSERT_EQ(glecma_date_utc(cached, static_cast<double>(local)), want) << id << " " << local << " cached";
        }
      }
    }
    // Far inside the widest interval, and at its two ends.
    for (size_t i = 0; i + 1 < at.size(); i++) {
      if (at[i + 1] - at[i] < 10 * 86400) {
        continue;
      }
      for (int64_t sec : {at[i] + 86400, at[i] + 3 * 86400, at[i + 1] - 3 * 86400, at[i + 1] - 86400}) {
        const int32_t offset = offset_at(zone, sec);
        (void)glecma_date_offset_at(cached, sec * 1000.0);
        const double local = sec * 1000.0 + offset * 1000.0;
        ASSERT_EQ(glecma_date_utc(cached, local), glecma_date_utc(uncached(zone), local)) << id << " " << sec;
      }
      break;
    }
  }
  EXPECT_GT(transitions, 30000u);
  EXPECT_GT(gaps, 10000u);
  EXPECT_GT(overlaps, 10000u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
