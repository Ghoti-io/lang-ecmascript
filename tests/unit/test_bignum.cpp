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

// The incremental BigInt kernels (documentation/design.md, "Incremental kernels") and the operators over them: a large
// multiply, divide, remainder, power and conversion of a text is many calls of a kernel, each of at most the stated
// work; a pause between any two resumes to the same answer; an allocation refused at any of them changes nothing; and a
// result of exactly the `bigint_bits` cap is made, and one of a bit more is a RangeError.

#include "../script_machine.h"

#include "bigint/bigint.h"
#include "bigint/progress.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "interp/kernel.h"

#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <vector>

using namespace glecma_test;

namespace {

// An agent whose cap on a BigInt is `bits`.
WorldConfig capped(uint64_t bits) {
  WorldConfig c;
  c.engine_options = [bits](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_BIGINT_BITS, bits), GLECMA_OK);
  };
  return c;
}

enum { MUL = 2, DIV, MOD, EXP };

// The BigInt 2^bits - 1, or 2^(bits - 1) for a single one.
GLECMA_Handle integer(GLECMA_Agent * agent, uint64_t bits, bool ones = true, bool negative = false) {
  std::vector<uint32_t> limbs(static_cast<size_t>((bits + 31u) / 32u), ones ? 0xFFFFFFFFu : 0u);
  const uint32_t top = static_cast<uint32_t>((bits - 1u) % 32u);
  limbs.back() = ones ? 0xFFFFFFFFu >> (31u - top) : UINT32_C(1) << top;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_limbs(agent, negative, limbs.data(), limbs.size(), &h, nullptr), GLECMA_OK);
  return h;
}

struct Driven {
  GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  uint64_t calls = 0;
  uint64_t most = 0; // the most work of one call
};

