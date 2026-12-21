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

// The [[IsHTMLDDA]] internal slot (Annex B.3.6): an object that has it answers "undefined" to `typeof`, false to
// ToBoolean, and is loosely equal to null and undefined; every other operation treats it as the ordinary object it is.
// The programs run in both tiers' shared helpers (the interpreter's, the environment's, the conversions') and in the
// dialect, whose `typeof` is the edition's Type(v) and so sees an object.

#include "../script_machine.h"

#include "object/host.h"
#include "object/methods.h"

using namespace glecma_test;

namespace {

GLECMA_Result dda_call(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, GLECMA_NULL, failure);
}

GLECMA_HostType make_type(const char * name, uint32_t flags, bool callable) {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.flags = flags;
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  if (callable) {
    t.table.methods.call = dda_call;
  }
  return t;
}

// A machine whose global `d` is an [[IsHTMLDDA]] object, `h` a host object of a type without the slot, and `o` an
// ordinary object.
struct DdaMachine {
  Machine m;
  GLECMA_Handle dda = GLECMA_NO_HANDLE, plain_host = GLECMA_NO_HANDLE;

  static GLECMA_HostType & Dda() {
    static GLECMA_HostType t = make_type("test_htmldda", GLECMA_HOST_IS_HTMLDDA, true);
    return t;
  }
  static GLECMA_HostType & NotDda() {
    static GLECMA_HostType t = make_type("test_not_htmldda", 0, true);
    return t;
  }

  void Define(const char * name, GLECMA_Handle value) {
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
    GLECMA_PropertyDescriptor d{};
    d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    d.writable = d.enumerable = d.configurable = true;
    d.value = value;
    bool ok = false;
    ASSERT_EQ(glecma_object_define_own_property(m.w.agent, global, name_key(m.w.agent, name), &d, &ok, nullptr),
        GLECMA_OK);
    ASSERT_TRUE(ok);
  }

  DdaMachine() {
    GLECMA_Agent * a = m.w.agent;
    uint32_t dda_type = 0, plain_type = 0;
    EXPECT_EQ(glecma_host_type_register(a, &Dda().header, &dda_type, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_type_register(a, &NotDda().header, &plain_type, nullptr), GLECMA_OK);
    GLECMA_Handle proto = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, nullptr, nullptr),
        GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, dda_type, proto, &dda, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, plain_type, proto, &plain_host, nullptr), GLECMA_OK);
    Define("d", dda);
    Define("h", plain_host);
  }
};

// Each program ends in a string of everything it observed.
struct Program {
  const char * name;
  const char * source;
  const char * answer;
};

