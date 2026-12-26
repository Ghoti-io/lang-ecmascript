// SPDX-License-Identifier: LGPL-3.0-only
//
// The time zones the Date tests run on: chron's embedded database, so that no test reads the machine's zone files, and
// zones built from TZif bytes of the test's own, which stand for another release of the data.

#ifndef GHOTI_IO_GLECMA_TESTS_DATE_ZONES_H
#define GHOTI_IO_GLECMA_TESTS_DATE_ZONES_H

#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace glecma_test {

struct ZoneDb {
  GCHRON_ZoneDb * db = nullptr;
  ZoneDb() { EXPECT_EQ(gchron_zonedb_embedded(nullptr, nullptr, &db), GCHRON_OK); }
  ~ZoneDb() { gchron_zonedb_destroy(db); }
  ZoneDb(const ZoneDb &) = delete;
  ZoneDb & operator=(const ZoneDb &) = delete;
  const GCHRON_Zone * zone(const char * id) {
    const GCHRON_Zone * z = nullptr;
    EXPECT_EQ(gchron_zonedb_zone(db, id, &z), GCHRON_OK) << id;
    return z;
  }
};

// A database of one zone that is `offset_sec` ahead of UTC at every time, under the name given: a TZif file of
// version 1 with one type and no transition.
struct OneZoneDb {
  GCHRON_ZoneDb * db = nullptr;
  const GCHRON_Zone * zone = nullptr;
  OneZoneDb(const char * id, int32_t offset_sec) {
    std::vector<uint8_t> blob = {'T', 'Z', 'i', 'f', 0};
    blob.resize(20, 0);
    auto be32 = [&blob](uint32_t v) {
      for (int shift = 24; shift >= 0; shift -= 8) {
        blob.push_back(static_cast<uint8_t>(v >> shift));
      }
    };
    for (uint32_t count : {0u, 0u, 0u, 0u, 1u, 4u}) { // isut, isstd, leap, time, type, char
      be32(count);
    }
    be32(static_cast<uint32_t>(offset_sec));
    blob.push_back(0);
    blob.push_back(0);
    for (char c : {'T', 'S', 'T', '\0'}) {
      blob.push_back(static_cast<uint8_t>(c));
    }
    EXPECT_EQ(gchron_zonedb_memory(blob.data(), blob.size(), id, nullptr, nullptr, &db), GCHRON_OK);
    if (db != nullptr) {
      EXPECT_EQ(gchron_zonedb_zone(db, id, &zone), GCHRON_OK);
    }
  }
  ~OneZoneDb() { gchron_zonedb_destroy(db); }
  OneZoneDb(const OneZoneDb &) = delete;
  OneZoneDb & operator=(const OneZoneDb &) = delete;
};

// A clock that says one instant.
struct FixedClock {
  GCHRON_FixedClock fixed;
  FixedClock(int64_t sec, int32_t nsec = 0) { EXPECT_EQ(gchron_clock_fixed(GCHRON_Instant{sec, nsec}, &fixed), GCHRON_OK); }
  const GCHRON_Clock * get() const { return &fixed.clock; }
};

} // namespace glecma_test

#endif