// A kernel called until it is done, each time with the progress it last answered. A collection between two calls moves
// what it may.
Driven drive(World & w, const char * id, std::vector<GLECMA_Handle> args, bool collect_between = false) {
  Driven d;
  const GLECMA_KernelInfo * info = glecma_kernel_info(glecma_kernel_find(id));
  args.push_back(hold(w.agent, GLECMA_UNDEFINED));
  EXPECT_EQ(args.size(), info->arity) << id;
  d.value = hold(w.agent, GLECMA_UNDEFINED);
  for (;;) {
    Scope scope(w.agent);
    GLECMA_KernelCall call = {w.agent, args.data(), static_cast<uint32_t>(args.size()), GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
    d.status = info->fn(&call);
    d.calls++;
    d.most = std::max(d.most, call.work_total);
    if (d.status != GLECMA_KSTATUS_MORE && d.status != GLECMA_KSTATUS_DONE) {
      return d;
    }
    const GLECMA_Value v = get(w.agent, call.result);
    EXPECT_EQ(glecma_progress_of(w.agent, v) != nullptr, d.status == GLECMA_KSTATUS_MORE) << id << " call " << d.calls;
    EXPECT_EQ(glecma_handle_set(w.agent, d.status == GLECMA_KSTATUS_MORE ? args.back() : d.value, v), GLECMA_OK);
    if (d.status == GLECMA_KSTATUS_DONE) {
      return d;
    }
    if (collect_between && d.calls % 16 == 1) {
      EXPECT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    }
  }
}

bool equal(World & w, GLECMA_Handle a, GLECMA_Handle b) {
  return glecma_bigint_value_equal(get(w.agent, a), get(w.agent, b));
}

// A key that votes to pause at every poll.
void pause_poll(GRCORE_Context *, void * value, GRCORE_PollCall * call) {
  ++*static_cast<uint64_t *>(value);
  (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
}

const GRCORE_Key pause_key = GRCORE_KEY_INIT("test bignum pause", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    pause_poll, nullptr, nullptr, nullptr, nullptr);

void install(Machine & m, uint64_t & polls) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &pause_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(m.w.ctx, &pause_key, &polls), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

// Each operator and conversion over operands of several increments, checked by an identity that uses other operations:
// what a wrong step, a lost stretch of a copy or a stale operand would break.
const char * const identities[] = {
    // multiply against divide and remainder; and a product that fills its room against one that does not
    "var a = (1n << 60000n) - 12345n, b = (1n << 41000n) + 77n, p = a * b; p / a === b && p / b === a && p % a === 0n && (p + 5n) % a === 5n;",
    "var a = -((1n << 90001n) - 1n), b = (1n << 30011n) - 3n; var q = a / b, r = a % b; q * b + r === a && r <= 0n && -r < b;",
    // a remainder that is far shorter than its room
    "var b = (1n << 50000n) + 1n; (b * ((1n << 50000n) - 1n) + 9n) % b === 9n;",
    // a power against squarings, and a power of two against a shift
    "var x = 3n ** 40000n; x === (3n ** 20000n) * (3n ** 20000n) && (-3n) ** 40001n === -3n * x && 2n ** 100000n === 1n << 100000n;",
    // the two directions of a text, in a radix that is no power of two and in one that is
    "var x = 7n ** 20000n, s = x.toString(); BigInt(s) === x && BigInt('-' + s) === -x && BigInt('  ' + s + '\\n') === x && s.length === 16902;",
    "var x = (1n << 70000n) - 987654321n, s = x.toString(16); BigInt('0x' + s) === x && s.length === 17500 && (-x).toString(36).length === 13541;",
    // string concatenation and the comparisons with a string
    "var x = 10n ** 9000n; var s = 'v' + x; var t = x + 'v'; s.length === 9002 && t.length === 9002 && `${x}`.length === 9001 && String(-x).length === 9002;",
    "var x = 10n ** 9000n, s = '' + x; s == x && !(s != x) && x == s && !(s < x) && s <= x && s >= x && x >= s && !(x > s)"
    " && ('9' + s) > x && x < ('9' + s) && !((s + 'z') == x) && (s + 'z') != x && !((s + 'z') < x) && !((s + 'z') >= x);",
    // asIntN and asUintN against arithmetic
    "var x = 5n ** 30000n, m = 1n << 50000n; BigInt.asUintN(50000, x) === x % m && BigInt.asUintN(50000, -x) === m - x % m"
    " && (BigInt.asIntN(50000, x) - x) % m === 0n && BigInt.asIntN(50000, x) < m / 2n && BigInt.asIntN(50000, x) >= -m / 2n;",
};

}  // namespace

TEST(Bignum, EveryIdentityHoldsWithEveryPauseTaken) {
  for (const char * source : identities) {
    for (bool general : {false, true}) {
      Machine m;
      glecma_agent_set_slow_paths_only(m.w.agent, general);
      EXPECT_EQ(Eval(m, source), "true") << source;
    }
    if (tortured()) {
      continue;
    }
    Machine m;
    uint64_t polls = 0;
    install(m, polls);
    EXPECT_EQ(Eval(m, source), "true") << source << " paused at every poll";
    EXPECT_GT(m.pauses, 0u) << source;
  }
}

// The work of one call is at most the bound, however large the operands, and the count of the calls grows with the work.
TEST(Bignum, OneCallDoesAtMostTheStatedWork) {
  const uint64_t cap = tortured() ? 1u << 15 : 1u << 20;
  World w(capped(cap));
  Scope scope(w.agent);
  ASSERT_EQ(glecma_interp_setup(w.agent, nullptr), GLECMA_OK);
  const auto number = [&](double d) { return hold(w.agent, glecma_number(d)); };
  const auto check = [&](const char * id, const char * what, std::vector<GLECMA_Handle> args) {
    Driven d = drive(w, id, std::move(args), true);
    EXPECT_EQ(d.status, GLECMA_KSTATUS_DONE) << what;
    EXPECT_LE(d.most, static_cast<uint64_t>(GLECMA_KERNEL_INCREMENT_BOUND)) << what;
    EXPECT_GE(d.calls, tortured() ? 2u : 30u) << what;
    return d;
  };
  GLECMA_Handle half = integer(w.agent, cap / 2u), whole = integer(w.agent, cap), third = integer(w.agent, cap / 3u);
  // (2^n - 1)^2 is of 2n bits, the cap's.
  Driven square = check("bigint_arith", "multiply", {number(MUL), half, half});
  EXPECT_EQ(glecma_bigint_value_bit_length(get(w.agent, square.value)), cap);
  EXPECT_TRUE(equal(w, check("bigint_arith", "divide", {number(DIV), square.value, half}).value, half));
  EXPECT_EQ(glecma_bigint_value_sign(get(w.agent, check("bigint_arith", "remainder", {number(MOD), square.value, half}).value)), 0);
  (void)check("bigint_arith", "remainder by a third", {number(MOD), whole, third});
  GLECMA_Handle three = GLECMA_NO_HANDLE, exponent = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_bigint_from_int64(w.agent, 3, &three, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_bigint_from_int64(w.agent, static_cast<int64_t>(cap / 2u), &exponent, nullptr), GLECMA_OK);
  (void)check("bigint_arith", "power", {number(EXP), three, exponent});
  for (double radix : {10.0, 16.0, 36.0}) {
    Driven text = check("bigint_to_string", "to a text", {whole, number(radix)});
    if (radix == 10.0) {
      EXPECT_TRUE(equal(w, check("bigint_from_string", "from a text", {text.value}).value, whole));
    }
  }
}

// At the cap and a bit past it, for every operation that can widen its operands; the answer of the last one below.
TEST(Bignum, TheCapIsMadeAndOnePastIsARangeError) {
  Machine m(capped(1000));
  const struct {
    const char * at;   // true, with a result of exactly the cap
    const char * past; // a RangeError
  } rows[] = {
      {"(2n ** 999n) > 0n", "2n ** 1000n"},
      {"(-2n) ** 999n < 0n", "(-2n) ** 1000n"},
      {"(1n << 499n) * (1n << 500n) === 1n << 999n", "(1n << 500n) * (1n << 500n)"},
      {"1n << 999n > 0n", "1n << 1000n"},
      {"1n >> -999n > 0n", "1n >> -1000n"},
      {"(1n << 999n) - 1n + (1n << 999n) > 0n", "(1n << 999n) + (1n << 999n)"},
      {"-(1n << 999n) - ((1n << 999n) - 1n) < 0n", "-(1n << 999n) - (1n << 999n)"},
      {"BigInt.asUintN(1000, -1n) === (1n << 999n) - 1n + (1n << 999n)", "BigInt.asUintN(1001, -1n)"},
      {"BigInt.asUintN(2000, 5n) === 5n && BigInt.asIntN(2000, -5n) === -5n", "BigInt.asUintN(9007199254740991, -1n)"},
      {"BigInt('0x' + (1n << 999n).toString(16)) === 1n << 999n", "BigInt('0x' + (1n << 999n).toString(16) + '0')"},
      {"BigInt('0b' + (1n << 999n).toString(2)) === 1n << 999n", "BigInt('0b' + (1n << 999n).toString(2) + '0')"},
      {"BigInt((1n << 999n) + '') === 1n << 999n", "BigInt((1n << 999n) + '0')"},
      {"BigInt(2 ** 999) === 1n << 999n", "BigInt(2 ** 1000)"},
      {"~(((1n << 999n) - 1n + (1n << 999n)) - 1n) < 0n", "~((1n << 999n) - 1n + (1n << 999n))"},
      {"var x = (1n << 999n) - 2n + (1n << 999n); ++x > 0n", "var x = (1n << 999n) - 1n + (1n << 999n); ++x"},
      {"((1n << 999n) - 1n + (1n << 999n)).toString(2).length === 1000", "1n << (1n << 200n)"},
      {"(1n << 999n) >> 998n === 2n && 0n << (1n << 900n) === 0n && 5n >> (1n << 900n) === 0n && -5n >> (1n << 900n) === -1n", "1n << (1n << 900n)"},
      {"1n ** (1n << 900n) === 1n && 0n ** (1n << 900n) === 0n && (-1n) ** ((1n << 900n) + 1n) === -1n", "2n ** (1n << 900n)"},
  };
  for (const auto & row : rows) {
    EXPECT_EQ(Eval(m, std::string(row.at) + ";"), "true") << row.at;
    std::string past = row.past, setup;
    if (size_t semi = past.find("; "); semi != std::string::npos) {
      setup = past.substr(0, semi + 2);
      past = past.substr(semi + 2);
    }
    EXPECT_EQ(Eval(m, setup + "var e; try { " + past + "; e = 'made'; } catch (x) { e = x.name + ':' + x.constructor.name; } e;"),
        "RangeError:RangeError")
        << row.past;
  }
}

// A refusal at each allocation of a program of large operations: the instruction runs again and the answer is the same.
TEST(Bignum, ARefusalAtAnyAllocationChangesNothing) {
  const std::string source = "var a = 7n ** 3000n, b = (1n << 5000n) - 1n; var s = '' + a * b; BigInt(s) / b === a && s == a * b && (a * b) % a === 0n;";
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    uint64_t unwound = 0, paused = 0;
    for (uint64_t at = 1, clean = 0; clean < 4 && at < 3000; at += tortured() ? 13 : 1) {
      WorldConfig c;
      c.reserve = 0;
      Machine m(c);
      const Ran r = m.Run(source, false, kind, at);
      if (r.result == GRCORE_OK) {
        ASSERT_EQ(r.text, "true") << "kind " << kind << " at " << at;
        paused += m.pauses != 0;
        clean = m.pauses == 0 ? clean + 1 : 0;
      } else {
        ASSERT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "kind " << kind << " at " << at;
        EXPECT_TRUE(glecma_value_is_undefined(r.thrown)) << at;
        unwound++;
      }
    }
    EXPECT_GT(kind == GLECMA_FAULT_BUDGET ? paused : unwound, tortured() ? 1u : 20u);
    if (kind == GLECMA_FAULT_BUDGET) {
      EXPECT_GT(paused, 10 * unwound) << "only what a native allocates in its C frame ends a run the budget refused";
    } else {
      EXPECT_EQ(paused, 0u);
    }
  }
}