const Program programs[] = {
    {"typeof", "typeof d + '/' + typeof h + '/' + typeof {} + '/' + typeof function () {} + '/' + typeof null",
        "undefined/function/object/function/object"},
    {"not", "[!d, !!d, !h, !{}].join()", "true,false,false,false"},
    {"conditional", "[d ? 'y' : 'n', h ? 'y' : 'n', (d && 1), (d || 2) === 2].join()", "n,y,[object Function],true"},
    {"branches",
        "var r = []; if (d) r.push('if'); else r.push('else'); while (d) { r.push('while'); break; } "
        "for (var i = 0; d && i < 1; i++) r.push('for'); do { r.push('do'); } while (d); r.join()",
        "else,do"},
    {"loosely-equal-null-and-undefined",
        "[d == null, null == d, d == undefined, undefined == d, d != null, d != undefined, h == null, null == h].join()",
        "true,true,true,true,false,false,false,false"},
    {"loosely-equal-nothing-else",
        "[d == 0, 0 == d, d == '', d == false, d == 'undefined', d == NaN, d == {}, d == d, d === d].join()",
        "false,false,false,false,false,false,false,true,true"},
    {"strictly-equal-and-nullish-tests-are-by-value",
        "[d === null, d === undefined, d == null, (d ?? 'dflt') === d, d?.x, typeof (d ?? 1)].join()",
        "false,false,true,true,,undefined"},
    {"descriptor-fields-are-converted-to-boolean",
        "var o = {}; Object.defineProperty(o, 'p', {value: 1, writable: d, enumerable: d, configurable: d});"
        " var x = Object.getOwnPropertyDescriptor(o, 'p'); [x.writable, x.enumerable, x.configurable].join()",
        "false,false,false"},
    {"an-ordinary-object-for-everything-else",
        "var r = []; r.push(Object.getPrototypeOf(d) === Object.prototype);"
        " r.push(Object.defineProperty(d, 'k', {value: 7, configurable: true}) === d); r.push(d.k);"
        " r.push(Object.prototype.hasOwnProperty.call(d, 'k')); r.push(Object.getOwnPropertyDescriptor(d, 'k').value);"
        " r.push(Object.prototype.toString.call(d)); r.push('k' in d); r.push(delete d.k); r.push('k' in d);"
        " r.push(d instanceof Object); r.push(Object.isExtensible === undefined || Object.isExtensible(d)); r.join()",
        "true,true,7,true,7,[object Function],true,true,false,true,true"},
    {"a-callable-with-the-answer-null", "[d(), d(''), Function.prototype.call.call(d)].join()",
        ",,"},
    {"the-dialects-typeof-is-the-types-test",
        // Built-ins decide object, function and undefined by the edition's Type: define a property on it, take its
        // descriptor, set its prototype and read it as a receiver, none of which an "undefined" would allow.
        "var r = []; r.push(Object.getOwnPropertyDescriptor(d, 'nothing') === undefined);"
        " r.push(Object.getPrototypeOf(d) === Object.prototype); Object.defineProperty(d, 'q', {get() { return 5; }});"
        " r.push(d.q); r.join()",
        "true,true,5"},
};

}  // namespace

TEST(HtmlDda, TheSlotIsKnownOnlyToTheTypeThatHasIt) {
  DdaMachine d;
  GLECMA_Agent * a = d.m.w.agent;
  EXPECT_TRUE(glecma_value_is_htmldda(a, get(a, d.dda)));
  EXPECT_FALSE(glecma_value_is_htmldda(a, get(a, d.plain_host))) << "a host object of a type without the flag";
  EXPECT_FALSE(glecma_value_is_htmldda(a, GLECMA_UNDEFINED));
  EXPECT_FALSE(glecma_value_is_htmldda(a, GLECMA_NULL));
  EXPECT_FALSE(glecma_value_is_htmldda(a, GLECMA_TRUE));
  EXPECT_FALSE(glecma_value_is_htmldda(a, glecma_number(0)));
  GLECMA_Handle plain = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_intrinsic(a, d.m.realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_new(a, GLECMA_OBJECT_TYPE_ORDINARY, proto, &plain, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_value_is_htmldda(a, get(a, plain)));
}

TEST(HtmlDda, ADescriptorWithAnUnknownFlagIsStillRefused) {
  GLECMA_HostType t = make_type("test_bad_flag", 0x8u, false);
  EXPECT_EQ(glecma_host_type_table(&t.header), nullptr);
  GLECMA_HostType ok = make_type("test_ok_flags", GLECMA_HOST_IS_HTMLDDA | GLECMA_HOST_REFUSES_PRIVATE, false);
  EXPECT_NE(glecma_host_type_table(&ok.header), nullptr);
}

TEST(HtmlDda, EveryProgramAnswersWhatAnnexB36Says) {
  for (const Program & p : programs) {
    DdaMachine d;
    Ran r = d.m.Run(p.source);
    EXPECT_EQ(r.result, GRCORE_OK) << p.name << (r.result == GRCORE_ERR_GUEST ? " threw: " + d.m.ThrownText(r.thrown) : "");
    EXPECT_EQ(r.text, p.answer) << p.name;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