// The two cells a progress names move and die with it as any traced slot's do, and the tail keeps its bytes.
TEST(Bignum, AProgressSurvivesCollectionAndRelocation) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle p, out, source;
  ASSERT_EQ(glecma_progress_new(w.agent, true, 3, 5, &p, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("written"), 7, &out, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("read"), 4, &source, nullptr), GLECMA_OK);
  GLECMA_Progress * g = glecma_progress_of(w.agent, get(w.agent, p));
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->scratch, 4u) << "an even count, so the bytes after it are aligned";
  std::memset(glecma_progress_scratch(g), 0x5A, 4 * sizeof(GMATH_Limb));
  std::memcpy(glecma_progress_bytes(g), "abcd", 5);
  glecma_progress_set_out(w.agent, g, get(w.agent, out));
  glecma_progress_set_source(w.agent, g, get(w.agent, source));
  ASSERT_EQ(glecma_handle_set(w.agent, out, GLECMA_UNDEFINED), GLECMA_OK);
  ASSERT_EQ(glecma_handle_set(w.agent, source, GLECMA_UNDEFINED), GLECMA_OK);
  for (int i = 0; i < 3; i++) {
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  }
  g = glecma_progress_of(w.agent, get(w.agent, p));
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(string_of(g->out), "written");
  EXPECT_EQ(string_of(g->source), "read");
  EXPECT_STREQ(glecma_progress_bytes(g), "abcd");
  EXPECT_EQ(*reinterpret_cast<unsigned char *>(glecma_progress_scratch(g) + 3), 0x5Au);
  EXPECT_EQ(glecma_progress_of(w.agent, GLECMA_TRUE), nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
