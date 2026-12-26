"use strict";

// The internal dialect: the built-in image's routines, compiled ahead of time by tools/mkimage.c (see
// documentation/design.md, "The internal dialect"). `%Name(...)` is one privileged instruction or one kernel call;
// nothing else may name one, and the tokenizer reads it only here. A routine has no function and no environment:
// it takes its arguments, uses locals, and ends. A function whose name begins with an underscore is a private
// helper; a delegate's routine is named `_routine_` and the delegate's name in src/object/delegates.def.

// ToPrimitive of an object (clause 7.1.1): `hint` is 0 for default, 1 for number and 2 for string.
function _routine_to_primitive(input, hint) {
  const exotic = %GetMethod(input, %WellKnown("Symbol.toPrimitive"));
  if (exotic !== undefined) {
    const name = hint === 0 ? "default" : hint === 1 ? "number" : "string";
    const result = %Call(exotic, input, name);
    if (result === null || (typeof result !== "object" && typeof result !== "function")) {
      return result;
    }
    %Throw("CANNOT_CONVERT_TO_PRIMITIVE");
  }
  // OrdinaryToPrimitive (clause 7.1.1.1)
  const first = hint === 2 ? "toString" : "valueOf";
  const second = hint === 2 ? "valueOf" : "toString";
  const a = input[first];
  if (typeof a === "function") {
    const result = %Call(a, input);
    if (result === null || (typeof result !== "object" && typeof result !== "function")) {
      return result;
    }
  }
  const b = input[second];
  if (typeof b === "function") {
    const result = %Call(b, input);
    if (result === null || (typeof result !== "object" && typeof result !== "function")) {
      return result;
    }
  }
  %Throw("CANNOT_CONVERT_TO_PRIMITIVE");
}

// ToLength of an object (clause 7.1.20): ToNumber, then the integer in [0, 2**53 - 1].
function _routine_to_length(value) {
  const n = +%ToPrimitive(value, 1);
  if (n !== n || n <= 0) {
    return 0;
  }
  if (n >= 9007199254740991) {
    return 9007199254740991;
  }
  return n - (n % 1);
}

// ToPropertyKey of an object (clause 7.1.19): the primitive of the string hint, a symbol as it is, the rest as a
// string.
function _routine_to_property_key(value) {
  const key = %ToPrimitive(value, 2);
  if (typeof key === "symbol") {
    return key;
  }
  return "" + key;
}

// ---- The routines of the object model (src/object/delegates.def) ---------------------------------------------
//
// An object whose type is not the ordinary one answers an internal method with a delegate: the C routine did the
// steps that ran no script and returns the rest of the algorithm here, with the arguments it had reached. Each
// routine is the clause's text from the step the C routine stopped at; `%InternalMethod` dispatches through the
// object's own type, and a descriptor is the object `[[GetOwnProperty]]` answers: no prototype, an own data
// property for each field it has (interp/internal-ops.def).

// A setter called by [[Set]] (clause 10.1.9.2 step 7): the call, then true.
function _routine_call_setter(setter, receiver, value) {
  %Call(setter, receiver, value);
  return true;
}

// OrdinaryGet (clause 10.1.8.1) from step 1, and from step 3.a (the parent's turn) when [[GetOwnProperty]] found none.
function _routine_ordinary_get(O, P, Receiver) {
  const desc = %InternalMethod("GetOwnProperty", O, P);
  if (desc !== undefined) {
    if (%HasProperty(desc, "value")) {
      return desc.value;
    }
    const getter = desc.get;
    if (getter === undefined) {
      return undefined;
    }
    return %Call(getter, Receiver);
  }
  const parent = %InternalMethod("GetPrototypeOf", O);
  if (parent === null) {
    return undefined;
  }
  return %InternalMethod("Get", parent, P, Receiver);
}

function _routine_ordinary_get_parent(O, P, Receiver) {
  const parent = %InternalMethod("GetPrototypeOf", O);
  if (parent === null) {
    return undefined;
  }
  return %InternalMethod("Get", parent, P, Receiver);
}

// OrdinaryHasProperty (clause 10.1.7.1).
function _routine_ordinary_has(O, P) {
  if (%InternalMethod("GetOwnProperty", O, P) !== undefined) {
    return true;
  }
  const parent = %InternalMethod("GetPrototypeOf", O);
  if (parent === null) {
    return false;
  }
  return %InternalMethod("HasProperty", parent, P);
}

function _routine_ordinary_has_parent(O, P) {
  const parent = %InternalMethod("GetPrototypeOf", O);
  if (parent === null) {
    return false;
  }
  return %InternalMethod("HasProperty", parent, P);
}

// OrdinarySet (clause 10.1.9.1) and OrdinarySetWithOwnDescriptor (clause 10.1.9.2).
function _routine_ordinary_set(O, P, V, Receiver) {
  const own = %InternalMethod("GetOwnProperty", O, P);
  if (own === undefined) {
    const parent = %InternalMethod("GetPrototypeOf", O);
    if (parent !== null) {
      return %InternalMethod("Set", parent, P, V, Receiver);
    }
    return %Routine("set_receiver", Receiver, P, V);
  }
  if (%HasProperty(own, "value")) {
    if (own.writable) {
      return %Routine("set_receiver", Receiver, P, V);
    }
    return false;
  }
  const setter = own.set;
  if (setter === undefined) {
    return false;
  }
  %Call(setter, Receiver, V);
  return true;
}

function _routine_ordinary_set_parent(O, P, V, Receiver) {
  const parent = %InternalMethod("GetPrototypeOf", O);
  if (parent !== null) {
    return %InternalMethod("Set", parent, P, V, Receiver);
  }
  return %Routine("set_receiver", Receiver, P, V);
}

// OrdinarySetWithOwnDescriptor steps 2.c to 2.e: the receiver's own property is updated, or created.
function _routine_set_receiver(Receiver, P, V) {
  if (!%Ordinary("IsOrdinaryObject", Receiver)) {
    return false;
  }
  const existing = %InternalMethod("GetOwnProperty", Receiver, P);
  if (existing !== undefined) {
    if (%HasProperty(existing, "get") || %HasProperty(existing, "set") || !existing.writable) {
      return false;
    }
    return %InternalMethod("DefineOwnProperty", Receiver, P, %Ordinary("Descriptor", V, undefined, undefined, 64));
  }
  // CreateDataProperty (clause 7.3.5): { value, writable: true, enumerable: true, configurable: true }
  return %InternalMethod("DefineOwnProperty", Receiver, P, %Ordinary("Descriptor", V, undefined, undefined, 127));
}

// OrdinaryDefineOwnProperty (clause 10.1.6.1): the object's [[GetOwnProperty]] and [[IsExtensible]] are its type's.
function _routine_ordinary_define(O, P, Desc) {
  const current = %InternalMethod("GetOwnProperty", O, P);
  const extensible = %InternalMethod("IsExtensible", O);
  return %Ordinary("ValidateAndApply", O, P, extensible, Desc, current);
}

function _routine_ordinary_define_extensible(O, P, Desc, Current) {
  const extensible = %InternalMethod("IsExtensible", O);
  return %Ordinary("ValidateAndApply", O, P, extensible, Desc, Current);
}

// OrdinaryDelete (clause 10.1.10.1).
function _routine_ordinary_delete(O, P) {
  const desc = %InternalMethod("GetOwnProperty", O, P);
  if (desc === undefined) {
    return true;
  }
  if (desc.configurable) {
    %Ordinary("RemoveOwnProperty", O, P);
    return true;
  }
  return false;
}

// Set(O, P, V, true) (clause 7.3.4).
function _routine_set_or_throw(O, P, V) {
  const ok = %InternalMethod("Set", O, P, V, O);
  if (!ok) {
    %Throw("CANNOT_ASSIGN_READ_ONLY");
  }
  return true;
}

// CreateDataPropertyOrThrow (clause 7.3.7).
function _routine_create_data_property_or_throw(O, P, V) {
  const ok = %InternalMethod("DefineOwnProperty", O, P, %Ordinary("Descriptor", V, undefined, undefined, 127));
  if (!ok) {
    %Throw("CANNOT_REDEFINE_PROPERTY");
  }
  return true;
}

// DefinePropertyOrThrow (clause 7.3.8): the descriptor is the object a caller made of its fields.
function _routine_define_property_or_throw(O, P, Desc) {
  const ok = %InternalMethod("DefineOwnProperty", O, P, Desc);
  if (!ok) {
    %Throw("CANNOT_REDEFINE_PROPERTY");
  }
  return true;
}

// DeletePropertyOrThrow (clause 7.3.9).
function _routine_delete_property_or_throw(O, P) {
  const ok = %InternalMethod("Delete", O, P);
  if (!ok) {
    %Throw("CANNOT_DELETE_PROPERTY");
  }
  return true;
}

// HasOwnProperty (clause 7.3.12).
function _routine_has_own_property(O, P) {
  return %InternalMethod("GetOwnProperty", O, P) !== undefined;
}

// SetIntegrityLevel (clause 7.3.15): `level` is 1 for sealed and 2 for frozen; `step` says where in a key's turn the
// routine resumes: 0 reads the key's descriptor (frozen) or defines it (sealed), 1 defines a data property as
// frozen, 2 an accessor property.
function _routine_set_integrity_level(O, level) {
  if (!%InternalMethod("PreventExtensions", O)) {
    return false;
  }
  return %Routine("set_integrity_level_at", O, level, %InternalMethod("OwnPropertyKeys", O), 0, 0);
}

function _routine_set_integrity_level_keys(O, level) {
  return %Routine("set_integrity_level_at", O, level, %InternalMethod("OwnPropertyKeys", O), 0, 0);
}

function _routine_set_integrity_level_at(O, level, keys, from, step0) {
  const n = %Ordinary("ListLength", keys);
  let step = step0;
  for (let i = from; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    let flags = 32; // { [[Configurable]]: false }
    if (level === 2) {
      if (step === 0) {
        const current = %InternalMethod("GetOwnProperty", O, k);
        if (current === undefined) {
          step = 0;
          continue;
        }
        step = %HasProperty(current, "get") || %HasProperty(current, "set") ? 2 : 1;
      }
      if (step === 1) {
        flags = 40; // { [[Configurable]]: false, [[Writable]]: false }
      }
    }
    if (!%InternalMethod("DefineOwnProperty", O, k, %Ordinary("Descriptor", undefined, undefined, undefined, flags))) {
      %Throw("CANNOT_REDEFINE_PROPERTY");
    }
    step = 0;
  }
  return true;
}

// TestIntegrityLevel (clause 7.3.16).
function _routine_test_integrity_level(O, level) {
  if (%InternalMethod("IsExtensible", O)) {
    return false;
  }
  return %Routine("test_integrity_level_at", O, level, %InternalMethod("OwnPropertyKeys", O), 0);
}

function _routine_test_integrity_level_keys(O, level) {
  return %Routine("test_integrity_level_at", O, level, %InternalMethod("OwnPropertyKeys", O), 0);
}

function _routine_test_integrity_level_at(O, level, keys, from) {
  const n = %Ordinary("ListLength", keys);
  for (let i = from; i < n; i++) {
    const current = %InternalMethod("GetOwnProperty", O, %Ordinary("ListGet", keys, i));
    if (current !== undefined) {
      if (current.configurable) {
        return false;
      }
      if (level === 2 && %HasProperty(current, "value") && current.writable) {
        return false;
      }
    }
  }
  return true;
}

// HasBinding of the object record `env` over its binding object `bo` (clause 9.1.1.2.1).
function _routine_name_has(env, bo, name) {
  if (!%InternalMethod("HasProperty", bo, name)) {
    return false;
  }
  if (!%Ordinary("EnvIsWith", env)) {
    return true;
  }
  const unscopables = %InternalMethod("Get", bo, %WellKnown("Symbol.unscopables"), bo);
  if ((typeof unscopables !== "object" && typeof unscopables !== "function") || unscopables === null) {
    return true;
  }
  return !%InternalMethod("Get", unscopables, name, unscopables);
}

// GetValue of a reference whose base is the Environment Record `env` (clause 6.2.5.5). An object record, and the
// object record of the global one, ask their object again before they read it (clause 9.1.1.2.6).
function _routine_name_get(env, name, strict) {
  const kind = %Ordinary("EnvKind", env);
  if (kind === 3 || (kind === 4 && !%Ordinary("EnvHasLocal", env, name))) {
    const bo = %Ordinary("EnvBindingObject", env);
    if (!%InternalMethod("HasProperty", bo, name)) {
      if (strict) {
        %Throw("NOT_DEFINED", name);
      }
      return undefined;
    }
    return %InternalMethod("Get", bo, name, bo);
  }
  return %Ordinary("EnvGet", env, name, strict);
}

// The references of code whose names are not known until it runs: inside `with`, and where `eval` can add bindings
// (clauses 9.4.2, 9.1 and 6.2.5). `op`: 0 ResolveBinding (the answer is the base Environment Record, or undefined), 1 the
// value, 2 the value `typeof` reads, 3 delete; with the base already resolved in `env`, 4 GetValue and 5 PutValue of
// `value`; 6 the value and the `this` of a call (clause 13.3.6.2), as a list of the two.
function _routine_name(env, name, op, value, strict) {
  if (op === 4) {
    if (env === undefined) {
      %Throw("NOT_DEFINED", name);
    }
    return %Routine("name_get", env, name, strict);
  }
  if (op === 5) {
    if (env === undefined) {
      if (strict) {
        %Throw("NOT_DEFINED", name);
      }
      const global = %Ordinary("EnvGlobalObject");
      %InternalMethod("Set", global, name, value, global);
      return undefined;
    }
    const kind = %Ordinary("EnvKind", env);
    if (kind === 3 || (kind === 4 && !%Ordinary("EnvHasLocal", env, name))) {
      const bo = %Ordinary("EnvBindingObject", env);
      const exists = %InternalMethod("HasProperty", bo, name);
      if (!exists && strict) {
        %Throw("NOT_DEFINED", name);
      }
      if (!%InternalMethod("Set", bo, name, value, bo) && strict) {
        %Throw("CANNOT_ASSIGN_READ_ONLY");
      }
      return undefined;
    }
    %Ordinary("EnvSet", env, name, value, strict);
    return undefined;
  }
  let base = env;
  while (base !== undefined) {
    const kind = %Ordinary("EnvKind", base);
    if (kind === 3) {
      if (%Routine("name_has", base, %Ordinary("EnvBindingObject", base), name)) {
        break;
      }
    } else if (%Ordinary("EnvHasLocal", base, name)) {
      break;
    } else if (kind === 4 && %InternalMethod("HasProperty", %Ordinary("EnvBindingObject", base), name)) {
      break;
    }
    base = %Ordinary("EnvOuter", base);
  }
  if (op === 0) {
    return base;
  }
  if (op === 3) {
    if (base === undefined) {
      return true;
    }
    const kind = %Ordinary("EnvKind", base);
    if (kind === 3) {
      return %InternalMethod("Delete", %Ordinary("EnvBindingObject", base), name);
    }
    if (kind === 4 && !%Ordinary("EnvHasLocal", base, name)) {
      const bo = %Ordinary("EnvBindingObject", base);
      if (%InternalMethod("GetOwnProperty", bo, name) === undefined) {
        return true;
      }
      return %InternalMethod("Delete", bo, name);
    }
    return %Ordinary("EnvDelete", base, name);
  }
  if (base === undefined) {
    if (op === 2) {
      return undefined;
    }
    %Throw("NOT_DEFINED", name);
  }
  const result = %Routine("name_get", base, name, strict);
  if (op !== 6) {
    return result;
  }
  // WithBaseObject (clause 9.1.1.2.10).
  const withObject = %Ordinary("EnvKind", base) === 3 && %Ordinary("EnvIsWith", base);
  return %Ordinary("ListPair", result, withObject ? %Ordinary("EnvBindingObject", base) : undefined);
}

// The remainder of an object or global environment record's operation (clauses 9.1.1.2 and 9.1.1.4): `op` is one of
// object/../env/env.h's GLECMA_ENV_OP_*, `stage` the object operation the C routine stopped before, `carry` what
// it had found.
function _routine_env_op(env, op, name, value, flag, stage, carry) {
  const bo = %Ordinary("EnvBindingObject", env);
  if (op === 0) { // HasBinding of an object record: 0 HasProperty, 1 Get(@@unscopables), 2 Get(unscopables, N)
    if (stage === 0) {
      if (!%InternalMethod("HasProperty", bo, name)) {
        return false;
      }
      if (!%Ordinary("EnvIsWith", env)) {
        return true;
      }
    }
    let unscopables = carry;
    if (stage <= 1) {
      unscopables = %InternalMethod("Get", bo, %WellKnown("Symbol.unscopables"), bo);
    }
    if ((typeof unscopables !== "object" && typeof unscopables !== "function") || unscopables === null) {
      return true;
    }
    return !%InternalMethod("Get", unscopables, name, unscopables);
  }
  if (op === 1) { // SetMutableBinding: 0 HasProperty, 1 Set
    if (stage === 0) {
      if (!%InternalMethod("HasProperty", bo, name) && flag) {
        %Throw("NO_SUCH_BINDING");
      }
    }
    if (!%InternalMethod("Set", bo, name, value, bo) && flag) {
      %Throw("CANNOT_ASSIGN_READ_ONLY");
    }
    return true;
  }
  if (op === 2) { // GetBindingValue: 0 HasProperty, 1 Get
    if (stage === 0) {
      if (!%InternalMethod("HasProperty", bo, name)) {
        if (flag) {
          %Throw("NO_SUCH_BINDING");
        }
        return undefined;
      }
    }
    return %InternalMethod("Get", bo, name, bo);
  }
  if (op === 3) { // DeleteBinding: 0 [[Delete]]
    return %InternalMethod("Delete", bo, name);
  }
  if (op === 4) { // CreateMutableBinding: 0 DefinePropertyOrThrow
    const ok = %InternalMethod("DefineOwnProperty", bo, name,
        %Ordinary("Descriptor", undefined, undefined, undefined, flag ? 127 : 123));
    if (!ok) {
      %Throw("CANNOT_REDEFINE_PROPERTY");
    }
    return true;
  }
  if (op === 5) { // the global record's DeleteBinding: 0 HasOwnProperty, 1 [[Delete]]
    if (stage === 0) {
      if (%InternalMethod("GetOwnProperty", bo, name) === undefined) {
        return true;
      }
    }
    return %InternalMethod("Delete", bo, name);
  }
  if (op === 6) { // HasRestrictedGlobalProperty: 0 [[GetOwnProperty]]
    const found = %InternalMethod("GetOwnProperty", bo, name);
    return found !== undefined && !found.configurable;
  }
  if (op === 7) { // CanDeclareGlobalVar: 0 HasOwnProperty, 1 IsExtensible
    if (stage === 0) {
      if (%InternalMethod("GetOwnProperty", bo, name) !== undefined) {
        return true;
      }
    }
    return %InternalMethod("IsExtensible", bo);
  }
  if (op === 8) { // CanDeclareGlobalFunction: 0 [[GetOwnProperty]], 1 IsExtensible
    if (stage === 0) {
      const found = %InternalMethod("GetOwnProperty", bo, name);
      if (found !== undefined) {
        const data = !%HasProperty(found, "get") && !%HasProperty(found, "set");
        return found.configurable || (data && found.writable && found.enumerable);
      }
    }
    return %InternalMethod("IsExtensible", bo);
  }
  if (op === 9) { // CreateGlobalVarBinding: 0 HasOwnProperty, 1 IsExtensible, 2 DefinePropertyOrThrow, 3 HasProperty, 4 Set
    let has = stage === 1 ? carry === true : false;
    if (stage === 0) {
      has = %InternalMethod("GetOwnProperty", bo, name) !== undefined;
    }
    if (stage <= 1) {
      const extensible = %InternalMethod("IsExtensible", bo);
      if (has || !extensible) {
        return true;
      }
    }
    if (stage <= 2) {
      const ok = %InternalMethod("DefineOwnProperty", bo, name,
          %Ordinary("Descriptor", undefined, undefined, undefined, flag ? 127 : 123));
      if (!ok) {
        %Throw("CANNOT_REDEFINE_PROPERTY");
      }
    }
    if (stage <= 3) {
      %InternalMethod("HasProperty", bo, name);
    }
    %InternalMethod("Set", bo, name, undefined, bo);
    return true;
  }
  // op === 10, CreateGlobalFunctionBinding: 0 [[GetOwnProperty]], 1 DefinePropertyOrThrow, 2 Set
  let full = stage === 1 ? carry === true : false;
  if (stage === 0) {
    const found = %InternalMethod("GetOwnProperty", bo, name);
    full = found === undefined || found.configurable;
  }
  if (stage <= 1) {
    const flags = full ? (flag ? 127 : 123) : 64;
    if (!%InternalMethod("DefineOwnProperty", bo, name, %Ordinary("Descriptor", value, undefined, undefined, flags))) {
      %Throw("CANNOT_REDEFINE_PROPERTY");
    }
  }
  %InternalMethod("Set", bo, name, value, bo);
  return true;
}

// ---- The operators and protocols whose operand is an object (src/object/delegates.def) -----------------------
//
// The interpreter's fast path completes an operator over primitives. An object operand declines it, and the
// instruction delegates here with the operands; each routine converts in the order of the clause and finishes the
// operator over the primitives, which the interpreter's own instructions then do. A BigInt result reaches the
// instruction that declines it (the BigInt operators arrive with their own story).

// Binary operators (clause 13.15.3): `op` is the operator's place in Add, Sub, Mul, Div, Mod, Exp, ShiftLeft,
// ShiftRight, ShiftRightUnsigned, BitAnd, BitOr, BitXor.
function _routine_binary_op(op, a, b) {
  if (op === 0) {
    const left = %ToPrimitive(a, 0);
    const right = %ToPrimitive(b, 0);
    return left + right;
  }
  const x = %ToPrimitive(a, 1);
  if (typeof x === "symbol") {
    return x * 1; // ToNumeric of the left operand throws before the right operand is read
  }
  const y = %ToPrimitive(b, 1);
  if (op === 1) { return x - y; }
  if (op === 2) { return x * y; }
  if (op === 3) { return x / y; }
  if (op === 4) { return x % y; }
  if (op === 5) { return x ** y; }
  if (op === 6) { return x << y; }
  if (op === 7) { return x >> y; }
  if (op === 8) { return x >>> y; }
  if (op === 9) { return x & y; }
  if (op === 10) { return x | y; }
  return x ^ y;
}

// Relational operators (clause 13.10.1): `op` is the place in <, >, <=, >=. The operands are converted left to
// right whichever way the comparison is swapped.
function _routine_relational_op(op, a, b) {
  const x = %ToPrimitive(a, 1);
  const y = %ToPrimitive(b, 1);
  if (op === 0) { return x < y; }
  if (op === 1) { return x > y; }
  if (op === 2) { return x <= y; }
  return x >= y;
}

// IsLooselyEqual (clause 7.2.14) with an object on a side; `negate` is for !=.
function _routine_loose_equals(a, b, negate) {
  let x = a;
  let y = b;
  const xo = (typeof x === "object" && x !== null) || typeof x === "function";
  const yo = (typeof y === "object" && y !== null) || typeof y === "function";
  let equal;
  if (xo && yo) {
    equal = x === y;
  } else {
    if (xo) {
      x = %ToPrimitive(x, 0);
    } else if (yo) {
      y = %ToPrimitive(y, 0);
    }
    equal = x == y;
  }
  return negate ? !equal : equal;
}

// An operator over BigInts whose first increment, made in the instruction, was not all of the work: the kernel goes on
// from `progress` in this routine's loop, whose back edge can pause. `op` is the place in + - * / % **.
function _routine_bigint_continue(op, a, b, progress) {
  return %bigint_arith(op, a, b, progress);
}

// `+` of a String and a BigInt, whose digits are being written.
function _routine_bigint_concat(op, a, b, progress) {
  if (typeof a === "bigint") {
    return %bigint_to_string(a, 10, progress) + b;
  }
  return a + %bigint_to_string(b, 10, progress);
}

// A comparison of a String, which is being read, and a BigInt: `op` is the place in < > <= >= == !=. A String that is
// no BigInt is unequal and has no order (clauses 7.2.12 and 7.2.13).
function _routine_bigint_compare_string(op, a, b, progress) {
  const left = typeof a === "string";
  const n = %bigint_from_string(left ? a : b, progress);
  if (n === undefined) {
    return op === 5;
  }
  const x = left ? n : a;
  const y = left ? b : n;
  if (op === 0) { return x < y; }
  if (op === 1) { return x > y; }
  if (op === 2) { return x <= y; }
  if (op === 3) { return x >= y; }
  return (x === y) === (op === 4);
}

// Unary operators and ToNumber and ToNumeric: `op` is the place in -, ~, ++, --, ToNumber, ToNumeric.
function _routine_unary_op(op, a) {
  const x = %ToPrimitive(a, 1);
  if (typeof x === "bigint") {
    if (op === 0) { return -x; }
    if (op === 1) { return ~x; }
    if (op === 2) { return x + 1n; }
    if (op === 3) { return x - 1n; }
    if (op === 5) { return x; }
    return +x; // ToNumber of a BigInt throws
  }
  if (op === 0) { return -x; }
  if (op === 1) { return ~x; }
  if (op === 2) { return +x + 1; }
  if (op === 3) { return +x - 1; }
  return +x;
}

// ToString (clause 7.1.17) of an object: ToPrimitive with the string hint, then the primitive's own conversion.
function _routine_to_string(a) {
  if (typeof a === "bigint") {
    return %bigint_to_string(a, 10, undefined);
  }
  const x = %ToPrimitive(a, 2);
  if (typeof x === "bigint") {
    return %bigint_to_string(x, 10, undefined);
  }
  return "" + x;
}

// o[k] with a key that is an object: ToPropertyKey runs after the base is known to be an object.
function _routine_keyed_get(base, key) {
  const k = %ToPropertyKey(key);
  if (base !== null && (typeof base === "object" || typeof base === "function")) {
    return %InternalMethod("Get", base, k, base);
  }
  return %InternalMethod("Get", %ToObject(base), k, base);
}

function _routine_keyed_set(base, key, value, strict) {
  const k = %ToPropertyKey(key);
  if (!%InternalMethod("Set", %ToObject(base), k, value, base) && strict) {
    %Throw("CANNOT_ASSIGN_READ_ONLY");
  }
  return undefined;
}

function _routine_keyed_define(base, key, value) {
  const k = %ToPropertyKey(key);
  %CreateDataPropertyOrThrow(base, k, value);
  return undefined;
}

function _routine_keyed_delete(base, key, strict) {
  const k = %ToPropertyKey(key);
  const ok = %InternalMethod("Delete", %ToObject(base), k);
  if (!ok && strict) {
    %Throw("CANNOT_DELETE_PROPERTY");
  }
  return ok || !strict ? ok : true;
}

// `key in object` (clause 13.10.1) with a key that is an object.
function _routine_in_operator(key, object) {
  const k = %ToPropertyKey(key);
  return %HasProperty(object, k);
}

// InstanceofOperator (clause 13.10.2) and OrdinaryHasInstance (clause 7.3.21).
function _routine_instance_of(v, target) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const handler = %GetMethod(target, %WellKnown("Symbol.hasInstance"));
  if (handler !== undefined) {
    return !!%Call(handler, target, v);
  }
  if (typeof target !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const bound = %GetSlot(target, 7, 10);
  if (bound !== undefined) {
    return %Routine("instance_of", v, bound);
  }
  if ((typeof v !== "object" || v === null) && typeof v !== "function") {
    return false;
  }
  const proto = %InternalMethod("Get", target, "prototype", target);
  if ((typeof proto !== "object" || proto === null) && typeof proto !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  let o = v;
  for (;;) {
    o = %InternalMethod("GetPrototypeOf", o);
    if (o === null) {
      return false;
    }
    if (o === proto) {
      return true;
    }
  }
}

// CopyDataProperties (clause 7.3.25): the source's own enumerable properties, but the excluded keys (a list, or
// undefined), are created on the target.
function _routine_copy_data_properties(target, source, excluded) {
  if (source === undefined || source === null) {
    return undefined;
  }
  const from = %ToObject(source);
  const keys = %OwnKeys(from);
  const n = %Ordinary("ListLength", keys);
  const skip = excluded === undefined ? 0 : %Ordinary("ListLength", excluded);
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    let skipped = false;
    for (let j = 0; j < skip; j++) {
      if (%Ordinary("ListGet", excluded, j) === k) {
        skipped = true;
      }
    }
    if (!skipped) {
      const desc = %InternalMethod("GetOwnProperty", from, k);
      if (desc !== undefined && desc.enumerable) {
        %CreateDataPropertyOrThrow(target, k, %InternalMethod("Get", from, k, from));
      }
    }
  }
  return undefined;
}

// GetIterator (clause 7.4.4), sync: the iterator and its next method, as a list of two.
function _routine_get_iterator(iterable) {
  const method = %GetMethod(iterable, %WellKnown("Symbol.iterator"));
  if (method === undefined) {
    %Throw("NOT_ITERABLE");
  }
  const iterator = %Call(method, iterable);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %Ordinary("ListPair", iterator, %InternalMethod("Get", iterator, "next", iterator));
}

// IteratorStepValue (clause 7.4.10): the value, or the marker no value is when the iterator is done.
function _routine_iterator_step(iterator, next) {
  const result = %Call(next, iterator);
  if ((typeof result !== "object" || result === null) && typeof result !== "function") {
    %Throw("ITERATOR_RESULT_NOT_OBJECT");
  }
  if (result.done) {
    return %Ordinary("Uninitialized");
  }
  return result.value;
}

// IteratorClose (clause 7.4.11): `suppress` is 1 when a throw completion is in hand, which the errors of closing
// never replace.
function _routine_iterator_close(iterator, suppress) {
  if (suppress) {
    try {
      const closer = %GetMethod(iterator, "return");
      if (closer !== undefined) {
        %Call(closer, iterator);
      }
    } catch {
      return undefined;
    }
    return undefined;
  }
  const closer = %GetMethod(iterator, "return");
  if (closer === undefined) {
    return undefined;
  }
  const result = %Call(closer, iterator);
  if ((typeof result !== "object" || result === null) && typeof result !== "function") {
    %Throw("ITERATOR_RESULT_NOT_OBJECT");
  }
  return undefined;
}

// ArraySpread (clause 13.2.4.2, and the argument list of a spread call): the values of an iterable are added to the
// array, which is the compiler's own temporary and has no holes. The iterator is stepped to the end; an error of the
// protocol leaves the iterator as it is (a spread never closes it).
function _routine_array_spread(array, iterable) {
  const method = %GetMethod(iterable, %WellKnown("Symbol.iterator"));
  if (method === undefined) {
    %Throw("NOT_ITERABLE");
  }
  const iterator = %Call(method, iterable);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const next = %InternalMethod("Get", iterator, "next", iterator);
  let n = %InternalMethod("Get", array, "length", array);
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    %CreateDataPropertyOrThrow(array, n, result.value);
    n = n + 1;
  }
}

// EnumerateObjectProperties (clause 14.7.5.9) for for-in: the enumerable string keys of the object and then of each
// prototype, a key once (a property of a nearer object shadows the same name further up, enumerable or not), as a
// state the loop steps. `value` null or undefined enumerates nothing. The keys are read when the loop starts; each is
// visited only if the object still has it (a property deleted before its turn is skipped).
function _routine_for_in_prepare(value) {
  const keys = [];
  let object = value;
  if (value !== undefined && value !== null) {
    object = %ToObject(value);
    const seen = %Ordinary("Descriptor", undefined, undefined, undefined, 0);
    let n = 0;
    let o = object;
    while (o !== null) {
      const own = %OwnKeys(o);
      const count = %Ordinary("ListLength", own);
      for (let i = 0; i < count; i++) {
        const k = %Ordinary("ListGet", own, i);
        if (typeof k !== "symbol") {
          const desc = %InternalMethod("GetOwnProperty", o, k);
          if (desc !== undefined && %InternalMethod("GetOwnProperty", seen, k) === undefined) {
            %InternalMethod("DefineOwnProperty", seen, k, %Ordinary("Descriptor", true, undefined, undefined, 127));
            if (desc.enumerable) {
              %CreateDataPropertyOrThrow(keys, n, typeof k === "number" ? "" + k : k);
              n = n + 1;
            }
          }
        }
      }
      o = %InternalMethod("GetPrototypeOf", o);
    }
  }
  return { object: object, keys: keys, index: 0 };
}

// The next key of a for-in state that the object still has, or the marker no value is.
function _routine_for_in_next(state) {
  const keys = state.keys;
  const count = keys.length;
  for (;;) {
    const i = state.index;
    if (i >= count) {
      return %Ordinary("Uninitialized");
    }
    state.index = i + 1;
    const k = keys[i];
    if (%HasProperty(state.object, k)) {
      return k;
    }
  }
}

// ---- The Proxy exotic object's internal methods (clause 10.5) ---------------------------------------------------
//
// The C internal methods of a proxy delegate here before anything observable (object/proxy.c), and each routine
// returns the operation's final value. The handler and the target are read before the trap is looked up, so a trap
// that revokes its own proxy is called and checked as the clause says. A trap is handed a property key as the string
// or the symbol it is (the engine holds an array index as a number).

// [[GetPrototypeOf]] (clause 10.5.1).
function _routine_proxy_get_prototype_of(O) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "getPrototypeOf");
  if (trap === undefined) {
    return %InternalMethod("GetPrototypeOf", target);
  }
  const proto = %Call(trap, handler, target);
  if (proto !== null && typeof proto !== "object" && typeof proto !== "function") {
    %Throw("PROXY_GETPROTOTYPE_RESULT");
  }
  if (%InternalMethod("IsExtensible", target)) {
    return proto;
  }
  if (proto !== %InternalMethod("GetPrototypeOf", target)) {
    %Throw("PROXY_GETPROTOTYPE_MISMATCH");
  }
  return proto;
}

// [[SetPrototypeOf]] (clause 10.5.2).
function _routine_proxy_set_prototype_of(O, V) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "setPrototypeOf");
  if (trap === undefined) {
    return %InternalMethod("SetPrototypeOf", target, V);
  }
  if (!%Call(trap, handler, target, V)) {
    return false;
  }
  if (%InternalMethod("IsExtensible", target)) {
    return true;
  }
  if (V !== %InternalMethod("GetPrototypeOf", target)) {
    %Throw("PROXY_SETPROTOTYPE_MISMATCH");
  }
  return true;
}

// [[IsExtensible]] (clause 10.5.3).
function _routine_proxy_is_extensible(O) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "isExtensible");
  if (trap === undefined) {
    return %InternalMethod("IsExtensible", target);
  }
  const result = !!%Call(trap, handler, target);
  if (result !== %InternalMethod("IsExtensible", target)) {
    %Throw("PROXY_ISEXTENSIBLE_MISMATCH");
  }
  return result;
}

// [[PreventExtensions]] (clause 10.5.4).
function _routine_proxy_prevent_extensions(O) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "preventExtensions");
  if (trap === undefined) {
    return %InternalMethod("PreventExtensions", target);
  }
  const result = !!%Call(trap, handler, target);
  if (result && %InternalMethod("IsExtensible", target)) {
    %Throw("PROXY_PREVENTEXTENSIONS_EXTENSIBLE");
  }
  return result;
}

// [[GetOwnProperty]] (clause 10.5.5).
function _routine_proxy_get_own_property(O, P) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "getOwnPropertyDescriptor");
  if (trap === undefined) {
    return %InternalMethod("GetOwnProperty", target, P);
  }
  const found = %Call(trap, handler, target, typeof P === "number" ? "" + P : P);
  if (found !== undefined && (typeof found !== "object" || found === null) && typeof found !== "function") {
    %Throw("PROXY_GOPD_RESULT");
  }
  const current = %InternalMethod("GetOwnProperty", target, P);
  if (found === undefined) {
    if (current === undefined) {
      return undefined;
    }
    if (!current.configurable) {
      %Throw("PROXY_GOPD_HIDES_NONCONFIGURABLE");
    }
    if (!%InternalMethod("IsExtensible", target)) {
      %Throw("PROXY_GOPD_HIDES_NONEXTENSIBLE");
    }
    return undefined;
  }
  const extensible = %InternalMethod("IsExtensible", target);
  const desc = %Routine("to_property_descriptor", found);
  // CompletePropertyDescriptor (clause 6.2.6.6).
  if (!%HasProperty(desc, "get") && !%HasProperty(desc, "set")) {
    if (!%HasProperty(desc, "value")) {
      %CreateDataPropertyOrThrow(desc, "value", undefined);
    }
    if (!%HasProperty(desc, "writable")) {
      %CreateDataPropertyOrThrow(desc, "writable", false);
    }
  } else {
    if (!%HasProperty(desc, "get")) {
      %CreateDataPropertyOrThrow(desc, "get", undefined);
    }
    if (!%HasProperty(desc, "set")) {
      %CreateDataPropertyOrThrow(desc, "set", undefined);
    }
  }
  if (!%HasProperty(desc, "enumerable")) {
    %CreateDataPropertyOrThrow(desc, "enumerable", false);
  }
  if (!%HasProperty(desc, "configurable")) {
    %CreateDataPropertyOrThrow(desc, "configurable", false);
  }
  if (!%Ordinary("IsCompatibleDescriptor", extensible, desc, current)) {
    %Throw("PROXY_GOPD_INCOMPATIBLE");
  }
  if (!desc.configurable) {
    if (current === undefined || current.configurable) {
      %Throw("PROXY_GOPD_NONCONFIGURABLE_MISSING");
    }
    if (%HasProperty(desc, "writable") && !desc.writable && current.writable) {
      %Throw("PROXY_GOPD_NONWRITABLE");
    }
  }
  return desc;
}

// [[DefineOwnProperty]] (clause 10.5.6).
function _routine_proxy_define_own_property(O, P, Desc) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "defineProperty");
  if (trap === undefined) {
    return %InternalMethod("DefineOwnProperty", target, P, Desc);
  }
  const given = %Routine("from_property_descriptor", Desc);
  if (!%Call(trap, handler, target, typeof P === "number" ? "" + P : P, given)) {
    return false;
  }
  const current = %InternalMethod("GetOwnProperty", target, P);
  const extensible = %InternalMethod("IsExtensible", target);
  const fixing = %HasProperty(Desc, "configurable") && !Desc.configurable;
  if (current === undefined) {
    if (!extensible) {
      %Throw("PROXY_DEFINE_NONEXTENSIBLE");
    }
    if (fixing) {
      %Throw("PROXY_DEFINE_NONCONFIGURABLE_MISSING");
    }
    return true;
  }
  if (!%Ordinary("IsCompatibleDescriptor", extensible, Desc, current)) {
    %Throw("PROXY_DEFINE_INCOMPATIBLE");
  }
  if (fixing && current.configurable) {
    %Throw("PROXY_DEFINE_CONFIGURABLE_MISMATCH");
  }
  if (%HasProperty(current, "writable") && !current.configurable && current.writable &&
      %HasProperty(Desc, "writable") && !Desc.writable) {
    %Throw("PROXY_DEFINE_NONWRITABLE_MISMATCH");
  }
  return true;
}

// [[HasProperty]] (clause 10.5.7).
function _routine_proxy_has_property(O, P) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "has");
  if (trap === undefined) {
    return %HasProperty(target, P);
  }
  const result = !!%Call(trap, handler, target, typeof P === "number" ? "" + P : P);
  if (!result) {
    const current = %InternalMethod("GetOwnProperty", target, P);
    if (current !== undefined) {
      if (!current.configurable) {
        %Throw("PROXY_HAS_NONCONFIGURABLE");
      }
      if (!%InternalMethod("IsExtensible", target)) {
        %Throw("PROXY_HAS_NONEXTENSIBLE");
      }
    }
  }
  return result;
}

// [[Get]] (clause 10.5.8).
function _routine_proxy_get(O, P, Receiver) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "get");
  if (trap === undefined) {
    return %InternalMethod("Get", target, P, Receiver);
  }
  const value = %Call(trap, handler, target, typeof P === "number" ? "" + P : P, Receiver);
  const current = %InternalMethod("GetOwnProperty", target, P);
  if (current !== undefined && !current.configurable) {
    if (%HasProperty(current, "value")) {
      const held = current.value;
      // SameValue: a NaN is itself, and the zeros differ by their sign.
      const same = value === held ? value !== 0 || 1 / value === 1 / held : value !== value && held !== held;
      if (!current.writable && !same) {
        %Throw("PROXY_GET_DATA_MISMATCH");
      }
    } else if (current.get === undefined && value !== undefined) {
      %Throw("PROXY_GET_ACCESSOR_MISMATCH");
    }
  }
  return value;
}

// [[Set]] (clause 10.5.9).
function _routine_proxy_set(O, P, V, Receiver) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "set");
  if (trap === undefined) {
    return %InternalMethod("Set", target, P, V, Receiver);
  }
  if (!%Call(trap, handler, target, typeof P === "number" ? "" + P : P, V, Receiver)) {
    return false;
  }
  const current = %InternalMethod("GetOwnProperty", target, P);
  if (current !== undefined && !current.configurable) {
    if (%HasProperty(current, "value")) {
      const held = current.value;
      const same = V === held ? V !== 0 || 1 / V === 1 / held : V !== V && held !== held;
      if (!current.writable && !same) {
        %Throw("PROXY_SET_DATA_MISMATCH");
      }
    } else if (current.set === undefined) {
      %Throw("PROXY_SET_ACCESSOR_MISMATCH");
    }
  }
  return true;
}

// [[Delete]] (clause 10.5.10).
function _routine_proxy_delete(O, P) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "deleteProperty");
  if (trap === undefined) {
    return %InternalMethod("Delete", target, P);
  }
  if (!%Call(trap, handler, target, typeof P === "number" ? "" + P : P)) {
    return false;
  }
  const current = %InternalMethod("GetOwnProperty", target, P);
  if (current === undefined) {
    return true;
  }
  if (!current.configurable) {
    %Throw("PROXY_DELETE_NONCONFIGURABLE");
  }
  if (!%InternalMethod("IsExtensible", target)) {
    %Throw("PROXY_DELETE_NONEXTENSIBLE");
  }
  return true;
}

// [[OwnPropertyKeys]] (clause 10.5.11).
function _routine_proxy_own_property_keys(O) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "ownKeys");
  if (trap === undefined) {
    return %InternalMethod("OwnPropertyKeys", target);
  }
  const answer = %Call(trap, handler, target);
  if ((typeof answer !== "object" || answer === null) && typeof answer !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  // CreateListFromArrayLike (clause 7.3.19) with the element types of a property key; `unseen` holds each key once,
  // and a key is removed from it as the target's keys are accounted for.
  const length = %ToLength(answer.length);
  const keys = [];
  const unseen = {};
  %InternalMethod("SetPrototypeOf", unseen, null);
  for (let i = 0; i < length; i++) {
    const k = answer[i];
    if (typeof k !== "string" && typeof k !== "symbol") {
      %Throw("PROXY_OWNKEYS_ELEMENT");
    }
    %CreateDataPropertyOrThrow(keys, i, %ToPropertyKey(k));
  }
  for (let i = 0; i < length; i++) {
    const k = keys[i];
    if (%InternalMethod("GetOwnProperty", unseen, k) !== undefined) {
      %Throw("PROXY_OWNKEYS_DUPLICATE");
    }
    %CreateDataPropertyOrThrow(unseen, k, true);
  }
  const extensible = %InternalMethod("IsExtensible", target);
  const own = %InternalMethod("OwnPropertyKeys", target);
  const count = %Ordinary("ListLength", own);
  const free = [];
  const fixed = [];
  let nfree = 0;
  let nfixed = 0;
  for (let i = 0; i < count; i++) {
    const k = %Ordinary("ListGet", own, i);
    const current = %InternalMethod("GetOwnProperty", target, k);
    if (current !== undefined && !current.configurable) {
      %CreateDataPropertyOrThrow(fixed, nfixed, k);
      nfixed = nfixed + 1;
    } else {
      %CreateDataPropertyOrThrow(free, nfree, k);
      nfree = nfree + 1;
    }
  }
  if (extensible && nfixed === 0) {
    return %Routine("list_of_keys", keys, length);
  }
  let left = length;
  for (let i = 0; i < nfixed; i++) {
    const k = fixed[i];
    if (%InternalMethod("GetOwnProperty", unseen, k) === undefined) {
      %Throw("PROXY_OWNKEYS_MISSING_NONCONFIGURABLE");
    }
    %InternalMethod("Delete", unseen, k);
    left = left - 1;
  }
  if (extensible) {
    return %Routine("list_of_keys", keys, length);
  }
  for (let i = 0; i < nfree; i++) {
    const k = free[i];
    if (%InternalMethod("GetOwnProperty", unseen, k) === undefined) {
      %Throw("PROXY_OWNKEYS_MISSING");
    }
    %InternalMethod("Delete", unseen, k);
    left = left - 1;
  }
  if (left !== 0) {
    %Throw("PROXY_OWNKEYS_EXTRA");
  }
  return %Routine("list_of_keys", keys, length);
}

// [[Call]] (clause 10.5.12): `Args` is the list of the arguments, undefined for none.
function _routine_proxy_call(O, This, Args) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "apply");
  const args = %Routine("array_from_list", Args);
  if (trap === undefined) {
    return %CallList(target, This, args);
  }
  return %Call(trap, handler, target, This, args);
}

// [[Construct]] (clause 10.5.13).
function _routine_proxy_construct(O, Args, NewTarget) {
  const handler = %Ordinary("ProxyHandler", O);
  if (handler === null) {
    %Throw("PROXY_REVOKED");
  }
  const target = %Ordinary("ProxyTarget", O);
  const trap = %GetMethod(handler, "construct");
  const args = %Routine("array_from_list", Args);
  if (trap === undefined) {
    return %Construct(target, args, NewTarget);
  }
  const made = %Call(trap, handler, target, args, NewTarget);
  if ((typeof made !== "object" || made === null) && typeof made !== "function") {
    %Throw("PROXY_CONSTRUCT_RESULT");
  }
  return made;
}

// The engine's list of the property keys that are the first `length` elements of an array of the engine's own.
function _routine_list_of_keys(keys, length) {
  const list = %Ordinary("KeyList", length);
  for (let i = 0; i < length; i++) {
    %Ordinary("ListSet", list, i, keys[i]);
  }
  return list;
}

// CreateArrayFromList (clause 7.3.18) of an engine list of arguments, undefined for none.
function _routine_array_from_list(list) {
  const array = [];
  if (list !== undefined) {
    const n = %Ordinary("ListLength", list);
    for (let i = 0; i < n; i++) {
      %CreateDataPropertyOrThrow(array, i, %Ordinary("ListGet", list, i));
    }
  }
  return array;
}

// CreateListFromArrayLike (clause 7.3.19) as an array of the engine's own, for %CallList and %Construct.
function _routine_create_list_from_array_like(value) {
  if ((typeof value !== "object" || value === null) && typeof value !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const length = %ToLength(value.length);
  if (length > 65536) {
    %Throw("STACK_BYTES");
  }
  const list = [];
  for (let i = 0; i < length; i++) {
    %CreateDataPropertyOrThrow(list, i, value[i]);
  }
  return list;
}

// [[Construct]] of a script function whose new target's `prototype` runs script to read (a proxy, or an accessor on a
// bound function): GetPrototypeFromConstructor first, then the construct with the prototype it gave.
function _routine_construct_from_target(F, list, newTarget) {
  const proto = %Routine("proto_from_ctor", newTarget, %Get("%Object.prototype%"));
  return %ConstructWithPrototype(F, %Routine("array_from_list", list), newTarget, proto);
}

// ---- Reflect (clause 28.1) --------------------------------------------------------------------------------------

function builtin_reflect_apply(thisv, newTarget, callee, data, args, target, thisArgument, argumentsList) {
  if (typeof target !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const list = %Routine("create_list_from_array_like", argumentsList);
  return %CallList(target, thisArgument, list);
}

function builtin_reflect_construct(thisv, newTarget, callee, data, args, target, argumentsList, given) {
  if (!%Ordinary("IsConstructor", target)) {
    %Throw("NOT_CONSTRUCTOR");
  }
  let chosen = target;
  if (%Ordinary("ListLength", args) > 2) {
    if (!%Ordinary("IsConstructor", given)) {
      %Throw("NOT_CONSTRUCTOR");
    }
    chosen = given;
  }
  const list = %Routine("create_list_from_array_like", argumentsList);
  return %Construct(target, list, chosen);
}

function builtin_reflect_define_property(thisv, newTarget, callee, data, args, target, propertyKey, attributes) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const key = %ToPropertyKey(propertyKey);
  const desc = %Routine("to_property_descriptor", attributes);
  return %InternalMethod("DefineOwnProperty", target, key, desc);
}

function builtin_reflect_delete_property(thisv, newTarget, callee, data, args, target, propertyKey) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %InternalMethod("Delete", target, %ToPropertyKey(propertyKey));
}

function builtin_reflect_get(thisv, newTarget, callee, data, args, target, propertyKey, receiver) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const key = %ToPropertyKey(propertyKey);
  return %InternalMethod("Get", target, key, %Ordinary("ListLength", args) > 2 ? receiver : target);
}

function builtin_reflect_get_own_property_descriptor(thisv, newTarget, callee, data, args, target, propertyKey) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const key = %ToPropertyKey(propertyKey);
  return %Routine("from_property_descriptor", %InternalMethod("GetOwnProperty", target, key));
}

function builtin_reflect_get_prototype_of(thisv, newTarget, callee, data, args, target) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %InternalMethod("GetPrototypeOf", target);
}

function builtin_reflect_has(thisv, newTarget, callee, data, args, target, propertyKey) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %HasProperty(target, %ToPropertyKey(propertyKey));
}

function builtin_reflect_is_extensible(thisv, newTarget, callee, data, args, target) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %InternalMethod("IsExtensible", target);
}

function builtin_reflect_own_keys(thisv, newTarget, callee, data, args, target) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const keys = %InternalMethod("OwnPropertyKeys", target);
  const n = %Ordinary("ListLength", keys);
  const array = [];
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    %CreateDataPropertyOrThrow(array, i, typeof k === "number" ? "" + k : k);
  }
  return array;
}

function builtin_reflect_prevent_extensions(thisv, newTarget, callee, data, args, target) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %InternalMethod("PreventExtensions", target);
}

function builtin_reflect_set(thisv, newTarget, callee, data, args, target, propertyKey, V) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const key = %ToPropertyKey(propertyKey);
  const receiver = %Ordinary("ListLength", args) > 3 ? %Ordinary("ListGet", args, 3) : target;
  return %InternalMethod("Set", target, key, V, receiver);
}

function builtin_reflect_set_prototype_of(thisv, newTarget, callee, data, args, target, proto) {
  if ((typeof target !== "object" || target === null) && typeof target !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  if (proto !== null && typeof proto !== "object" && typeof proto !== "function") {
    %Throw("PROTOTYPE_NOT_OBJECT_OR_NULL");
  }
  return %InternalMethod("SetPrototypeOf", target, proto);
}

// ---- The minimal intrinsics (test262-language-scope.md, "Minimal intrinsics") ---------------------------------
//
// A public function (no underscore) is a built-in unit that a row of src/builtins/builtins.def binds as a function
// object. It receives (this, new.target, the callee, the row's data word, the argument list, the first three
// arguments); a private routine is reached with %Routine and has a row in src/object/delegates.def.

// GetPrototypeFromConstructor (clause 10.1.14): newTarget.prototype when it is an object, else the intrinsic the caller
// names (the new target's realm's: this engine holds one current realm, so it is that one).
function _routine_proto_from_ctor(newTarget, fallback) {
  const proto = newTarget.prototype;
  if (proto !== null && (typeof proto === "object" || typeof proto === "function")) {
    return proto;
  }
  return %Ordinary("RealmIntrinsic", newTarget, fallback);
}

// The intrinsic prototype of an error kind (the order of GLECMA_ErrorKind).
function _routine_error_default_proto(kind) {
  if (kind === 1) {
    return %Get("%EvalError.prototype%");
  }
  if (kind === 2) {
    return %Get("%RangeError.prototype%");
  }
  if (kind === 3) {
    return %Get("%ReferenceError.prototype%");
  }
  if (kind === 4) {
    return %Get("%SyntaxError.prototype%");
  }
  if (kind === 5) {
    return %Get("%TypeError.prototype%");
  }
  if (kind === 6) {
    return %Get("%URIError.prototype%");
  }
  if (kind === 7) {
    return %Get("%AggregateError.prototype%");
  }
  return %Get("%Error.prototype%");
}

// ToPropertyDescriptor (clause 6.2.6.5): the descriptor as the routines of the object model take it, an object
// with no prototype and an own data property for each field present.
function _routine_to_property_descriptor(attributes) {
  if (attributes === null || (typeof attributes !== "object" && typeof attributes !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const desc = {};
  %InternalMethod("SetPrototypeOf", desc, null);
  if (%HasProperty(attributes, "enumerable")) {
    %CreateDataPropertyOrThrow(desc, "enumerable", !!attributes.enumerable);
  }
  if (%HasProperty(attributes, "configurable")) {
    %CreateDataPropertyOrThrow(desc, "configurable", !!attributes.configurable);
  }
  if (%HasProperty(attributes, "value")) {
    %CreateDataPropertyOrThrow(desc, "value", attributes.value);
  }
  if (%HasProperty(attributes, "writable")) {
    %CreateDataPropertyOrThrow(desc, "writable", !!attributes.writable);
  }
  if (%HasProperty(attributes, "get")) {
    const getter = attributes.get;
    if (getter !== undefined && typeof getter !== "function") {
      %Throw("GETTER_NOT_FUNCTION");
    }
    %CreateDataPropertyOrThrow(desc, "get", getter);
  }
  if (%HasProperty(attributes, "set")) {
    const setter = attributes.set;
    if (setter !== undefined && typeof setter !== "function") {
      %Throw("SETTER_NOT_FUNCTION");
    }
    %CreateDataPropertyOrThrow(desc, "set", setter);
  }
  if ((%HasProperty(desc, "get") || %HasProperty(desc, "set")) &&
      (%HasProperty(desc, "value") || %HasProperty(desc, "writable"))) {
    %Throw("DESCRIPTOR_MIXED");
  }
  return desc;
}

// FromPropertyDescriptor (clause 6.2.6.4) of the object [[GetOwnProperty]] answers: a new ordinary object.
function _routine_from_property_descriptor(desc) {
  if (desc === undefined) {
    return undefined;
  }
  const obj = {};
  if (%HasProperty(desc, "value")) {
    %CreateDataPropertyOrThrow(obj, "value", desc.value);
  }
  if (%HasProperty(desc, "writable")) {
    %CreateDataPropertyOrThrow(obj, "writable", desc.writable);
  }
  if (%HasProperty(desc, "get")) {
    %CreateDataPropertyOrThrow(obj, "get", desc.get);
  }
  if (%HasProperty(desc, "set")) {
    %CreateDataPropertyOrThrow(obj, "set", desc.set);
  }
  if (%HasProperty(desc, "enumerable")) {
    %CreateDataPropertyOrThrow(obj, "enumerable", desc.enumerable);
  }
  if (%HasProperty(desc, "configurable")) {
    %CreateDataPropertyOrThrow(obj, "configurable", desc.configurable);
  }
  return obj;
}

// The Error constructors (clause 20.5.1.1 and 20.5.6.1.1): `data` is the kind.
function builtin_error(thisv, newTarget, callee, data, args, message, options) {
  const target = newTarget === undefined ? callee : newTarget;
  const proto = %Routine("proto_from_ctor", target, %Routine("error_default_proto", data));
  const O = %error_create(proto, data);
  // The trace is taken first, leaving out the frames down to the constructor's, and `stack` is the object's first
  // property; its value is made last, once the message is there (documentation/design.md, "Stack traces").
  const trace = %error_capture(target);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", undefined, 61);
  }
  if (message !== undefined) {
    %DefinePropertyOrThrow(O, "message", `${message}`, 61);
  }
  %Routine("install_cause", O, options);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", %error_stack(O, trace), 61);
  }
  return O;
}

// InstallErrorCause (clause 20.5.8.1).
function _routine_install_cause(O, options) {
  if (options !== null && (typeof options === "object" || typeof options === "function") &&
      %HasProperty(options, "cause")) {
    %DefinePropertyOrThrow(O, "cause", options.cause, 61);
  }
}

// The AggregateError constructor (clause 20.5.7.1.1).
function builtin_aggregate_error(thisv, newTarget, callee, data, args, errors, message, options) {
  const target = newTarget === undefined ? callee : newTarget;
  const proto = %Routine("proto_from_ctor", target, %Routine("error_default_proto", data));
  const O = %error_create(proto, data);
  const trace = %error_capture(target);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", undefined, 61);
  }
  if (message !== undefined) {
    %DefinePropertyOrThrow(O, "message", `${message}`, 61);
  }
  %Routine("install_cause", O, options);
  const list = [];
  const record = %Routine("get_iterator", errors);
  const iterator = %Ordinary("ListGet", record, 0);
  const next = %Ordinary("ListGet", record, 1);
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      break;
    }
    %CreateDataPropertyOrThrow(list, list.length, result.value);
  }
  %DefinePropertyOrThrow(O, "errors", list, 61);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", %error_stack(O, trace), 61);
  }
  return O;
}

// Error.captureStackTrace (V8's): the running frames as the `stack` of an object, leaving out those through the
// function given, or through this one's.
function builtin_error_capture_stack_trace(thisv, newTarget, callee, data, args, targetObject, constructorOpt) {
  if (targetObject === null || (typeof targetObject !== "object" && typeof targetObject !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const trace = %error_capture(typeof constructorOpt === "function" ? constructorOpt : callee);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(targetObject, "stack", %error_stack(targetObject, trace), 61);
  }
}

// Error.prototype.toString (clause 20.5.3.4).
function builtin_error_to_string(thisv) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const rawName = thisv.name;
  const name = rawName === undefined ? "Error" : `${rawName}`;
  const rawMessage = thisv.message;
  const message = rawMessage === undefined ? "" : `${rawMessage}`;
  if (name === "") {
    return message;
  }
  if (message === "") {
    return name;
  }
  return name + ": " + message;
}

// The Object constructor (clause 20.1.1.1).
function builtin_object(thisv, newTarget, callee, data, args, value) {
  if (newTarget !== undefined && newTarget !== callee) {
    return %Routine("proto_object", newTarget, %Get("%Object.prototype%"));
  }
  if (value === undefined || value === null) {
    return {};
  }
  return %ToObject(value);
}

// OrdinaryCreateFromConstructor (clause 10.1.13) of a plain object, with the intrinsic prototype `fallback`.
function _routine_proto_object(newTarget, fallback) {
  const O = {};
  %InternalMethod("SetPrototypeOf", O, %Routine("proto_from_ctor", newTarget, fallback));
  return O;
}

// Object.defineProperty (clause 20.1.2.4).
function builtin_object_define_property(thisv, newTarget, callee, data, args, O, P, attributes) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const key = %ToPropertyKey(P);
  const desc = %Routine("to_property_descriptor", attributes);
  %Routine("define_property_or_throw", O, key, desc);
  return O;
}

// Object.getOwnPropertyDescriptor (clause 20.1.2.8).
function builtin_object_get_own_property_descriptor(thisv, newTarget, callee, data, args, O, P) {
  const obj = %ToObject(O);
  const key = %ToPropertyKey(P);
  return %Routine("from_property_descriptor", %InternalMethod("GetOwnProperty", obj, key));
}

// Object.getPrototypeOf (clause 20.1.2.12).
function builtin_object_get_prototype_of(thisv, newTarget, callee, data, args, O) {
  return %InternalMethod("GetPrototypeOf", %ToObject(O));
}

// Object.prototype.hasOwnProperty (clause 20.1.3.2).
function builtin_object_has_own_property(thisv, newTarget, callee, data, args, V) {
  const P = %ToPropertyKey(V);
  const O = %ToObject(thisv);
  return %Routine("has_own_property", O, P);
}

// Object.prototype.valueOf (clause 20.1.3.7).
function builtin_object_value_of(thisv) {
  return %ToObject(thisv);
}

// Object.prototype.toString (clause 20.1.3.6).
function builtin_object_to_string(thisv) {
  if (thisv === undefined) {
    return "[object Undefined]";
  }
  if (thisv === null) {
    return "[object Null]";
  }
  const O = %ToObject(thisv);
  let tag = "Object";
  if (%IsArray(O)) {
    tag = "Array";
  } else if (typeof O === "function") {
    tag = "Function";
  } else if (%HasBrand(O, 2)) {
    tag = "Error";
  } else if (%HasBrand(O, 4) || %GetSlot(O, 7, 25) !== undefined) {
    tag = "Arguments";
  } else if (%GetSlot(O, 7, 0) !== undefined) {
    tag = "Boolean";
  } else if (%GetSlot(O, 7, 1) !== undefined) {
    tag = "Number";
  } else if (%GetSlot(O, 7, 2) !== undefined) {
    tag = "String";
  } else if (%GetSlot(O, 7, 45) !== undefined) {
    tag = "RegExp";
  } else if (%GetSlot(O, 7, 47) !== undefined) {
    tag = "Date";
  }
  const custom = O[%WellKnown("Symbol.toStringTag")];
  if (typeof custom === "string") {
    tag = custom;
  }
  return "[object " + tag + "]";
}

// Function.prototype[@@hasInstance] (clause 20.2.3.6), that is OrdinaryHasInstance (clause 7.3.21).
function builtin_function_has_instance(thisv, newTarget, callee, data, args, V) {
  if (typeof thisv !== "function") {
    return false;
  }
  const bound = %GetSlot(thisv, 7, 10);
  if (bound !== undefined) {
    return %Routine("instance_of", V, bound);
  }
  if (V === null || (typeof V !== "object" && typeof V !== "function")) {
    return false;
  }
  const P = thisv.prototype;
  if (P === null || (typeof P !== "object" && typeof P !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  let O = V;
  while (true) {
    O = %InternalMethod("GetPrototypeOf", O);
    if (O === null) {
      return false;
    }
    if (O === P) {
      return true;
    }
  }
}

// The Boolean constructor (clause 20.3.1.1).
function builtin_boolean(thisv, newTarget, callee, data, args, value) {
  const b = !!value;
  if (newTarget === undefined) {
    return b;
  }
  const O = %Routine("proto_object", newTarget, %Get("%Boolean.prototype%"));
  %SetSlot(O, 7, 0, b);
  return O;
}



// The Number constructor (clause 21.1.1.1): no argument is +0; a BigInt argument converts without ToNumber.
function builtin_number(thisv, newTarget, callee, data, args, value) {
  let n = 0;
  if (%Ordinary("ListLength", args) !== 0) {
    const prim = %ToPrimitive(value, 1);
    n = typeof prim === "bigint" ? %bigint_to_number(prim) : +prim;
  }
  if (newTarget === undefined) {
    return n;
  }
  const O = %Routine("proto_object", newTarget, %Get("%Number.prototype%"));
  %SetSlot(O, 7, 1, n);
  return O;
}

// The methods of Number.prototype that take a count convert it with ToIntegerOrInfinity (clause 7.1.5), after the
// receiver and before anything else: `n - (n % 1)` is a NaN for an infinity, which every range below refuses, and the
// texts of a NaN and the infinities come before the range where the clause puts them there.

// Number.prototype.toString (clause 21.1.3.6).
function builtin_number_to_string(thisv, newTarget, callee, data, args, radix) {
  const x = %number_value_of(thisv);
  if (radix === undefined) {
    return `${x}`;
  }
  const n = +radix;
  const r = n !== n ? 0 : n - (n % 1);
  if (!(r >= 2 && r <= 36)) {
    %Throw("INVALID_RADIX");
  }
  if (r === 10 || x - x !== 0) {
    return `${x}`;
  }
  return %number_to_radix(x, r);
}

// Number.prototype.toFixed (clause 21.1.3.3).
function builtin_number_to_fixed(thisv, newTarget, callee, data, args, fractionDigits) {
  const x = %number_value_of(thisv);
  const n = +fractionDigits;
  const f = n !== n ? 0 : n - (n % 1);
  if (!(f >= 0 && f <= 100)) {
    %Throw("FRACTION_DIGITS_RANGE");
  }
  if (!(x > -1e21 && x < 1e21)) {
    return `${x}`;
  }
  return %number_to_fixed(x, f);
}

// Number.prototype.toExponential (clause 21.1.3.2).
function builtin_number_to_exponential(thisv, newTarget, callee, data, args, fractionDigits) {
  const x = %number_value_of(thisv);
  const n = +fractionDigits;
  const f = n !== n ? 0 : n - (n % 1);
  if (x - x !== 0) {
    return `${x}`;
  }
  if (!(f >= 0 && f <= 100)) {
    %Throw("FRACTION_DIGITS_RANGE");
  }
  return %number_to_exponential(x, fractionDigits === undefined ? undefined : f);
}

// Number.prototype.toPrecision (clause 21.1.3.5).
function builtin_number_to_precision(thisv, newTarget, callee, data, args, precision) {
  const x = %number_value_of(thisv);
  if (precision === undefined) {
    return `${x}`;
  }
  const n = +precision;
  const p = n !== n ? 0 : n - (n % 1);
  if (x - x !== 0) {
    return `${x}`;
  }
  if (!(p >= 1 && p <= 100)) {
    %Throw("PRECISION_RANGE");
  }
  return %number_to_precision(x, p);
}

// Number.prototype.toLocaleString (clause 21.1.3.4): the form ECMA-402 gives the locale "und" with default options. The
// two parameters that clause reserves are not read.
function builtin_number_to_locale_string(thisv) {
  return %number_format_pattern(%number_value_of(thisv));
}

// parseFloat and parseInt (clauses 19.2.4 and 19.2.5).
function builtin_parse_float(thisv, newTarget, callee, data, args, string) {
  return %number_parse_float(`${string}`);
}

function builtin_parse_int(thisv, newTarget, callee, data, args, string, radix) {
  const inputString = `${string}`;
  return %number_parse_int(inputString, radix | 0);
}

// The Symbol function (clause 20.4.1.1): not a constructor; the description is converted to a string.
function builtin_symbol(thisv, newTarget, callee, data, args, description) {
  if (newTarget !== undefined) {
    %Throw("NOT_CONSTRUCTOR");
  }
  if (description === undefined) {
    return %symbol_new(undefined);
  }
  return %symbol_new(`${description}`);
}

// ArraySetLength (clause 10.4.2.4), steps 3 to 6: the value of the descriptor is converted (which can run script), and
// the Array exotic object's [[DefineOwnProperty]] goes on with the number.
function _routine_array_set_length(A, Desc) {
  const value = Desc.value;
  const newLen = value >>> 0;
  const numberLen = +value;
  if (newLen !== numberLen) {
    %Throw("INVALID_ARRAY_LENGTH");
  }
  const d = {};
  %InternalMethod("SetPrototypeOf", d, null);
  %CreateDataPropertyOrThrow(d, "value", newLen);
  if (%HasProperty(Desc, "writable")) {
    %CreateDataPropertyOrThrow(d, "writable", Desc.writable);
  }
  if (%HasProperty(Desc, "enumerable")) {
    %CreateDataPropertyOrThrow(d, "enumerable", Desc.enumerable);
  }
  if (%HasProperty(Desc, "configurable")) {
    %CreateDataPropertyOrThrow(d, "configurable", Desc.configurable);
  }
  return %InternalMethod("DefineOwnProperty", A, "length", d);
}

// ArraySetLength's deletions (clause 10.4.2.4 from step 14) when there are many.
function _routine_array_truncate(A, length, writable) {
  return %array_truncate(A, length, writable);
}

// The Array constructor (clause 23.1.1.1).
function builtin_array(thisv, newTarget, callee, data, args, first) {
  const n = %Ordinary("ListLength", args);
  const A = [];
  if (newTarget !== undefined && newTarget !== callee) {
    %InternalMethod("SetPrototypeOf", A, %Routine("proto_from_ctor", newTarget, %Get("%Array.prototype%")));
  }
  if (n === 1) {
    if (typeof first !== "number") {
      %CreateDataPropertyOrThrow(A, 0, first);
    } else {
      const intLen = first >>> 0;
      if (intLen !== first) {
        %Throw("INVALID_ARRAY_LENGTH");
      }
      A.length = intLen;
    }
    return A;
  }
  let k = 0;
  while (k < n) {
    %CreateDataPropertyOrThrow(A, k, %Ordinary("ListGet", args, k));
    k = k + 1;
  }
  return A;
}

// ---- Array (clause 23.1) ------------------------------------------------------------------------------------------
//
// Every method is generic: its receiver is any object with a length. A loop that asks HasProperty of each index leaves
// out a run of absent ones where nothing can tell: array_next_index and array_previous_index answer the next index
// that is present, or the index they were asked about when the object or one above it has an internal method that
// script or a host could see called. `walk` is their own working list, one for each direction and range of a walk. A loop
// that only moves elements has, after each, array_copy_run move the plain ones of plain arrays that come next, all at
// once; it answers how many, and after a 0 it is not asked again for 16 steps (`bulk`).

// ArrayCreate (clause 10.4.2.2) with the running realm's %Array.prototype%.
function _routine_array_create(length) {
  if (length > 4294967295) {
    %Throw("INVALID_ARRAY_LENGTH");
  }
  const A = [];
  A.length = length;
  return A;
}

// ArraySpeciesCreate (clause 10.4.2.3).
function _routine_array_species_create(originalArray, length) {
  if (%IsArray(originalArray)) {
    let C = originalArray.constructor;
    if (C !== undefined) {
      const intrinsic = %Get("%Array%");
      if (C !== intrinsic && %Ordinary("IsConstructor", C) && C === %Ordinary("RealmIntrinsic", C, intrinsic)) {
        C = undefined; // another realm's Array
      } else if ((typeof C === "object" && C !== null) || typeof C === "function") {
        C = C[%WellKnown("Symbol.species")];
        if (C === null) {
          C = undefined;
        }
      }
    }
    if (C !== undefined) {
      if (!%Ordinary("IsConstructor", C)) {
        %Throw("NOT_CONSTRUCTOR");
      }
      return %Construct(C, [length], C);
    }
  }
  return %Routine("array_create", length);
}

// ToIntegerOrInfinity of an index counted from the end when it is negative, held to 0 and `len`.
function _routine_relative_index(value, len) {
  const n = %math_trunc(+value);
  if (n < 0) {
    return len + n > 0 ? len + n : 0;
  }
  return n >= len ? len : n > 0 ? n : 0;
}

// Array.from (clause 23.1.2.1).
function builtin_array_from(thisv, newTarget, callee, data, args, items, mapper, thisArg) {
  const C = thisv;
  const mapping = mapper !== undefined;
  if (mapping && typeof mapper !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const using = %GetMethod(items, %WellKnown("Symbol.iterator"));
  if (using !== undefined) {
    const A = %Ordinary("IsConstructor", C) ? %Construct(C, [], C) : [];
    const iterator = %Call(using, items);
    if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
      %Throw("NOT_AN_OBJECT");
    }
    const next = iterator.next;
    let k = 0;
    for (;;) {
      if (k >= 9007199254740991) {
        %Routine("iterator_close", iterator, true);
        %Throw("LENGTH_OVERFLOW");
      }
      const result = %Call(next, iterator);
      if ((typeof result !== "object" || result === null) && typeof result !== "function") {
        %Throw("ITERATOR_RESULT_NOT_OBJECT");
      }
      if (result.done) {
        A.length = k;
        return A;
      }
      let value = result.value;
      try {
        if (mapping) {
          value = %Call(mapper, thisArg, value, k);
        }
        %CreateDataPropertyOrThrow(A, k, value);
      } catch (error) {
        %Routine("iterator_close", iterator, true);
        throw error;
      }
      k = k + 1;
    }
  }
  const arrayLike = %ToObject(items);
  const len = %ToLength(arrayLike.length);
  const A = %Ordinary("IsConstructor", C) ? %Construct(C, [len], C) : %Routine("array_create", len);
  let k = 0;
  while (k < len) {
    let value = arrayLike[k];
    if (mapping) {
      value = %Call(mapper, thisArg, value, k);
    }
    %CreateDataPropertyOrThrow(A, k, value);
    k = k + 1;
  }
  A.length = len;
  return A;
}

// Array.of (clause 23.1.2.4).
function builtin_array_of(thisv, newTarget, callee, data, args) {
  const len = %Ordinary("ListLength", args);
  const A = %Ordinary("IsConstructor", thisv) ? %Construct(thisv, [len], thisv) : %Routine("array_create", len);
  let k = 0;
  while (k < len) {
    %CreateDataPropertyOrThrow(A, k, %Ordinary("ListGet", args, k));
    k = k + 1;
  }
  A.length = len;
  return A;
}

// get Array[@@species] (clause 23.1.2.6).
function builtin_array_get_species(thisv) {
  return thisv;
}

// Array.prototype.at (clause 23.1.3.1).
function builtin_array_at(thisv, newTarget, callee, data, args, index) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const relative = %math_trunc(+index);
  const k = relative >= 0 ? relative : relative < 0 ? len + relative : 0;
  if (k < 0 || k >= len) {
    return undefined;
  }
  return O[k];
}

// Array.prototype.concat (clause 23.1.3.2).
function builtin_array_concat(thisv, newTarget, callee, data, args) {
  const O = %ToObject(thisv);
  const A = %Routine("array_species_create", O, 0);
  const count = %Ordinary("ListLength", args);
  let n = 0;
  let i = -1;
  while (i < count) {
    const E = i < 0 ? O : %Ordinary("ListGet", args, i);
    i = i + 1;
    let spreadable = false;
    if (typeof E === "object" ? E !== null : typeof E === "function" || (typeof E === "undefined" && E !== undefined)) {
      spreadable = E[%WellKnown("Symbol.isConcatSpreadable")];
      spreadable = spreadable !== undefined ? !!spreadable : %IsArray(E);
    }
    if (spreadable) {
      const len = %ToLength(E.length);
      if (n + len > 9007199254740991) {
        %Throw("LENGTH_OVERFLOW");
      }
      %Routine("array_copy_present", E, 0, len, A, n);
      n = n + len;
    } else {
      if (n >= 9007199254740991) {
        %Throw("LENGTH_OVERFLOW");
      }
      %CreateDataPropertyOrThrow(A, n, E);
      n = n + 1;
    }
  }
  A.length = n;
  return A;
}

// The step of copyWithin, shift, splice and unshift: `count` properties from index `from` on are set at index `to` on, one
// at a time from the first, or from the last when `backward`; where one is absent its place is deleted. An index where
// both are absent is left out: the deletion would change nothing.
function _routine_array_move(O, from, to, count, backward) {
  let walkFrom;
  let walkTo;
  let bulk = 0;
  let i = 0;
  while (i < count) {
    const at = backward ? count - 1 - i : i;
    i = i + 1;
    if (%HasProperty(O, from + at)) {
      O[to + at] = O[from + at];
      if (i >= bulk && i < count) {
        const n = backward ? %array_copy_run(O, to, O, from, count - i, true)
                           : %array_copy_run(O, to + i, O, from + i, count - i, false);
        i = i + n;
        if (n === 0) {
          bulk = i + 16;
        }
      }
    } else {
      delete O[to + at];
      if (i < count) {
        if (walkFrom === undefined) {
          walkFrom = %Ordinary("KeyList", 3);
          walkTo = %Ordinary("KeyList", 3);
        }
        if (backward) {
          const last = count - 1 - i;
          const a = %array_previous_index(O, from + last, from, walkFrom) - from;
          const b = %array_previous_index(O, to + last, to, walkTo) - to;
          i = count - 1 - (a > b ? a : b);
        } else {
          const a = %array_next_index(O, from + i, from + count, walkFrom) - from;
          const b = %array_next_index(O, to + i, to + count, walkTo) - to;
          i = a < b ? a : b;
        }
      }
    }
  }
}

// Array.prototype.copyWithin (clause 23.1.3.4).
function builtin_array_copy_within(thisv, newTarget, callee, data, args, target, start, end) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const to = %Routine("relative_index", target, len);
  const from = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  const count = final - from < len - to ? final - from : len - to;
  if (count > 0) {
    %Routine("array_move", O, from, to, count, from < to && to < from + count);
  }
  return O;
}

// Array.prototype.every (clause 23.1.3.6).
function builtin_array_every(thisv, newTarget, callee, data, args, callback, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      if (!%Call(callback, thisArg, O[k], k, O)) {
        return false;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  return true;
}

// Array.prototype.fill (clause 23.1.3.7).
function builtin_array_fill(thisv, newTarget, callee, data, args, value, start, end) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  let k = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  let bulk = 0;
  while (k < final) {
    O[k] = value;
    k = k + 1;
    if (k >= bulk && k < final) {
      const n = %array_fill_run(O, k, value, final - k);
      k = k + n;
      if (n === 0) {
        bulk = k + 16;
      }
    }
  }
  return O;
}

// Array.prototype.filter (clause 23.1.3.8).
function builtin_array_filter(thisv, newTarget, callee, data, args, callback, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const A = %Routine("array_species_create", O, 0);
  let walk;
  let to = 0;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      const kValue = O[k];
      if (%Call(callback, thisArg, kValue, k, O)) {
        %CreateDataPropertyOrThrow(A, to, kValue);
        to = to + 1;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  return A;
}

// Array.prototype.find and findIndex (clauses 23.1.3.9 and 23.1.3.10) over FindViaPredicate (clause 23.1.3.12.1):
// `data` is 1 for the index.
function builtin_array_find(thisv, newTarget, callee, data, args, predicate, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof predicate !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let k = 0;
  while (k < len) {
    const kValue = O[k];
    if (%Call(predicate, thisArg, kValue, k, O)) {
      return data === 1 ? k : kValue;
    }
    k = k + 1;
  }
  return data === 1 ? -1 : undefined;
}

// Array.prototype.findLast and findLastIndex (clauses 23.1.3.11 and 23.1.3.12): `data` is 1 for the index.
function builtin_array_find_last(thisv, newTarget, callee, data, args, predicate, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof predicate !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let k = len - 1;
  while (k >= 0) {
    const kValue = O[k];
    if (%Call(predicate, thisArg, kValue, k, O)) {
      return data === 1 ? k : kValue;
    }
    k = k - 1;
  }
  return data === 1 ? -1 : undefined;
}

// FlattenIntoArray (clause 23.1.3.13.1); a mapper that is undefined is an absent one.
function _routine_flatten_into_array(target, source, sourceLen, start, depth, mapper, thisArg) {
  let targetIndex = start;
  let walk;
  let k = 0;
  while (k < sourceLen) {
    if (%HasProperty(source, k)) {
      let element = source[k];
      if (mapper !== undefined) {
        element = %Call(mapper, thisArg, element, k, source);
      }
      if (depth > 0 && %IsArray(element)) {
        targetIndex = %Routine("flatten_into_array", target, element, %ToLength(element.length), targetIndex, depth - 1,
            undefined, undefined);
      } else {
        if (targetIndex >= 9007199254740991) {
          %Throw("LENGTH_OVERFLOW");
        }
        %CreateDataPropertyOrThrow(target, targetIndex, element);
        targetIndex = targetIndex + 1;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(source, k + 1, sourceLen, walk);
    }
  }
  return targetIndex;
}

// Array.prototype.flat (clause 23.1.3.13).
function builtin_array_flat(thisv, newTarget, callee, data, args, depth) {
  const O = %ToObject(thisv);
  const sourceLen = %ToLength(O.length);
  let depthNum = 1;
  if (depth !== undefined) {
    depthNum = %math_trunc(+depth);
    if (!(depthNum > 0)) {
      depthNum = 0;
    }
  }
  const A = %Routine("array_species_create", O, 0);
  %Routine("flatten_into_array", A, O, sourceLen, 0, depthNum, undefined, undefined);
  return A;
}

// Array.prototype.flatMap (clause 23.1.3.14).
function builtin_array_flat_map(thisv, newTarget, callee, data, args, mapper, thisArg) {
  const O = %ToObject(thisv);
  const sourceLen = %ToLength(O.length);
  if (typeof mapper !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const A = %Routine("array_species_create", O, 0);
  %Routine("flatten_into_array", A, O, sourceLen, 0, 1, mapper, thisArg);
  return A;
}

// Array.prototype.forEach (clause 23.1.3.15).
function builtin_array_for_each(thisv, newTarget, callee, data, args, callback, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      %Call(callback, thisArg, O[k], k, O);
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
}

// Array.prototype.includes (clause 23.1.3.16). It reads absent elements, as undefined, so a run of them is left out only
// when undefined is not what it looks for.
function builtin_array_includes(thisv, newTarget, callee, data, args, searchElement, fromIndex) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (len === 0) {
    return false;
  }
  let walk;
  let k = %Routine("relative_index", fromIndex, len);
  while (k < len) {
    const element = O[k];
    k = k + 1;
    if (element === searchElement || (element !== element && searchElement !== searchElement)) {
      return true;
    }
    if (element === undefined && k < len) {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k, len, walk);
    }
  }
  return false;
}

// Array.prototype.indexOf (clause 23.1.3.17).
function builtin_array_index_of(thisv, newTarget, callee, data, args, searchElement, fromIndex) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (len === 0) {
    return -1;
  }
  let walk;
  let k = %Routine("relative_index", fromIndex, len);
  while (k < len) {
    if (%HasProperty(O, k)) {
      if (O[k] === searchElement) {
        return k;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  return -1;
}

// Array.prototype.join and toLocaleString (clauses 23.1.3.18 and 23.1.3.32; `data` is 1 for the second, which asks each
// element for its text and whose separator is ","). The texts are collected and copied once, at the end: a string is a
// part, and a Number is that many empty elements in a row. An object whose join is under way already is the empty String,
// where the edition's steps would not end: every browser answers that, before it reads the object (documentation/design.md,
// "Joining").
function builtin_array_join(thisv, newTarget, callee, data, args, separator) {
  const O = %ToObject(thisv);
  if (%array_join_enter(O)) {
    return "";
  }
  const len = %ToLength(O.length);
  const sep = data === 1 || separator === undefined ? "," : `${separator}`;
  const width = sep.length;
  const cap = %string_units_cap();
  const parts = [];
  let units = 0;
  let n = 0;
  let empty = 0;
  let walk;
  let k = 0;
  while (k < len) {
    const element = O[k];
    k = k + 1;
    if (element === undefined || element === null) {
      empty = empty + 1;
      if (element === undefined && k < len) {
        if (walk === undefined) {
          walk = %Ordinary("KeyList", 3);
        }
        const next = %array_next_index(O, k, len, walk);
        empty = empty + (next - k);
        k = next;
      }
    } else {
      let S;
      if (data === 1) {
        const f = element.toLocaleString;
        if (typeof f !== "function") {
          %Throw("NOT_CALLABLE");
        }
        S = `${%Call(f, element)}`;
      } else {
        S = `${element}`;
      }
      if (empty !== 0) {
        %CreateDataPropertyOrThrow(parts, n, empty);
        n = n + 1;
        empty = 0;
      }
      %CreateDataPropertyOrThrow(parts, n, S);
      n = n + 1;
      units = units + S.length;
    }
    if (units + (k - 1) * width > cap) {
      %Throw("STRING_LENGTH");
    }
  }
  if (empty !== 0) {
    %CreateDataPropertyOrThrow(parts, n, empty);
  }
  return %array_join_copy(parts, sep);
}

// Array.prototype.lastIndexOf (clause 23.1.3.20).
function builtin_array_last_index_of(thisv, newTarget, callee, data, args, searchElement, fromIndex) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (len === 0) {
    return -1;
  }
  let k = len - 1;
  if (%Ordinary("ListLength", args) > 1) {
    const n = %math_trunc(+fromIndex);
    k = n >= 0 ? (n < k ? n + 0 : k) : n < 0 ? len + n : 0;
  }
  let walk;
  while (k >= 0) {
    if (%HasProperty(O, k)) {
      if (O[k] === searchElement) {
        return k;
      }
      k = k - 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_previous_index(O, k - 1, 0, walk);
    }
  }
  return -1;
}

// Array.prototype.map (clause 23.1.3.21).
function builtin_array_map(thisv, newTarget, callee, data, args, callback, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const A = %Routine("array_species_create", O, len);
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      %CreateDataPropertyOrThrow(A, k, %Call(callback, thisArg, O[k], k, O));
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  return A;
}

// Array.prototype.pop (clause 23.1.3.22).
function builtin_array_pop(thisv) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (len === 0) {
    O.length = 0;
    return undefined;
  }
  const element = O[len - 1];
  delete O[len - 1];
  O.length = len - 1;
  return element;
}

// Array.prototype.push (clause 23.1.3.23).
function builtin_array_push(thisv, newTarget, callee, data, args) {
  const O = %ToObject(thisv);
  let len = %ToLength(O.length);
  const n = %Ordinary("ListLength", args);
  if (len + n > 9007199254740991) {
    %Throw("LENGTH_OVERFLOW");
  }
  let k = 0;
  while (k < n) {
    O[len] = %Ordinary("ListGet", args, k);
    len = len + 1;
    k = k + 1;
  }
  O.length = len;
  return len;
}

// Array.prototype.reduce (clause 23.1.3.24).
function builtin_array_reduce(thisv, newTarget, callee, data, args, callback, initialValue) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let found = %Ordinary("ListLength", args) > 1;
  let accumulator = initialValue;
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      accumulator = found ? %Call(callback, undefined, accumulator, O[k], k, O) : O[k];
      found = true;
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  if (!found) {
    %Throw("REDUCE_OF_EMPTY_ARRAY");
  }
  return accumulator;
}

// Array.prototype.reduceRight (clause 23.1.3.25).
function builtin_array_reduce_right(thisv, newTarget, callee, data, args, callback, initialValue) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let found = %Ordinary("ListLength", args) > 1;
  let accumulator = initialValue;
  let walk;
  let k = len - 1;
  while (k >= 0) {
    if (%HasProperty(O, k)) {
      accumulator = found ? %Call(callback, undefined, accumulator, O[k], k, O) : O[k];
      found = true;
      k = k - 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_previous_index(O, k - 1, 0, walk);
    }
  }
  if (!found) {
    %Throw("REDUCE_OF_EMPTY_ARRAY");
  }
  return accumulator;
}

// Array.prototype.reverse (clause 23.1.3.26). A pair of which neither is present is left alone.
function builtin_array_reverse(thisv) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const middle = (len - (len % 2)) / 2;
  let walkLower;
  let walkUpper;
  let lower = 0;
  while (lower < middle) {
    const upper = len - lower - 1;
    let lowerValue;
    let upperValue;
    const lowerExists = %HasProperty(O, lower);
    if (lowerExists) {
      lowerValue = O[lower];
    }
    const upperExists = %HasProperty(O, upper);
    if (upperExists) {
      upperValue = O[upper];
    }
    if (upperExists) {
      O[lower] = upperValue;
    } else if (lowerExists) {
      delete O[lower];
    }
    if (lowerExists) {
      O[upper] = lowerValue;
    } else if (upperExists) {
      delete O[upper];
    }
    lower = lower + 1;
    if (!lowerExists && !upperExists && lower < middle) {
      if (walkLower === undefined) {
        walkLower = %Ordinary("KeyList", 3);
        walkUpper = %Ordinary("KeyList", 3);
      }
      const a = %array_next_index(O, lower, middle, walkLower);
      const b = len - 1 - %array_previous_index(O, len - 1 - lower, len - middle, walkUpper);
      lower = a < b ? a : b;
    }
  }
  return O;
}

// Array.prototype.shift (clause 23.1.3.27).
function builtin_array_shift(thisv) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (len === 0) {
    O.length = 0;
    return undefined;
  }
  const first = O[0];
  if (len > 1) {
    %Routine("array_move", O, 1, 0, len - 1, false);
  }
  delete O[len - 1];
  O.length = len - 1;
  return first;
}

// Array.prototype.slice (clause 23.1.3.28).
function builtin_array_slice(thisv, newTarget, callee, data, args, start, end) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const from = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  const count = final > from ? final - from : 0;
  const A = %Routine("array_species_create", O, count);
  %Routine("array_copy_present", O, from, count, A, 0);
  A.length = count;
  return A;
}

// The properties present among the `count` from index `from` on, defined on A from index `to` on.
function _routine_array_copy_present(O, from, count, A, to) {
  let walk;
  let bulk = 0;
  let k = 0;
  while (k < count) {
    if (%HasProperty(O, from + k)) {
      %CreateDataPropertyOrThrow(A, to + k, O[from + k]);
      k = k + 1;
      if (k >= bulk && k < count) {
        const n = %array_copy_run(A, to + k, O, from + k, count - k, false);
        k = k + n;
        if (n === 0) {
          bulk = k + 16;
        }
      }
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, from + k + 1, from + count, walk) - from;
    }
  }
}

// The `count` elements from index `from` on, an absent one as undefined, defined on A from index `to` on.
function _routine_array_copy_all(O, from, count, A, to) {
  let bulk = 0;
  let k = 0;
  while (k < count) {
    %CreateDataPropertyOrThrow(A, to + k, O[from + k]);
    k = k + 1;
    if (k >= bulk && k < count) {
      const n = %array_copy_run(A, to + k, O, from + k, count - k, false);
      k = k + n;
      if (n === 0) {
        bulk = k + 16;
      }
    }
  }
}

// Array.prototype.some (clause 23.1.3.29).
function builtin_array_some(thisv, newTarget, callee, data, args, callback, thisArg) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(O, k)) {
      if (%Call(callback, thisArg, O[k], k, O)) {
        return true;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(O, k + 1, len, walk);
    }
  }
  return false;
}

// Array.prototype.sort (clause 23.1.3.30). SortIndexedProperties collects the elements first, so a comparator that changes
// the array changes nothing of what is sorted. An undefined element is after every other and is never compared. Nothing is
// asked of an object of one element or none past its length, as in every browser and in the draft after the 17th edition
// (documentation/design.md, "Sorting").
function builtin_array_sort(thisv, newTarget, callee, data, args, comparator) {
  if (comparator !== undefined && typeof comparator !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const obj = %ToObject(thisv);
  const len = %ToLength(obj.length);
  if (len <= 1) {
    return obj;
  }
  const items = [];
  let n = 0;
  let present = 0;
  let walk;
  let k = 0;
  while (k < len) {
    if (%HasProperty(obj, k)) {
      const kValue = obj[k];
      present = present + 1;
      if (kValue !== undefined) {
        %CreateDataPropertyOrThrow(items, n, kValue);
        n = n + 1;
      }
      k = k + 1;
    } else {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      k = %array_next_index(obj, k + 1, len, walk);
    }
  }
  const sorted = %Routine("array_sort_list", items, n, comparator);
  let bulk = 0;
  let j = 0;
  while (j < n) {
    obj[j] = sorted[j];
    j = j + 1;
    if (j >= bulk && j < n) {
      const moved = %array_copy_run(obj, j, sorted, j, n - j, false);
      j = j + moved;
      if (moved === 0) {
        bulk = j + 16;
      }
    }
  }
  while (j < present) {
    obj[j] = undefined;
    j = j + 1;
  }
  walk = undefined;
  while (j < len) {
    delete obj[j];
    j = j + 1;
    if (j < len) {
      if (walk === undefined) {
        walk = %Ordinary("KeyList", 3);
      }
      j = %array_next_index(obj, j, len, walk);
    }
  }
  return obj;
}

// Sorts a list, an array of the engine's own with `n` elements and no hole, and answers it. With no comparator the order
// is that of the elements' strings (CompareArrayElements, clause 23.1.3.30.2): strings and Numbers are compared as they
// are, by a kernel that writes a Number's digits as it goes; when there is any other element, each is converted once, in
// order, and carried as a pair with its string. Nothing is compared, or converted, when there is one element or none.
function _routine_array_sort_list(a, n, comparator) {
  if (n < 2) {
    return a;
  }
  if (comparator !== undefined) {
    %Routine("merge_sort", a, n, comparator);
    return a;
  }
  let i = 0;
  while (i < n && (typeof a[i] === "string" || typeof a[i] === "number")) {
    i = i + 1;
  }
  const paired = i < n;
  if (paired) {
    i = 0;
    while (i < n) {
      const value = a[i];
      a[i] = %Ordinary("ListPair", `${value}`, value);
      i = i + 1;
    }
  }
  %Routine("merge_sort", a, n, undefined);
  if (paired) {
    i = 0;
    while (i < n) {
      a[i] = %Ordinary("ListGet", a[i], 1);
      i = i + 1;
    }
  }
  return a;
}

// A stable merge sort that takes the runs the list already has and merges them in the order of powersort (Munro and Wild,
// "Nearly-Optimal Mergesorts: Fast, Practical Sorting Methods That Optimally Adapt to Existing Runs", 2018): two runs
// that lie side by side have a power, the depth of the node between them in a nearly optimal merge tree, and a run is
// merged before a neighbor of a lower power. n log2 n comparisons at most, about n for a list in order. A run shorter
// than 16 is made longer by binary insertion. An inconsistent comparator gives some order of the same elements.
function _routine_merge_sort(a, n, comparator) {
  const spare = [];
  const starts = []; // the runs waiting, from the left, with the power between each and the one after it
  const powers = [];
  let waiting = 0;
  let start = 0;
  let end = %Routine("merge_sort_run", a, 0, n, comparator);
  while (end < n) {
    const next = %Routine("merge_sort_run", a, end, n, comparator);
    // The power: the number of binary digits up to the first in which the middles of the two runs, as fractions of the
    // whole, differ. Both are held times 2n.
    let left = start + end;
    let right = end + next;
    let power = 0;
    let differ = false;
    while (!differ) {
      power = power + 1;
      left = left * 2;
      right = right * 2;
      const l = left >= 2 * n;
      const r = right >= 2 * n;
      if (l) {
        left = left - 2 * n;
      }
      if (r) {
        right = right - 2 * n;
      }
      differ = l !== r;
    }
    while (waiting > 0 && powers[waiting - 1] > power) {
      waiting = waiting - 1;
      %Routine("merge_runs", a, starts[waiting], start, end, comparator, spare);
      start = starts[waiting];
    }
    %CreateDataPropertyOrThrow(starts, waiting, start);
    %CreateDataPropertyOrThrow(powers, waiting, power);
    waiting = waiting + 1;
    start = end;
    end = next;
  }
  while (waiting > 0) {
    waiting = waiting - 1;
    %Routine("merge_runs", a, starts[waiting], start, n, comparator, spare);
    start = starts[waiting];
  }
}

// One run from index `start` on: the longest that is there, turned round when it goes strictly down, and made 16 long by
// inserting the elements after it. Answers where it ends.
function _routine_merge_sort_run(a, start, n, comparator) {
  let end = start + 1;
  if (end === n) {
    return n;
  }
  const down = (comparator === undefined ? %array_compare_default(a[end], a[start])
                                         : +%Call(comparator, undefined, a[end], a[start])) < 0;
  end = end + 1;
  while (end < n && (comparator === undefined ? %array_compare_default(a[end], a[end - 1])
                                              : +%Call(comparator, undefined, a[end], a[end - 1])) < 0 === down) {
    end = end + 1;
  }
  if (down) {
    let i = start;
    let j = end - 1;
    while (i < j) {
      const x = a[i];
      a[i] = a[j];
      a[j] = x;
      i = i + 1;
      j = j - 1;
    }
  }
  const stop = start + 16 < n ? start + 16 : n;
  while (end < stop) {
    const x = a[end];
    let low = start;
    let high = end;
    while (low < high) { // the first place whose element is after x
      const mid = (low + high) >> 1;
      if ((comparator === undefined ? %array_compare_default(x, a[mid]) : +%Call(comparator, undefined, x, a[mid])) < 0) {
        high = mid;
      } else {
        low = mid + 1;
      }
    }
    let i = end;
    while (i > low) {
      a[i] = a[i - 1];
      i = i - 1;
    }
    a[low] = x;
    end = end + 1;
  }
  return end;
}

// Merges the runs that lie from `start` to `mid` and from `mid` to `end`, with the shorter of them copied to `spare`. Of
// two equal elements the left run's goes first.
function _routine_merge_runs(a, start, mid, end, comparator, spare) {
  let i = 0;
  if (mid - start <= end - mid) {
    const n = mid - start;
    %Routine("array_copy_all", a, start, n, spare, 0);
    let j = mid;
    let k = start;
    while (i < n && j < end) {
      if ((comparator === undefined ? %array_compare_default(a[j], spare[i])
                                    : +%Call(comparator, undefined, a[j], spare[i])) < 0) {
        a[k] = a[j];
        j = j + 1;
      } else {
        a[k] = spare[i];
        i = i + 1;
      }
      k = k + 1;
    }
    %Routine("array_copy_all", spare, i, n - i, a, k);
    return;
  }
  const n = end - mid;
  %Routine("array_copy_all", a, mid, n, spare, 0);
  i = n - 1;
  let j = mid - 1;
  let k = end - 1;
  while (i >= 0 && j >= start) {
    if ((comparator === undefined ? %array_compare_default(spare[i], a[j])
                                  : +%Call(comparator, undefined, spare[i], a[j])) < 0) {
      a[k] = a[j];
      j = j - 1;
    } else {
      a[k] = spare[i];
      i = i - 1;
    }
    k = k - 1;
  }
  %Routine("array_copy_all", spare, 0, i + 1, a, start);
}

// Array.prototype.splice (clause 23.1.3.31).
function builtin_array_splice(thisv, newTarget, callee, data, args, start, deleteCount) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const from = %Routine("relative_index", start, len);
  const given = %Ordinary("ListLength", args);
  const itemCount = given > 2 ? given - 2 : 0;
  const removed = given === 0 ? 0 : given === 1 ? len - from : %Routine("splice_count", deleteCount, len - from);
  if (len - removed + itemCount > 9007199254740991) {
    %Throw("LENGTH_OVERFLOW");
  }
  const A = %Routine("array_species_create", O, removed);
  %Routine("array_copy_present", O, from, removed, A, 0);
  A.length = removed;
  const newLen = len - removed + itemCount;
  if (itemCount !== removed) {
    %Routine("array_move", O, from + removed, from + itemCount, len - removed - from, itemCount > removed);
    let walk;
    let k = len;
    while (k > newLen) {
      k = k - 1;
      delete O[k];
      if (k > newLen) {
        if (walk === undefined) {
          walk = %Ordinary("KeyList", 3);
        }
        k = %array_previous_index(O, k - 1, newLen, walk) + 1;
      }
    }
  }
  let k = 0;
  while (k < itemCount) {
    O[from + k] = %Ordinary("ListGet", args, k + 2);
    k = k + 1;
  }
  O.length = newLen;
  return A;
}

// The count splice and toSpliced are given, held to 0 and what is there.
function _routine_splice_count(count, most) {
  const n = %math_trunc(+count);
  return n >= most ? most : n > 0 ? n : 0;
}

// Array.prototype.toReversed (clause 23.1.3.33).
function builtin_array_to_reversed(thisv) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const A = %Routine("array_create", len);
  let k = 0;
  while (k < len) {
    %CreateDataPropertyOrThrow(A, k, O[len - k - 1]);
    k = k + 1;
  }
  return A;
}

// Array.prototype.toSorted (clause 23.1.3.34).
function builtin_array_to_sorted(thisv, newTarget, callee, data, args, comparator) {
  if (comparator !== undefined && typeof comparator !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const A = %Routine("array_create", len);
  const items = [];
  let n = 0;
  let k = 0;
  while (k < len) {
    const kValue = O[k];
    if (kValue !== undefined) {
      %CreateDataPropertyOrThrow(items, n, kValue);
      n = n + 1;
    }
    k = k + 1;
  }
  const sorted = %Routine("array_sort_list", items, n, comparator);
  k = 0;
  while (k < len) {
    %CreateDataPropertyOrThrow(A, k, k < n ? sorted[k] : undefined);
    k = k + 1;
  }
  return A;
}

// Array.prototype.toSpliced (clause 23.1.3.35).
function builtin_array_to_spliced(thisv, newTarget, callee, data, args, start, skipCount) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const from = %Routine("relative_index", start, len);
  const given = %Ordinary("ListLength", args);
  const insertCount = given > 2 ? given - 2 : 0;
  const skipped = given === 0 ? 0 : given === 1 ? len - from : %Routine("splice_count", skipCount, len - from);
  const newLen = len - skipped + insertCount;
  if (newLen > 9007199254740991) {
    %Throw("LENGTH_OVERFLOW");
  }
  const A = %Routine("array_create", newLen);
  %Routine("array_copy_all", O, 0, from, A, 0);
  let i = 0;
  while (i < insertCount) {
    %CreateDataPropertyOrThrow(A, from + i, %Ordinary("ListGet", args, i + 2));
    i = i + 1;
  }
  %Routine("array_copy_all", O, from + skipped, len - from - skipped, A, from + insertCount);
  return A;
}

// Array.prototype.toString (clause 23.1.3.36).
function builtin_array_to_string(thisv) {
  const array = %ToObject(thisv);
  const func = array.join;
  return %Call(typeof func === "function" ? func : %Get("%Object.prototype.toString%"), array);
}

// Array.prototype.unshift (clause 23.1.3.37).
function builtin_array_unshift(thisv, newTarget, callee, data, args) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const argCount = %Ordinary("ListLength", args);
  if (argCount > 0) {
    if (len + argCount > 9007199254740991) {
      %Throw("LENGTH_OVERFLOW");
    }
    %Routine("array_move", O, 0, argCount, len, true);
    let j = 0;
    while (j < argCount) {
      O[j] = %Ordinary("ListGet", args, j);
      j = j + 1;
    }
  }
  O.length = len + argCount;
  return len + argCount;
}

// Array.prototype.with (clause 23.1.3.39).
function builtin_array_with(thisv, newTarget, callee, data, args, index, value) {
  const O = %ToObject(thisv);
  const len = %ToLength(O.length);
  const relative = %math_trunc(+index);
  const actualIndex = relative >= 0 ? relative : relative < 0 ? len + relative : 0;
  if (actualIndex >= len || actualIndex < 0) {
    %Throw("INDEX_OUT_OF_RANGE");
  }
  const A = %Routine("array_create", len);
  %Routine("array_copy_all", O, 0, actualIndex, A, 0);
  %CreateDataPropertyOrThrow(A, actualIndex, value);
  %Routine("array_copy_all", O, actualIndex + 1, len - actualIndex - 1, A, actualIndex + 1);
  return A;
}

// ---- String and the iterator prototypes (clauses 22.1, 23.1.5, 27.1) ----------------------------------------------

// The String constructor (clause 22.1.1.1).
function builtin_string(thisv, newTarget, callee, data, args, value) {
  let s = "";
  if (%Ordinary("ListLength", args) !== 0) {
    if (newTarget === undefined && typeof value === "symbol") {
      return %symbol_descriptive_string(value);
    }
    s = `${value}`;
  }
  if (newTarget === undefined) {
    return s;
  }
  return %string_create(s, %Routine("proto_from_ctor", newTarget, %Get("%String.prototype%")));
}

// thisStringValue (clause 22.1.3.35.1) and String.prototype.valueOf.
function builtin_string_value_of(thisv) {
  if (typeof thisv === "string") {
    return thisv;
  }
  if (thisv !== null && typeof thisv === "object") {
    const s = %GetSlot(thisv, 7, 2);
    if (s !== undefined) {
      return s;
    }
  }
  %Throw("INCOMPATIBLE_RECEIVER");
}

// String.prototype.toString (clause 22.1.3.28).
function builtin_string_to_string(thisv) {
  if (typeof thisv === "string") {
    return thisv;
  }
  if (thisv !== null && typeof thisv === "object") {
    const s = %GetSlot(thisv, 7, 2);
    if (s !== undefined) {
      return s;
    }
  }
  %Throw("INCOMPATIBLE_RECEIVER");
}

// The methods of String.prototype convert the receiver, then their arguments in order, and hand primitives to a kernel.
// A kernel that takes a place in a string takes any Number: it reads a NaN as 0, drops a fraction and holds the place to
// the string, which is ToIntegerOrInfinity and the clamping of the clauses at once.

// RequireObjectCoercible (clause 7.2.1) and ToString of a receiver that is no String.
function _routine_string_receiver(O) {
  if (O === undefined || O === null) {
    %ToObject(O);
  }
  return `${O}`;
}

// The place a relative index names in a string of `size` units: from the end when it is below zero.
function _routine_string_relative(n, size) {
  if (n <= -1) {
    return n > -size ? size + (n - (n % 1)) : 0;
  }
  return n < size ? n - (n % 1) : n >= size ? size : 0;
}

// IsRegExp (clause 7.2.8).
function _routine_is_regexp(argument) {
  if (argument === null || (typeof argument !== "object" && typeof argument !== "function")) {
    return false;
  }
  const matcher = argument[%WellKnown("Symbol.match")];
  if (matcher !== undefined) {
    return !!matcher;
  }
  return %GetSlot(argument, 7, 45) !== undefined; // [[RegExpMatcher]]
}

// The search string of includes, startsWith and endsWith, which refuse a regular expression.
function _routine_string_needle(searchString) {
  if (typeof searchString === "string") {
    return searchString;
  }
  if (%Routine("is_regexp", searchString)) {
    %Throw("SEARCH_IS_REGEXP");
  }
  return `${searchString}`;
}

// What matchAll and replaceAll ask of a regular expression: the flag g.
function _routine_string_global(regexp) {
  if (%Routine("is_regexp", regexp)) {
    const flags = regexp.flags;
    if (flags === undefined || flags === null) {
      %ToObject(flags);
    }
    if (%string_search(`${flags}`, "g", 0, 0) < 0) {
      %Throw("REGEXP_NOT_GLOBAL");
    }
  }
}

// String.fromCharCode (clause 22.1.2.1).
function builtin_string_from_char_code(thisv, newTarget, callee, data, args) {
  const whole = %string_from_units(args, false);
  if (whole !== undefined) {
    return whole;
  }
  const n = %Ordinary("ListLength", args);
  let result = "";
  let k = 0;
  while (k < n) {
    result = result + %string_from_units(+%Ordinary("ListGet", args, k), false);
    k = k + 1;
  }
  return result;
}

// String.fromCodePoint (clause 22.1.2.2).
function builtin_string_from_code_point(thisv, newTarget, callee, data, args) {
  const whole = %string_from_units(args, true);
  if (whole !== undefined) {
    return whole;
  }
  const n = %Ordinary("ListLength", args);
  let result = "";
  let k = 0;
  while (k < n) {
    const point = %string_from_units(+%Ordinary("ListGet", args, k), true);
    if (point === undefined) {
      %Throw("INVALID_CODE_POINT");
    }
    result = result + point;
    k = k + 1;
  }
  return result;
}

// String.raw (clause 22.1.2.4).
function builtin_string_raw(thisv, newTarget, callee, data, args, template) {
  const cooked = %ToObject(template);
  const literals = %ToObject(cooked.raw);
  const literalCount = %ToLength(literals.length);
  const last = %Ordinary("ListLength", args) - 1; // the substitutions follow the template
  let R = "";
  let nextIndex = 0;
  while (nextIndex < literalCount) {
    R = R + `${literals[nextIndex]}`;
    nextIndex = nextIndex + 1;
    if (nextIndex < literalCount && nextIndex <= last) {
      R = R + `${%Ordinary("ListGet", args, nextIndex)}`;
    }
  }
  return R;
}

// charCodeAt, codePointAt and charAt (clauses 22.1.3.2 to 22.1.3.4): `data` is what the kernel is to read.
function builtin_string_unit_at(thisv, newTarget, callee, data, args, pos) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  return %string_unit_at(S, +pos, data);
}

// String.prototype.at (clause 22.1.3.1).
function builtin_string_at(thisv, newTarget, callee, data, args, index) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const n = +index;
  const len = S.length;
  return %string_unit_at(S, n > -1 ? n : n <= -len - 1 ? -1 : n <= -1 ? len + (n - (n % 1)) : 0, 3);
}

// String.prototype.concat (clause 22.1.3.5).
function builtin_string_concat(thisv, newTarget, callee, data, args) {
  let R = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const n = %Ordinary("ListLength", args);
  let k = 0;
  while (k < n) {
    R = R + `${%Ordinary("ListGet", args, k)}`;
    k = k + 1;
  }
  return R;
}

// String.prototype.endsWith (clause 22.1.3.7).
function builtin_string_ends_with(thisv, newTarget, callee, data, args, searchString, endPosition) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const searchStr = %Routine("string_needle", searchString);
  const len = S.length;
  const pos = endPosition === undefined ? len : +endPosition;
  const start = (pos > 0 ? (pos < len ? pos - (pos % 1) : len) : 0) - searchStr.length;
  return start < 0 ? false : %string_search(S, searchStr, start, 2);
}

// String.prototype.startsWith (clause 22.1.3.24).
function builtin_string_starts_with(thisv, newTarget, callee, data, args, searchString, position) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const searchStr = %Routine("string_needle", searchString);
  return %string_search(S, searchStr, position === undefined ? 0 : +position, 2);
}

// String.prototype.includes (clause 22.1.3.8).
function builtin_string_includes(thisv, newTarget, callee, data, args, searchString, position) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const searchStr = %Routine("string_needle", searchString);
  return %string_search(S, searchStr, position === undefined ? 0 : +position, 0) >= 0;
}

// String.prototype.indexOf (clause 22.1.3.9).
function builtin_string_index_of(thisv, newTarget, callee, data, args, searchString, position) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const searchStr = `${searchString}`;
  return %string_search(S, searchStr, position === undefined ? 0 : +position, 0);
}

// String.prototype.lastIndexOf (clause 22.1.3.11): a position that is no number is the end.
function builtin_string_last_index_of(thisv, newTarget, callee, data, args, searchString, position) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const searchStr = `${searchString}`;
  const numPos = +position;
  return %string_search(S, searchStr, numPos === numPos ? numPos : S.length, 1);
}

// String.prototype.isWellFormed and toWellFormed (clauses 22.1.3.10 and 22.1.3.31).
function builtin_string_is_well_formed(thisv) {
  return %string_is_well_formed(typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv));
}

function builtin_string_to_well_formed(thisv) {
  return %string_to_well_formed(typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv));
}

// String.prototype.localeCompare (clause 22.1.3.12): the order of the root locale, whatever the arguments that clause
// reserves for ECMA-402 say.
function builtin_string_locale_compare(thisv, newTarget, callee, data, args, that) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const thatValue = `${that}`;
  return %string_collate(S, thatValue, undefined);
}

// String.prototype.match and search (clauses 22.1.3.13 and 22.1.3.21); `data` is 1 for search.
function builtin_string_match(thisv, newTarget, callee, data, args, regexp) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  if (regexp !== null && (typeof regexp === "object" || typeof regexp === "function")) {
    const method = data === 0 ? %GetMethod(regexp, %WellKnown("Symbol.match")) : %GetMethod(regexp, %WellKnown("Symbol.search"));
    if (method !== undefined) {
      return %Call(method, regexp, thisv);
    }
  }
  const S = `${thisv}`;
  const rx = %Routine("regexp_create", regexp, undefined);
  return %Call(data === 0 ? rx[%WellKnown("Symbol.match")] : rx[%WellKnown("Symbol.search")], rx, S);
}

// String.prototype.matchAll (clause 22.1.3.14).
function builtin_string_match_all(thisv, newTarget, callee, data, args, regexp) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  if (regexp !== null && (typeof regexp === "object" || typeof regexp === "function")) {
    %Routine("string_global", regexp);
    const matcher = %GetMethod(regexp, %WellKnown("Symbol.matchAll"));
    if (matcher !== undefined) {
      return %Call(matcher, regexp, thisv);
    }
  }
  const S = `${thisv}`;
  const rx = %Routine("regexp_create", regexp, "g");
  return %Call(rx[%WellKnown("Symbol.matchAll")], rx, S);
}

// String.prototype.normalize (clause 22.1.3.15).
function builtin_string_normalize(thisv, newTarget, callee, data, args, form) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const f = form === undefined ? "NFC" : `${form}`;
  const which = f === "NFC" ? 0 : f === "NFD" ? 1 : f === "NFKC" ? 2 : f === "NFKD" ? 3 : -1;
  if (which < 0) {
    %Throw("NORMALIZATION_FORM");
  }
  return %string_normalize(S, which, undefined);
}

// String.prototype.padEnd and padStart (clauses 22.1.3.16 and 22.1.3.17); `data` is 1 for padStart.
function builtin_string_pad(thisv, newTarget, callee, data, args, maxLength, fillString) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const intMaxLength = %ToLength(maxLength);
  if (intMaxLength <= S.length) {
    return S;
  }
  return %string_pad(S, intMaxLength, fillString === undefined ? " " : `${fillString}`, data === 1);
}

// String.prototype.repeat (clause 22.1.3.18).
function builtin_string_repeat(thisv, newTarget, callee, data, args, count) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const n = +count;
  if (n <= -1 || n === 1 / 0) {
    %Throw("INVALID_COUNT");
  }
  return %string_repeat(S, n > 0 ? n - (n % 1) : 0);
}

// String.prototype.replace and replaceAll (clauses 22.1.3.19 and 22.1.3.20); `data` is 1 for replaceAll. A function is
// called for each match as the search comes to it, which nothing can tell from finding every match first: the strings do
// not change.
function builtin_string_replace(thisv, newTarget, callee, data, args, searchValue, replaceValue) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  if (searchValue !== null && (typeof searchValue === "object" || typeof searchValue === "function")) {
    if (data === 1) {
      %Routine("string_global", searchValue);
    }
    const replacer = %GetMethod(searchValue, %WellKnown("Symbol.replace"));
    if (replacer !== undefined) {
      return %Call(replacer, searchValue, thisv, replaceValue);
    }
  }
  const string = `${thisv}`;
  const searchString = `${searchValue}`;
  if (typeof replaceValue !== "function") {
    return %string_substitute(string, searchString, `${replaceValue}`, data === 1);
  }
  const searchLength = searchString.length;
  let position = %string_search(string, searchString, 0, 0);
  let endOfLastMatch = 0;
  let result = "";
  while (position >= 0) {
    const replacement = `${%Call(replaceValue, undefined, searchString, position, string)}`;
    result = result + %string_substring(string, endOfLastMatch, position) + replacement;
    endOfLastMatch = position + searchLength;
    const next = searchLength > 0 ? endOfLastMatch : position + 1;
    position = data === 1 && next <= string.length ? %string_search(string, searchString, next, 0) : -1;
  }
  return result + %string_substring(string, endOfLastMatch, string.length);
}

// String.prototype.slice (clause 22.1.3.22).
function builtin_string_slice(thisv, newTarget, callee, data, args, start, end) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const len = S.length;
  const from = %Routine("string_relative", +start, len);
  const to = end === undefined ? len : %Routine("string_relative", +end, len);
  return %string_substring(S, from, to);
}

// String.prototype.split (clause 22.1.3.23).
function builtin_string_split(thisv, newTarget, callee, data, args, separator, limit) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  if (separator !== null && (typeof separator === "object" || typeof separator === "function")) {
    const splitter = %GetMethod(separator, %WellKnown("Symbol.split"));
    if (splitter !== undefined) {
      return %Call(splitter, separator, thisv, limit);
    }
  }
  const S = `${thisv}`;
  const lim = limit === undefined ? 4294967295 : limit >>> 0;
  return %string_split(S, separator === undefined ? undefined : `${separator}`, lim);
}

// String.prototype.substring (clause 22.1.3.25).
function builtin_string_substring(thisv, newTarget, callee, data, args, start, end) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const len = S.length;
  const intStart = +start;
  const intEnd = end === undefined ? len : +end;
  const finalStart = intStart > 0 ? intStart : 0;
  const finalEnd = intEnd > 0 ? intEnd : 0;
  return finalStart < finalEnd ? %string_substring(S, finalStart, finalEnd) : %string_substring(S, finalEnd, finalStart);
}

// String.prototype.substr (clause B.2.2.1).
function builtin_string_substr(thisv, newTarget, callee, data, args, start, length) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const size = S.length;
  const from = %Routine("string_relative", +start, size);
  const count = length === undefined ? size : +length;
  return %string_substring(S, from, count > 0 ? from + (count < size ? count : size) : from);
}

// toLowerCase, toUpperCase and their locale forms (clauses 22.1.3.26 to 22.1.3.30), which answer the root locale's
// mappings, whatever the arguments that clause reserves for ECMA-402 say; `data` is 1 for upper case.
function builtin_string_case(thisv, newTarget, callee, data) {
  return %string_case_map(typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv), data === 1, undefined);
}

// trim, trimStart and trimEnd (clauses 22.1.3.32 to 22.1.3.34); `data` is the sides: 1 the start, 2 the end.
function builtin_string_trim(thisv, newTarget, callee, data) {
  return %string_trim(typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv), data);
}

// The methods of clause B.2.2 that make an element; `data` is its form, by the kernel's list. The forms 0, 5, 6 and 8
// have an attribute.
function builtin_string_html(thisv, newTarget, callee, data, args, value) {
  const S = typeof thisv === "string" ? thisv : %Routine("string_receiver", thisv);
  const attribute = data === 0 || data === 5 || data === 6 || data === 8;
  return %string_html(S, data, attribute ? `${value}` : "");
}

// String.prototype[@@iterator] (clause 22.1.3.36): the iterator holds the string and the index of its next code point
// (the [[IteratedObject]] and [[ArrayLikeNextIndex]] slots).
function builtin_string_iterator(thisv) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  const s = `${thisv}`; // next is the kernel string_iterator_next
  const iterator = {};
  %InternalMethod("SetPrototypeOf", iterator, %Get("%StringIteratorPrototype%"));
  %SetSlot(iterator, 7, 13, s);
  %SetSlot(iterator, 7, 15, 0);
  return iterator;
}

// %Iterator.prototype%[@@iterator] and %AsyncIteratorPrototype%[@@asyncIterator] (clauses 27.1.4.1, 27.1.3.1).
function builtin_iterator_iterator(thisv) {
  return thisv;
}

// Array.prototype.keys, values and entries (clauses 23.1.3.19, 23.1.3.38 and 23.1.3.5) over CreateArrayIterator (clause
// 23.1.5.1): `data` is the kind. The slots are [[IteratedObject]], [[ArrayIterationKind]] (0 keys, 1 values, 2 entries) and
// [[ArrayLikeNextIndex]], which is -1 once the iterator is exhausted.
function builtin_array_values(thisv, newTarget, callee, data) {
  const O = %ToObject(thisv);
  return %Routine("array_iterator", O, %typedarray_kind(O) === undefined ? data : data + 3);
}

// CreateArrayIterator (clause 23.1.5.1): `kind` is 0 for the keys, 1 for the values, 2 for both, and 3 more for a typed array.
function _routine_array_iterator(O, kind) {
  const iterator = {};
  %InternalMethod("SetPrototypeOf", iterator, %Get("%ArrayIteratorPrototype%"));
  %SetSlot(iterator, 7, 13, O);
  %SetSlot(iterator, 7, 14, kind);
  %SetSlot(iterator, 7, 15, 0);
  return iterator;
}

// %ArrayIteratorPrototype%.next (clause 23.1.5.2.1).
function builtin_array_iterator_next(thisv) {
  if (thisv === null || typeof thisv !== "object") {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const a = %GetSlot(thisv, 7, 13);
  if (a === undefined || typeof a === "string") {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const index = %GetSlot(thisv, 7, 15);
  if (index < 0) {
    return { value: undefined, done: true };
  }
  let kind = %GetSlot(thisv, 7, 14);
  let len;
  if (kind >= 3) {
    // A typed array out of bounds is an error each time it is asked, and one that is back in bounds goes on.
    len = %typedarray_length(a);
    if (len < 0) {
      %Throw("VIEW_OUT_OF_BOUNDS");
    }
    kind = kind - 3;
  } else {
    len = %ToLength(a.length);
  }
  if (index >= len) {
    %SetSlot(thisv, 7, 15, -1);
    return { value: undefined, done: true };
  }
  %SetSlot(thisv, 7, 15, index + 1);
  if (kind === 0) {
    return { value: index, done: false };
  }
  const element = a[index];
  if (kind === 1) {
    return { value: element, done: false };
  }
  return { value: [index, element], done: false };
}

// ---- BigInt (clause 21.2) ---------------------------------------------------------------------------------------

// The BigInt function (clause 21.2.1.1): a conversion, never a constructor. ToPrimitive with the number hint, then
// NumberToBigInt for a Number and ToBigInt (clause 7.1.13) for anything else.
function builtin_bigint(thisv, newTarget, callee, data, args, value) {
  if (newTarget !== undefined) {
    %Throw("NOT_CONSTRUCTOR");
  }
  const prim = %ToPrimitive(value, 1);
  if (typeof prim === "number") {
    const n = %bigint_from_number(prim);
    if (n === undefined) {
      %Throw("BIGINT_NOT_INTEGER");
    }
    return n;
  }
  if (typeof prim === "bigint") {
    return prim;
  }
  if (typeof prim === "boolean") {
    return prim ? 1n : 0n;
  }
  if (typeof prim === "string") {
    const n = %bigint_from_string(prim, undefined);
    if (n === undefined) {
      %Throw("BIGINT_SYNTAX");
    }
    return n;
  }
  %Throw("CANNOT_CONVERT_TO_BIGINT");
}

// BigInt.prototype.toString (clause 21.2.3.3): the radix is converted (and range checked) after the receiver.
function builtin_bigint_to_string(thisv, newTarget, callee, data, args, radix) {
  const x = %bigint_value_of(thisv);
  let r = 10;
  if (radix !== undefined) {
    const n = +radix;
    r = n !== n ? 0 : n - (n % 1);
    if (!(r >= 2 && r <= 36)) {
      %Throw("INVALID_RADIX");
    }
  }
  return %bigint_to_string(x, r, undefined);
}

// BigInt.prototype.toLocaleString (clause 21.2.3.2), as Number.prototype.toLocaleString.
function builtin_bigint_to_locale_string(thisv) {
  return %bigint_format_pattern(%bigint_to_string(%bigint_value_of(thisv), 10, undefined));
}

// ToBigInt (clause 7.1.13): a Number is refused, where the BigInt function takes an integral one.
function _routine_to_bigint(value) {
  const prim = %ToPrimitive(value, 1);
  if (typeof prim === "bigint") {
    return prim;
  }
  if (typeof prim === "boolean") {
    return prim ? 1n : 0n;
  }
  if (typeof prim === "string") {
    const n = %bigint_from_string(prim, undefined);
    if (n === undefined) {
      %Throw("BIGINT_SYNTAX");
    }
    return n;
  }
  %Throw("CANNOT_CONVERT_TO_BIGINT");
}

// TypedArraySetElement (clause 10.4.5.17): the value is converted whether or not the index is valid, and the index is
// looked at after.
function _routine_typed_array_set_element(O, index, value) {
  const v = %typedarray_is_big(O) ? %Routine("to_bigint", value) : +value;
  %typedarray_set(O, index, v);
  return true;
}

// ToIndex (clause 7.1.22).
function _routine_to_index(value) {
  const n = +value;
  const integer = n !== n ? 0 : n - (n % 1);
  if (!(integer >= 0 && integer <= 9007199254740991)) {
    %Throw("INVALID_INDEX");
  }
  return integer;
}

// BigInt.asIntN and BigInt.asUintN (clauses 21.2.2.1 and 21.2.2.2).
function builtin_bigint_as_int_n(thisv, newTarget, callee, data, args, bits, bigint) {
  const width = %Routine("to_index", bits);
  return %bigint_as_int_n(width, %Routine("to_bigint", bigint));
}

function builtin_bigint_as_uint_n(thisv, newTarget, callee, data, args, bits, bigint) {
  const width = %Routine("to_index", bits);
  return %bigint_as_uint_n(width, %Routine("to_bigint", bigint));
}

// ---- Math (clause 21.3.2) -----------------------------------------------------------------------------------------
//
// Each function converts its argument with ToNumber, which can run script, and leaves the rest to a kernel over `math`.

function builtin_math_abs(thisv, newTarget, callee, data, args, x) {
  return %math_abs(+x);
}

function builtin_math_acos(thisv, newTarget, callee, data, args, x) {
  return %math_acos(+x);
}

function builtin_math_acosh(thisv, newTarget, callee, data, args, x) {
  return %math_acosh(+x);
}

function builtin_math_asin(thisv, newTarget, callee, data, args, x) {
  return %math_asin(+x);
}

function builtin_math_asinh(thisv, newTarget, callee, data, args, x) {
  return %math_asinh(+x);
}

function builtin_math_atan(thisv, newTarget, callee, data, args, x) {
  return %math_atan(+x);
}

function builtin_math_atanh(thisv, newTarget, callee, data, args, x) {
  return %math_atanh(+x);
}

function builtin_math_cbrt(thisv, newTarget, callee, data, args, x) {
  return %math_cbrt(+x);
}

function builtin_math_ceil(thisv, newTarget, callee, data, args, x) {
  return %math_ceil(+x);
}

function builtin_math_clz32(thisv, newTarget, callee, data, args, x) {
  return %math_clz32(x >>> 0);
}

function builtin_math_cos(thisv, newTarget, callee, data, args, x) {
  return %math_cos(+x);
}

function builtin_math_cosh(thisv, newTarget, callee, data, args, x) {
  return %math_cosh(+x);
}

function builtin_math_exp(thisv, newTarget, callee, data, args, x) {
  return %math_exp(+x);
}

function builtin_math_expm1(thisv, newTarget, callee, data, args, x) {
  return %math_expm1(+x);
}

function builtin_math_floor(thisv, newTarget, callee, data, args, x) {
  return %math_floor(+x);
}

function builtin_math_fround(thisv, newTarget, callee, data, args, x) {
  return %math_fround(+x);
}

function builtin_math_f16round(thisv, newTarget, callee, data, args, x) {
  return %math_f16round(+x);
}

function builtin_math_log(thisv, newTarget, callee, data, args, x) {
  return %math_log(+x);
}

function builtin_math_log1p(thisv, newTarget, callee, data, args, x) {
  return %math_log1p(+x);
}

function builtin_math_log10(thisv, newTarget, callee, data, args, x) {
  return %math_log10(+x);
}

function builtin_math_log2(thisv, newTarget, callee, data, args, x) {
  return %math_log2(+x);
}

function builtin_math_round(thisv, newTarget, callee, data, args, x) {
  return %math_round(+x);
}

function builtin_math_sign(thisv, newTarget, callee, data, args, x) {
  return %math_sign(+x);
}

function builtin_math_sin(thisv, newTarget, callee, data, args, x) {
  return %math_sin(+x);
}

function builtin_math_sinh(thisv, newTarget, callee, data, args, x) {
  return %math_sinh(+x);
}

function builtin_math_sqrt(thisv, newTarget, callee, data, args, x) {
  return %math_sqrt(+x);
}

function builtin_math_tan(thisv, newTarget, callee, data, args, x) {
  return %math_tan(+x);
}

function builtin_math_tanh(thisv, newTarget, callee, data, args, x) {
  return %math_tanh(+x);
}

function builtin_math_trunc(thisv, newTarget, callee, data, args, x) {
  return %math_trunc(+x);
}

function builtin_math_atan2(thisv, newTarget, callee, data, args, y, x) {
  const ny = +y;
  return %math_atan2(ny, +x);
}

function builtin_math_imul(thisv, newTarget, callee, data, args, x, y) {
  const a = x >>> 0;
  return %math_imul(a, y >>> 0);
}

// `**` and Math.pow have one Number::exponentiate (src/interp/convert.h).
function builtin_math_pow(thisv, newTarget, callee, data, args, base, exponent) {
  const b = +base;
  return %math_pow(b, +exponent);
}

// Every argument is converted, whatever the ones before it decided: what an argument's conversion does is seen. The
// numbers are folded as they come, which nothing can see.
function builtin_math_max(thisv, newTarget, callee, data, args) {
  let highest = -(1 / 0);
  const n = %Ordinary("ListLength", args);
  for (let i = 0; i < n; i++) {
    highest = %math_max(highest, +%Ordinary("ListGet", args, i));
  }
  return highest;
}

function builtin_math_min(thisv, newTarget, callee, data, args) {
  let lowest = 1 / 0;
  const n = %Ordinary("ListLength", args);
  for (let i = 0; i < n; i++) {
    lowest = %math_min(lowest, +%Ordinary("ListGet", args, i));
  }
  return lowest;
}

function builtin_math_hypot(thisv, newTarget, callee, data, args, x, y) {
  const n = %Ordinary("ListLength", args);
  if (n <= 2) {
    const a = n < 1 ? 0 : +x;
    return %math_hypot(a, n < 2 ? 0 : +y);
  }
  let sum = undefined;
  for (let i = 0; i < n; i++) {
    sum = %math_hypot_step(sum, +%Ordinary("ListGet", args, i));
  }
  return %math_hypot_result(sum);
}

// Math.sumPrecise (clause 21.3.2.34): the exact sum, rounded once. A value that is no Number is a TypeError and is not
// converted.
function builtin_math_sum_precise(thisv, newTarget, callee, data, args, items) {
  if (items === undefined || items === null) {
    %ToObject(items);
  }
  const record = %Routine("get_iterator", items);
  const iterator = %Ordinary("ListGet", record, 0);
  const next = %Ordinary("ListGet", record, 1);
  let sum = undefined;
  let count = 0;
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return %math_sum_result(sum);
    }
    const value = result.value;
    if (count >= 9007199254740991) {
      %Routine("iterator_close", iterator, true);
      %Throw("SUM_TOO_LONG");
    }
    if (typeof value !== "number") {
      %Routine("iterator_close", iterator, true);
      %Throw("SUM_NOT_NUMBERS");
    }
    sum = %math_sum_step(sum, value);
    count = count + 1;
  }
}

// ---- Function.prototype.bind and toString (clauses 20.2.3.2 and 20.2.3.5) ---------------------------------------

// Function.prototype.bind: BoundFunctionCreate, then the "length" and "name" the bound function is given.
function builtin_function_bind(thisv, newTarget, callee, data, args, thisArg) {
  const Target = thisv;
  if (typeof Target !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const argCount = %Ordinary("ListLength", args);
  const F = %bound_function_create(Target, thisArg, args, %InternalMethod("GetPrototypeOf", Target));
  let L = 0;
  if (%InternalMethod("GetOwnProperty", Target, "length") !== undefined) {
    const targetLen = Target.length;
    if (typeof targetLen === "number") {
      if (targetLen === 1 / 0) {
        L = targetLen;
      } else if (targetLen !== -1 / 0) {
        const t = targetLen !== targetLen ? 0 : targetLen - (targetLen % 1);
        const bound = argCount > 1 ? argCount - 1 : 0;
        L = t - bound > 0 ? t - bound : 0;
      }
    }
  }
  %DefinePropertyOrThrow(F, "length", L, 60);
  let targetName = Target.name;
  if (typeof targetName !== "string") {
    targetName = "";
  }
  %DefinePropertyOrThrow(F, "name", "bound " + targetName, 60);
  return F;
}


// ---- Function and eval (clauses 20.2.1.1 and 19.2.1) ----------------------------------------------------------

// The Function constructor, and with it GeneratorFunction, AsyncGeneratorFunction and AsyncFunction (clauses 27.3.1.1,
// 27.4.1.1 and 27.7.1.1): CreateDynamicFunction, for the kind `data` says (0 to 3 in that order). The parameters are joined with commas after
// each argument's ToString, then the body's; the kernel reads each piece alone, assembles the function, and answers
// the function that evaluates it.
function builtin_function(thisv, newTarget, callee, data, args, a0) {
  const n = %Ordinary("ListLength", args);
  let P = "";
  let body = "";
  if (n > 0) {
    for (let i = 0; i < n - 1; i++) {
      const s = `${%Ordinary("ListGet", args, i)}`;
      P = i === 0 ? s : P + "," + s;
    }
    body = `${%Ordinary("ListGet", args, n - 1)}`;
  }
  const F = %Call(%compile_source(data === 0 ? 1 : data === 1 ? 2 : data === 2 ? 4 : 3, P, body), undefined);
  if (newTarget !== undefined && newTarget !== callee) {
    const fallback = data === 0 ? %Get("%Function.prototype%") : data === 1 ? %Get("%GeneratorFunction.prototype%")
        : data === 2 ? %Get("%AsyncGeneratorFunction.prototype%") : %Get("%AsyncFunction.prototype%");
    %InternalMethod("SetPrototypeOf", F, %Routine("proto_from_ctor", newTarget, fallback));
  }
  return F;
}

// The global eval function (clause 19.2.1): indirect eval, since a call that names `eval` is the direct form the
// compiler reads first. A value that is not a string is answered as it is.
function builtin_eval(thisv, newTarget, callee, data, args, x) {
  if (typeof x !== "string") {
    return x;
  }
  return %Call(%compile_source(0, x, undefined), undefined);
}

// ---- Promise (clause 27.2) --------------------------------------------------------------------------------------
//
// A promise is an ordinary object holding its state in internal slots (5 state: 0 pending, 1 fulfilled, 2 rejected; 6
// result; 7 and 8 the fulfill and reject reaction lists; 9 handled; 24 the realm it was made in). The resolving
// functions, the jobs and the element functions of the combinators are functions the engine makes over the routines
// below (the kernel hidden_function), their values in the function's own slots 33 to 35, because the dialect has no
// closures.
//
// A promise capability is an array [promise, resolve, reject]; or, where nothing but the engine holds it and it is the
// intrinsic constructor's, the promise alone, whose resolving functions nobody could see (a promise is no array, which
// tells the two apart). A reaction is [capability, kind, handler, host-defined value]: kind 0 fulfills and 1 rejects,
// and the last is what HostMakeJobCallback answered for the handler.

function _routine_promise_create(proto) {
  const p = {};
  %InternalMethod("SetPrototypeOf", p, proto);
  %SetSlot(p, 7, 5, 0);
  %SetSlot(p, 7, 7, []);
  %SetSlot(p, 7, 8, []);
  // The creation realm, written once: what a host is told of an unhandled rejection names it.
  %SetSlot(p, 7, 24, %CurrentRealm());
  return p;
}

// CreateResolvingFunctions (27.2.1.3): [resolve, reject] for a promise, sharing the record that says one of them has
// been called.
function _routine_promise_resolving_functions(promise) {
  const box = [false];
  return [%hidden_function("builtin_promise_resolve_function", promise, box, undefined, undefined),
      %hidden_function("builtin_promise_reject_function", promise, box, undefined, undefined)];
}

// NewPromiseReactionJob (27.2.2.1) and HostEnqueuePromiseJob: a job that runs one reaction with its argument, for the
// realm of its handler, or the current one when that has none (a revoked proxy); for no realm when no handler is.
function _routine_promise_enqueue_reaction(reaction, argument) {
  const handler = reaction[2];
  let realm;
  if (handler !== undefined) {
    try {
      realm = %FunctionRealm(handler);
    } catch {
      realm = %CurrentRealm();
    }
  }
  %EnqueueJob(%hidden_function("builtin_promise_reaction_job", reaction, argument, undefined, realm), realm);
}

// FulfillPromise and RejectPromise (27.2.1.4 and 27.2.1.7): the state is settled, the host hears of a rejection with no
// handler, and the reactions of that kind run.
function _routine_promise_settle(promise, state, value) {
  let reactions;
  if (state === 1) {
    reactions = %GetSlot(promise, 7, 7);
  } else {
    reactions = %GetSlot(promise, 7, 8);
  }
  %SetSlot(promise, 7, 6, value);
  %SetSlot(promise, 7, 7, undefined);
  %SetSlot(promise, 7, 8, undefined);
  %SetSlot(promise, 7, 5, state);
  if (state === 2 && %GetSlot(promise, 7, 9) === undefined) {
    %CallHook(3, promise, 0);
  }
  const n = %InternalMethod("Get", reactions, "length", reactions);
  for (let i = 0; i < n; i++) {
    %Routine("promise_enqueue_reaction", %InternalMethod("Get", reactions, %ToPropertyKey(i), reactions), value);
  }
}

// The body of a promise resolve function (27.2.1.3.2 steps 7 to 16) once it is known to be the first call.
function _routine_promise_resolve(promise, resolution) {
  if (resolution === promise) {
    try {
      %Throw("PROMISE_SELF_RESOLUTION");
    } catch (e) {
      %Routine("promise_settle", promise, 2, e);
    }
    return;
  }
  if (resolution === null || (typeof resolution !== "object" && typeof resolution !== "function")) {
    %Routine("promise_settle", promise, 1, resolution);
    return;
  }
  let then;
  try {
    then = resolution.then;
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
    return;
  }
  if (typeof then !== "function") {
    %Routine("promise_settle", promise, 1, resolution);
    return;
  }
  // NewPromiseResolveThenableJob (27.2.2.2): the job runs in the realm of `then`.
  const callback = [then, %CallHook(0, then)];
  let realm;
  try {
    realm = %FunctionRealm(then);
  } catch {
    realm = %CurrentRealm();
  }
  %EnqueueJob(%hidden_function("builtin_promise_resolve_thenable_job", promise, resolution, callback, realm), realm);
}

// Promise resolve functions (27.2.1.3.2) and reject functions (27.2.1.3.1).
function builtin_promise_resolve_function(thisv, newTarget, callee, data, args, resolution) {
  const box = %GetSlot(callee, 7, 34);
  if (box[0]) {
    return undefined;
  }
  box[0] = true;
  %Routine("promise_resolve", %GetSlot(callee, 7, 33), resolution);
  return undefined;
}

function builtin_promise_reject_function(thisv, newTarget, callee, data, args, reason) {
  const box = %GetSlot(callee, 7, 34);
  if (box[0]) {
    return undefined;
  }
  box[0] = true;
  %Routine("promise_settle", %GetSlot(callee, 7, 33), 2, reason);
  return undefined;
}

// The job of NewPromiseResolveThenableJob (27.2.2.2).
function builtin_promise_resolve_thenable_job(thisv, newTarget, callee, data, args) {
  const callback = %GetSlot(callee, 7, 35);
  const fns = %Routine("promise_resolving_functions", %GetSlot(callee, 7, 33));
  %CallHook(1, callback[1]);
  try {
    %Call(callback[0], %GetSlot(callee, 7, 34), fns[0], fns[1]);
  } catch (e) {
    %CallHook(2, callback[1]);
    %Call(fns[1], undefined, e);
    return undefined;
  }
  %CallHook(2, callback[1]);
  return undefined;
}

// NewPromiseCapability (27.2.1.5) of any constructor, as [promise, resolve, reject].
function _routine_promise_capability(C) {
  if (C === %Get("%Promise%")) {
    const p = %Routine("promise_create", %Get("%Promise.prototype%"));
    const fns = %Routine("promise_resolving_functions", p);
    return [p, fns[0], fns[1]];
  }
  if (!%Ordinary("IsConstructor", C)) {
    %Throw("NOT_CONSTRUCTOR");
  }
  const capability = [undefined, undefined, undefined];
  const promise = %Construct(C, [%hidden_function("builtin_promise_capability_executor", capability, undefined, undefined,
      undefined)], C);
  if (typeof capability[1] !== "function" || typeof capability[2] !== "function") {
    %Throw("PROMISE_CAPABILITY_FUNCTIONS");
  }
  capability[0] = promise;
  return capability;
}

function builtin_promise_capability_executor(thisv, newTarget, callee, data, args, resolve, reject) {
  const capability = %GetSlot(callee, 7, 33);
  if (capability[1] !== undefined || capability[2] !== undefined) {
    %Throw("PROMISE_EXECUTOR_TWICE");
  }
  capability[1] = resolve;
  capability[2] = reject;
  return undefined;
}

// A capability is resolved (kind 0) or rejected (kind 1). One that is a promise alone is settled once by the one
// reaction or function that has it, so its already-resolved record is not needed; the TypeError of a promise resolved
// with itself is of the realm its resolving functions would be of, the promise's own.
function _routine_promise_capability_settle(capability, kind, value) {
  if (%IsArray(capability)) {
    %Call(capability[kind + 1], undefined, value);
  } else if (kind === 1) {
    %Routine("promise_settle", capability, 2, value);
  } else if (value === capability) {
    %Call(%hidden_function("builtin_promise_resolve_function", capability, [false], undefined, %GetSlot(capability, 7, 24)),
        undefined, value);
  } else {
    %Routine("promise_resolve", capability, value);
  }
}

// The job of NewPromiseReactionJob (27.2.2.1): the handler's result resolves the capability, its exception rejects it,
// and with no handler the argument passes through. The call is HostCallJobCallback's, between its two notifications.
function builtin_promise_reaction_job(thisv, newTarget, callee, data, args) {
  const reaction = %GetSlot(callee, 7, 33);
  const argument = %GetSlot(callee, 7, 34);
  const capability = reaction[0];
  const handler = reaction[2];
  let kind = reaction[1];
  let result = argument;
  if (handler !== undefined) {
    %CallHook(1, reaction[3]);
    try {
      result = %Call(handler, undefined, argument);
      kind = 0;
    } catch (e) {
      result = e;
      kind = 1;
    }
    %CallHook(2, reaction[3]);
  }
  if (capability !== undefined) {
    %Routine("promise_capability_settle", capability, kind, result);
  }
  return undefined;
}

// The Promise constructor (27.2.3.1).
function builtin_promise(thisv, newTarget, callee, data, args, executor) {
  if (newTarget === undefined) {
    %Throw("PROMISE_REQUIRES_NEW");
  }
  if (typeof executor !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const promise = %Routine("promise_create", %Routine("proto_from_ctor", newTarget, %Get("%Promise.prototype%")));
  const fns = %Routine("promise_resolving_functions", promise);
  try {
    %Call(executor, undefined, fns[0], fns[1]);
  } catch (e) {
    %Call(fns[1], undefined, e);
  }
  return promise;
}

// PerformPromiseThen (27.2.5.4.1). HostMakeJobCallback is asked now, when the handlers are passed.
function _routine_promise_perform_then(promise, onFulfilled, onRejected, capability) {
  const fulfill = [capability, 0, undefined, undefined];
  const reject = [capability, 1, undefined, undefined];
  if (typeof onFulfilled === "function") {
    fulfill[2] = onFulfilled;
    fulfill[3] = %CallHook(0, onFulfilled);
  }
  if (typeof onRejected === "function") {
    reject[2] = onRejected;
    reject[3] = %CallHook(0, onRejected);
  }
  const state = %GetSlot(promise, 7, 5);
  if (state === 0) {
    const fl = %GetSlot(promise, 7, 7);
    const rl = %GetSlot(promise, 7, 8);
    %CreateDataPropertyOrThrow(fl, %ToPropertyKey(%InternalMethod("Get", fl, "length", fl)), fulfill);
    %CreateDataPropertyOrThrow(rl, %ToPropertyKey(%InternalMethod("Get", rl, "length", rl)), reject);
  } else if (state === 1) {
    %Routine("promise_enqueue_reaction", fulfill, %GetSlot(promise, 7, 6));
  } else {
    if (%GetSlot(promise, 7, 9) === undefined) {
      %CallHook(3, promise, 1);
    }
    %Routine("promise_enqueue_reaction", reject, %GetSlot(promise, 7, 6));
  }
  %SetSlot(promise, 7, 9, true);
}

// SpeciesConstructor (7.3.22).
function _routine_species_constructor(O, fallback) {
  const C = O.constructor;
  if (C === undefined) {
    return fallback;
  }
  if (C === null || (typeof C !== "object" && typeof C !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = C[%WellKnown("Symbol.species")];
  if (S === undefined || S === null) {
    return fallback;
  }
  if (!%Ordinary("IsConstructor", S)) {
    %Throw("NOT_CONSTRUCTOR");
  }
  return S;
}

// Promise.prototype.then (27.2.5.4).
function builtin_promise_then(thisv, newTarget, callee, data, args, onFulfilled, onRejected) {
  if (thisv === null || typeof thisv !== "object" || %GetSlot(thisv, 7, 5) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const intrinsic = %Get("%Promise%");
  const C = %Routine("species_constructor", thisv, intrinsic);
  if (C === intrinsic) {
    const derived = %Routine("promise_create", %Get("%Promise.prototype%"));
    %Routine("promise_perform_then", thisv, onFulfilled, onRejected, derived);
    return derived;
  }
  const capability = %Routine("promise_capability", C);
  %Routine("promise_perform_then", thisv, onFulfilled, onRejected, capability);
  return capability[0];
}

// Promise.prototype.catch (27.2.5.1): Invoke(this, "then", undefined, onRejected).
function builtin_promise_catch(thisv, newTarget, callee, data, args, onRejected) {
  return %Call(thisv.then, thisv, undefined, onRejected);
}

// Promise.prototype.finally (27.2.5.3).
function builtin_promise_finally(thisv, newTarget, callee, data, args, onFinally) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const C = %Routine("species_constructor", thisv, %Get("%Promise%"));
  let thenFinally = onFinally;
  let catchFinally = onFinally;
  if (typeof onFinally === "function") {
    thenFinally = %hidden_function("builtin_promise_then_finally", onFinally, C, undefined, undefined);
    catchFinally = %hidden_function("builtin_promise_catch_finally", onFinally, C, undefined, undefined);
  }
  return %Call(thisv.then, thisv, thenFinally, catchFinally);
}

// The functions finally passes to `then` (27.2.5.3.1 and 27.2.5.3.2): onFinally is called with nothing, what it answers
// is waited for, and the settlement goes on as it was.
function builtin_promise_then_finally(thisv, newTarget, callee, data, args, value) {
  const result = %Call(%GetSlot(callee, 7, 33), undefined);
  const p = %Routine("promise_resolve_with", %GetSlot(callee, 7, 34), result);
  return %Call(p.then, p, %hidden_function("builtin_promise_value_thunk", value, undefined, undefined, undefined));
}

function builtin_promise_catch_finally(thisv, newTarget, callee, data, args, reason) {
  const result = %Call(%GetSlot(callee, 7, 33), undefined);
  const p = %Routine("promise_resolve_with", %GetSlot(callee, 7, 34), result);
  return %Call(p.then, p, %hidden_function("builtin_promise_thrower", reason, undefined, undefined, undefined));
}

function builtin_promise_value_thunk(thisv, newTarget, callee, data, args) {
  return %GetSlot(callee, 7, 33);
}

function builtin_promise_thrower(thisv, newTarget, callee, data, args) {
  throw %GetSlot(callee, 7, 33);
}

// PromiseResolve (27.2.4.7.1) of any constructor.
function _routine_promise_resolve_with(C, x) {
  if (x !== null && typeof x === "object" && %GetSlot(x, 7, 5) !== undefined && x.constructor === C) {
    return x;
  }
  if (C === %Get("%Promise%")) {
    const p = %Routine("promise_create", %Get("%Promise.prototype%"));
    %Routine("promise_resolve", p, x);
    return p;
  }
  const capability = %Routine("promise_capability", C);
  %Call(capability[1], undefined, x);
  return capability[0];
}

// Promise.resolve (27.2.4.7), Promise.reject (27.2.4.6), Promise.try (27.2.4.8) and Promise.withResolvers (27.2.4.9).
function builtin_promise_static_resolve(thisv, newTarget, callee, data, args, x) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  return %Routine("promise_resolve_with", thisv, x);
}

function builtin_promise_static_reject(thisv, newTarget, callee, data, args, r) {
  if (thisv === %Get("%Promise%")) {
    const p = %Routine("promise_create", %Get("%Promise.prototype%"));
    %Routine("promise_settle", p, 2, r);
    return p;
  }
  const capability = %Routine("promise_capability", thisv);
  %Call(capability[2], undefined, r);
  return capability[0];
}

function builtin_promise_static_try(thisv, newTarget, callee, data, args, callback) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const capability = %Routine("promise_capability", thisv);
  const list = [];
  const n = %Ordinary("ListLength", args);
  for (let i = 1; i < n; i++) {
    %CreateDataPropertyOrThrow(list, i - 1, %Ordinary("ListGet", args, i));
  }
  let kind = 0;
  let value;
  try {
    value = %CallList(callback, undefined, list);
  } catch (e) {
    kind = 1;
    value = e;
  }
  %Call(capability[kind + 1], undefined, value);
  return capability[0];
}

function builtin_promise_with_resolvers(thisv, newTarget, callee, data, args) {
  const capability = %Routine("promise_capability", thisv);
  return {promise: capability[0], resolve: capability[1], reject: capability[2]};
}

function builtin_promise_get_species(thisv, newTarget, callee, data, args) {
  return thisv;
}

// Promise.all, allSettled, any and race (27.2.4.1 to 27.2.4.3 and 27.2.4.5): `data` is 0, 1, 2 and 3 in that order. The
// element functions share [the values, the capability, the count of elements left], the count starting at one so that a
// `then` that calls back at once settles nothing before the iterator is done. An error rejects the capability, once the
// iterator is closed unless it is the iterator that failed or had finished.
function builtin_promise_combinator(thisv, newTarget, callee, data, args, iterable) {
  const capability = %Routine("promise_capability", thisv);
  let iterator;
  let done = true;
  try {
    const promiseResolve = thisv.resolve;
    if (typeof promiseResolve !== "function") {
      %Throw("NOT_CALLABLE");
    }
    const record = %Routine("get_iterator", iterable);
    iterator = %Ordinary("ListGet", record, 0);
    const next = %Ordinary("ListGet", record, 1);
    const values = [];
    const shared = [values, capability, 1];
    for (let index = 0; ; index++) {
      done = true;
      const step = %Call(next, iterator);
      if ((typeof step !== "object" || step === null) && typeof step !== "function") {
        %Throw("ITERATOR_RESULT_NOT_OBJECT");
      }
      if (step.done) {
        break;
      }
      const item = step.value;
      done = false;
      let onFulfilled = capability[1];
      let onRejected = capability[2];
      if (data !== 3) {
        %CreateDataPropertyOrThrow(values, index, undefined);
      }
      const p = %Call(promiseResolve, thisv, item);
      if (data === 0) {
        onFulfilled = %hidden_function("builtin_promise_all_element", shared, index, undefined, undefined);
      } else if (data === 1) {
        const called = [false];
        onFulfilled = %hidden_function("builtin_promise_all_settled_fulfilled", shared, index, called, undefined);
        onRejected = %hidden_function("builtin_promise_all_settled_rejected", shared, index, called, undefined);
      } else if (data === 2) {
        onRejected = %hidden_function("builtin_promise_any_element", shared, index, undefined, undefined);
      }
      shared[2] = shared[2] + 1;
      %Call(p.then, p, onFulfilled, onRejected);
    }
    if (data !== 3) {
      %Routine("promise_combinator_step", shared, data);
    }
  } catch (e) {
    if (!done) {
      %Routine("iterator_close", iterator, 1);
    }
    %Call(capability[2], undefined, e);
  }
  return capability[0];
}

// One element is settled, or the iterator is done: the last of them settles the capability, with the array of the values
// or, for any, with an AggregateError of the reasons.
function _routine_promise_combinator_step(shared, data) {
  shared[2] = shared[2] - 1;
  if (shared[2] !== 0) {
    return undefined;
  }
  const capability = shared[1];
  if (data !== 2) {
    return %Call(capability[1], undefined, shared[0]);
  }
  const O = %error_create(%Get("%AggregateError.prototype%"), 7);
  const trace = %error_capture(undefined);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", undefined, 61);
  }
  %DefinePropertyOrThrow(O, "message", "All promises were rejected", 61);
  %DefinePropertyOrThrow(O, "errors", shared[0], 61);
  if (trace !== undefined) {
    %DefinePropertyOrThrow(O, "stack", %error_stack(O, trace), 61);
  }
  return %Call(capability[2], undefined, O);
}

// Promise.all resolve element functions (27.2.4.1.3) and Promise.any reject element functions (27.2.4.3.2): slot 35 is
// [[AlreadyCalled]].
function builtin_promise_all_element(thisv, newTarget, callee, data, args, x) {
  if (%GetSlot(callee, 7, 35) !== undefined) {
    return undefined;
  }
  %SetSlot(callee, 7, 35, true);
  const shared = %GetSlot(callee, 7, 33);
  shared[0][%GetSlot(callee, 7, 34)] = x;
  return %Routine("promise_combinator_step", shared, 0);
}

function builtin_promise_any_element(thisv, newTarget, callee, data, args, x) {
  if (%GetSlot(callee, 7, 35) !== undefined) {
    return undefined;
  }
  %SetSlot(callee, 7, 35, true);
  const shared = %GetSlot(callee, 7, 33);
  shared[0][%GetSlot(callee, 7, 34)] = x;
  return %Routine("promise_combinator_step", shared, 2);
}

// Promise.allSettled element functions (27.2.4.2.2 and 27.2.4.2.3), a pair of which shares [[AlreadyCalled]].
function builtin_promise_all_settled_fulfilled(thisv, newTarget, callee, data, args, x) {
  const called = %GetSlot(callee, 7, 35);
  if (called[0]) {
    return undefined;
  }
  called[0] = true;
  const shared = %GetSlot(callee, 7, 33);
  shared[0][%GetSlot(callee, 7, 34)] = {status: "fulfilled", value: x};
  return %Routine("promise_combinator_step", shared, 1);
}

function builtin_promise_all_settled_rejected(thisv, newTarget, callee, data, args, x) {
  const called = %GetSlot(callee, 7, 35);
  if (called[0]) {
    return undefined;
  }
  called[0] = true;
  const shared = %GetSlot(callee, 7, 33);
  shared[0][%GetSlot(callee, 7, 34)] = {status: "rejected", reason: x};
  return %Routine("promise_combinator_step", shared, 1);
}

// ---- Array.fromAsync (clause 23.1.2.2) ----------------------------------------------------------------------------

function builtin_array_from_async(thisv, newTarget, callee, data, args, items, mapper, thisArg) {
  return %Routine("array_from_async", thisv, items, mapper, thisArg);
}

// AsyncIteratorClose (7.4.13) with a throw completion in hand is the `return` of the iterator called and waited for,
// whatever comes of it.
async function _routine_array_from_async(C, items, mapper, thisArg) {
  const mapping = mapper !== undefined;
  if (mapping && typeof mapper !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let iterator;
  let next;
  const usingAsync = %GetMethod(items, %WellKnown("Symbol.asyncIterator"));
  const using = usingAsync !== undefined ? usingAsync : %GetMethod(items, %WellKnown("Symbol.iterator"));
  if (using !== undefined) {
    iterator = %Call(using, items);
    if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
      %Throw("NOT_AN_OBJECT");
    }
    next = %InternalMethod("Get", iterator, "next", iterator);
    if (usingAsync === undefined) {
      const record = %Routine("async_from_sync_iterator", iterator, next);
      iterator = %Ordinary("ListGet", record, 0);
      next = %Ordinary("ListGet", record, 1);
    }
    let A;
    if (%Ordinary("IsConstructor", C)) {
      A = %Construct(C, [], C);
    } else {
      A = [];
    }
    for (let k = 0; ; k++) {
      const step = await %Call(next, iterator);
      if ((typeof step !== "object" || step === null) && typeof step !== "function") {
        %Throw("ITERATOR_RESULT_NOT_OBJECT");
      }
      if (step.done) {
        A.length = k;
        return A;
      }
      let value = step.value;
      try {
        if (mapping) {
          value = await %Call(mapper, thisArg, value, k);
        }
        %CreateDataPropertyOrThrow(A, %ToPropertyKey(k), value);
        if (k >= 9007199254740990) {
          %Throw("LENGTH_OVERFLOW"); // the check the edition makes at the top of the next step
        }
      } catch (e) {
        try {
          const closer = %GetMethod(iterator, "return");
          if (closer !== undefined) {
            await %Call(closer, iterator);
          }
        } catch {
        }
        throw e;
      }
    }
  }
  const arrayLike = %ToObject(items);
  const length = %ToLength(arrayLike.length);
  let A;
  if (%Ordinary("IsConstructor", C)) {
    A = %Construct(C, [length], C);
  } else {
    if (length > 4294967295) {
      %Throw("INVALID_ARRAY_LENGTH");
    }
    A = [];
    A.length = length;
  }
  for (let k = 0; k < length; k++) {
    let value = await arrayLike[k];
    if (mapping) {
      value = await %Call(mapper, thisArg, value, k);
    }
    %CreateDataPropertyOrThrow(A, %ToPropertyKey(k), value);
  }
  A.length = length;
  return A;
}

// InitializeInstanceElements (clause 7.3.34): the private methods and accessors of the class are added to the object,
// then each field is defined in order, its initializer called with the object as `this` (a field with a property key is
// also given the key, which an anonymous function in the initializer is named after). `elements` is the class
// constructor's list, rows of four: [kind, a, b, c] (see the instruction SetInstanceElements).
function _routine_initialize_instance_elements(O, elements) {
  const n = elements.length;
  for (let i = 0; i < n; i += 4) {
    const kind = elements[i];
    if (kind === 0) {
      %AddPrivateMethod(O, elements[i + 1], elements[i + 2]);
    } else if (kind === 1) {
      %AddPrivateAccessor(O, elements[i + 1], elements[i + 2], elements[i + 3]);
    }
  }
  for (let i = 0; i < n; i += 4) {
    const kind = elements[i];
    if (kind >= 2) {
      const init = elements[i + 2];
      let value = undefined;
      if (init !== undefined) {
        value = %Call(init, O, kind === 2 ? elements[i + 1] : undefined);
      }
      if (kind === 2) {
        %CreateDataPropertyOrThrow(O, elements[i + 1], value);
      } else {
        %AddPrivateField(O, elements[i + 1], value);
      }
    }
  }
  return undefined;
}

// ---- Generators (clause 27.5) -------------------------------------------------------------------------------------
//
// A generator object names its suspended frame (interp/coroutine.h); the kernel coroutine_state answers its state: 0
// not started, 1 suspended at a yield, 2 running, 3 completed, 4 suspended at an await, -1 for no generator of the
// brand asked for. %ResumeGenerator(object, kind, value) resumes the frame with a next (0), return (1) or throw (2)
// and answers what it yields or returns, or throws what leaves it.

function builtin_generator_next(thisv, newTarget, callee, data, args, value) {
  const state = %coroutine_state(thisv, 1);
  if (state === -1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state === 2) {
    %Throw("GENERATOR_RUNNING");
  }
  if (state === 3) {
    return {value: undefined, done: true};
  }
  const result = %ResumeGenerator(thisv, 0, value);
  return result;
}

function builtin_generator_return(thisv, newTarget, callee, data, args, value) {
  const state = %coroutine_state(thisv, 1);
  if (state === -1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state === 2) {
    %Throw("GENERATOR_RUNNING");
  }
  if (state === 1) {
    const result = %ResumeGenerator(thisv, 1, value);
    return result;
  }
  %coroutine_close(thisv);
  return {value: value, done: true};
}

function builtin_generator_throw(thisv, newTarget, callee, data, args, exception) {
  const state = %coroutine_state(thisv, 1);
  if (state === -1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state === 2) {
    %Throw("GENERATOR_RUNNING");
  }
  if (state === 1) {
    const result = %ResumeGenerator(thisv, 2, exception);
    return result;
  }
  %coroutine_close(thisv);
  throw exception;
}

// ---- Await and async functions (clause 27.7) ----------------------------------------------------------------------

// What Await needs of script: the value becomes a promise, whose settling resumes the frame. An async generator's
// frame is resumed by its driver; an async function's by the resumption alone, and the function's promise is what the
// frame leaves behind.
function _routine_async_await(co, value) {
  const awaited = %Routine("promise_resolve_with", %Get("%Promise%"), value);
  if (%GetSlot(co, 7, 22) !== undefined) {
    %Routine("promise_perform_then", awaited, %hidden_function("builtin_async_generator_await_fulfilled", co, undefined, undefined, undefined),
        %hidden_function("builtin_async_generator_await_rejected", co, undefined, undefined, undefined), undefined);
    return undefined;
  }
  let promise = %GetSlot(co, 7, 20);
  if (promise === undefined) {
    promise = %Routine("promise_create", %Get("%Promise.prototype%"));
    %SetSlot(co, 7, 20, promise);
  }
  %Routine("promise_perform_then", awaited, %hidden_function("builtin_await_fulfilled", co, undefined, undefined, undefined),
      %hidden_function("builtin_await_rejected", co, undefined, undefined, undefined), undefined);
  return promise;
}

// A run that a limit ends between the registration of the reactions and the saving of the frame leaves jobs whose
// computation is lost. They resume only a frame that is suspended at an await, so such a job does nothing.
function builtin_await_fulfilled(thisv, newTarget, callee, data, args, value) {
  const co = %GetSlot(callee, 7, 33);
  if (%coroutine_state(co, 0) === 4) {
    %ResumeGenerator(co, 0, value);
  }
  return undefined;
}

function builtin_await_rejected(thisv, newTarget, callee, data, args, reason) {
  const co = %GetSlot(callee, 7, 33);
  if (%coroutine_state(co, 0) === 4) {
    %ResumeGenerator(co, 2, reason);
  }
  return undefined;
}

// The end of an async function: its promise is resolved (kind 0) or rejected (kind 1). `co` is undefined for a
// function that never awaited, whose promise is made here.
function _routine_async_settle(co, value, kind) {
  let promise;
  if (co !== undefined) {
    promise = %GetSlot(co, 7, 20);
  }
  if (promise === undefined) {
    promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  }
  if (kind === 0) {
    %Routine("promise_resolve", promise, value);
  } else {
    %Routine("promise_settle", promise, 2, value);
  }
  return promise;
}

// ---- Async generators (clause 27.6) -------------------------------------------------------------------------------
//
// Slot 21 is the queue of requests, each [kind, value, promise]; slot 22 is 1 while the generator is executing,
// awaiting or draining its queue, and 0 while it waits for a request.

// AsyncGeneratorCompleteStep (clause 27.6.3.5): the oldest request is answered and leaves the queue.
function _routine_async_generator_complete_step(gen, thrown, value, done) {
  const queue = %GetSlot(gen, 7, 21);
  const request = queue[0];
  const length = %InternalMethod("Get", queue, "length", queue);
  const rest = [];
  for (let i = 1; i < length; i++) {
    %CreateDataPropertyOrThrow(rest, i - 1, %InternalMethod("Get", queue, %ToPropertyKey(i), queue));
  }
  %SetSlot(gen, 7, 21, rest);
  if (thrown) {
    %Routine("promise_settle", request[2], 2, value);
  } else {
    %Routine("promise_resolve", request[2], {value: value, done: done});
  }
}

// Resumes the frame with a request's completion and answers requests as it yields, until it awaits, completes or has
// nothing left to do.
function _routine_async_generator_step(gen, kind, value) {
  for (;;) {
    %SetSlot(gen, 7, 22, 1);
    let result;
    try {
      // The kind of a resumption is part of the instruction, so there is one for each.
      if (kind === 0) {
        result = %ResumeGenerator(gen, 0, value);
      } else if (kind === 1) {
        result = %ResumeGenerator(gen, 1, value);
      } else {
        result = %ResumeGenerator(gen, 2, value);
      }
    } catch (e) {
      %Routine("async_generator_complete_step", gen, true, e, true);
      if (%coroutine_state(gen, 2) === 3) {
        %Routine("async_generator_drain", gen);
      } else {
        %SetSlot(gen, 7, 22, 0);
      }
      return undefined;
    }
    const state = %coroutine_state(gen, 2);
    if (state === 4) {
      return undefined;
    }
    if (state === 3) {
      %Routine("async_generator_complete_step", gen, false, result, true);
      %Routine("async_generator_drain", gen);
      return undefined;
    }
    %Routine("async_generator_complete_step", gen, false, result, false);
    const queue = %GetSlot(gen, 7, 21);
    if (%InternalMethod("Get", queue, "length", queue) === 0) {
      %SetSlot(gen, 7, 22, 0);
      return undefined;
    }
    const head = queue[0];
    kind = head[0];
    value = head[1];
  }
}

// AsyncGeneratorDrainQueue (clause 27.6.3.10): a completed generator answers what is queued.
function _routine_async_generator_drain(gen) {
  for (;;) {
    const queue = %GetSlot(gen, 7, 21);
    if (%InternalMethod("Get", queue, "length", queue) === 0) {
      %SetSlot(gen, 7, 22, 0);
      return undefined;
    }
    const head = queue[0];
    if (head[0] === 1) {
      %Routine("async_generator_await_return", gen);
      return undefined;
    }
    if (head[0] === 2) {
      %Routine("async_generator_complete_step", gen, true, head[1], true);
    } else {
      %Routine("async_generator_complete_step", gen, false, undefined, true);
    }
  }
}

// AsyncGeneratorAwaitReturn (clause 27.6.3.9): the oldest request is a return to a completed generator.
function _routine_async_generator_await_return(gen) {
  const queue = %GetSlot(gen, 7, 21);
  const head = queue[0];
  let awaited;
  try {
    awaited = %Routine("promise_resolve_with", %Get("%Promise%"), head[1]);
  } catch (e) {
    %Routine("async_generator_complete_step", gen, true, e, true);
    %Routine("async_generator_drain", gen);
    return undefined;
  }
  %Routine("promise_perform_then", awaited, %hidden_function("builtin_async_generator_return_fulfilled", gen, undefined, undefined, undefined),
      %hidden_function("builtin_async_generator_return_rejected", gen, undefined, undefined, undefined), undefined);
  return undefined;
}

function builtin_async_generator_await_fulfilled(thisv, newTarget, callee, data, args, value) {
  const gen = %GetSlot(callee, 7, 33);
  if (%coroutine_state(gen, 0) === 4) { // as builtin_await_fulfilled
    %Routine("async_generator_step", gen, 0, value);
  }
  return undefined;
}

function builtin_async_generator_await_rejected(thisv, newTarget, callee, data, args, reason) {
  const gen = %GetSlot(callee, 7, 33);
  if (%coroutine_state(gen, 0) === 4) {
    %Routine("async_generator_step", gen, 2, reason);
  }
  return undefined;
}

function builtin_async_generator_return_fulfilled(thisv, newTarget, callee, data, args, value) {
  const gen = %GetSlot(callee, 7, 33);
  %Routine("async_generator_complete_step", gen, false, value, true);
  %Routine("async_generator_drain", gen);
  return undefined;
}

function builtin_async_generator_return_rejected(thisv, newTarget, callee, data, args, reason) {
  const gen = %GetSlot(callee, 7, 33);
  %Routine("async_generator_complete_step", gen, true, reason, true);
  %Routine("async_generator_drain", gen);
  return undefined;
}

// AsyncGeneratorEnqueue (clause 27.6.3.4). A receiver that is no async generator is a rejected promise.
function _routine_async_generator_enqueue(gen, kind, value, promise) {
  let queue = %GetSlot(gen, 7, 21);
  if (queue === undefined) {
    queue = [];
    %SetSlot(gen, 7, 21, queue);
    %SetSlot(gen, 7, 22, 0);
  }
  %CreateDataPropertyOrThrow(queue, %ToPropertyKey(%InternalMethod("Get", queue, "length", queue)), [kind, value, promise]);
}

function _routine_async_generator_brand_failure(promise) {
  try {
    %Throw("INCOMPATIBLE_RECEIVER");
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
  }
}

function builtin_async_generator_next(thisv, newTarget, callee, data, args, value) {
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  const state = %coroutine_state(thisv, 2);
  if (state === -1) {
    %Routine("async_generator_brand_failure", promise);
    return promise;
  }
  const busy = %GetSlot(thisv, 7, 22) === 1;
  if (!busy && state === 3) {
    %Routine("promise_resolve", promise, {value: undefined, done: true});
    return promise;
  }
  %Routine("async_generator_enqueue", thisv, 0, value, promise);
  if (!busy) {
    %Routine("async_generator_step", thisv, 0, value);
  }
  return promise;
}

function builtin_async_generator_return(thisv, newTarget, callee, data, args, value) {
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  const state = %coroutine_state(thisv, 2);
  if (state === -1) {
    %Routine("async_generator_brand_failure", promise);
    return promise;
  }
  const busy = %GetSlot(thisv, 7, 22) === 1;
  %Routine("async_generator_enqueue", thisv, 1, value, promise);
  if (!busy) {
    if (state === 1) {
      %Routine("async_generator_step", thisv, 1, value);
    } else {
      %coroutine_close(thisv);
      %SetSlot(thisv, 7, 22, 1);
      %Routine("async_generator_await_return", thisv);
    }
  }
  return promise;
}

function builtin_async_generator_throw(thisv, newTarget, callee, data, args, exception) {
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  const state = %coroutine_state(thisv, 2);
  if (state === -1) {
    %Routine("async_generator_brand_failure", promise);
    return promise;
  }
  const busy = %GetSlot(thisv, 7, 22) === 1;
  if (!busy && state !== 1) {
    %coroutine_close(thisv);
    %Routine("promise_settle", promise, 2, exception);
    return promise;
  }
  %Routine("async_generator_enqueue", thisv, 2, exception, promise);
  if (!busy) {
    %Routine("async_generator_step", thisv, 2, exception);
  }
  return promise;
}

function builtin_async_iterator_self(thisv) {
  return thisv;
}

// ---- Async-from-sync iterators (clause 27.1.5) --------------------------------------------------------------------
//
// Slot 23 holds [the sync iterator, its next method]. Only the delegation and for-await loops the compiler writes hold
// one.

// CreateAsyncFromSyncIterator (clause 27.1.5.1): the iterator and its next method, as a list of two.
function _routine_async_from_sync_iterator(sync, next) {
  const adapter = {};
  %InternalMethod("SetPrototypeOf", adapter, %Get("%AsyncFromSyncIteratorPrototype%"));
  %SetSlot(adapter, 7, 23, [sync, next]);
  return %Ordinary("ListPair", adapter, %InternalMethod("Get", adapter, "next", adapter));
}

// GetIterator(obj, async) (clause 7.4.4).
function _routine_get_async_iterator(iterable) {
  const method = %GetMethod(iterable, %WellKnown("Symbol.asyncIterator"));
  if (method === undefined) {
    const syncMethod = %GetMethod(iterable, %WellKnown("Symbol.iterator"));
    if (syncMethod === undefined) {
      %Throw("NOT_ITERABLE");
    }
    const sync = %Call(syncMethod, iterable);
    if ((typeof sync !== "object" || sync === null) && typeof sync !== "function") {
      %Throw("NOT_AN_OBJECT");
    }
    return %Routine("async_from_sync_iterator", sync, %InternalMethod("Get", sync, "next", sync));
  }
  const iterator = %Call(method, iterable);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %Ordinary("ListPair", iterator, %InternalMethod("Get", iterator, "next", iterator));
}

// IteratorComplete (clause 7.4.6) of a result that must be an object; `checkOnly` reads nothing of it.
function _routine_iterator_done(result, checkOnly) {
  if ((typeof result !== "object" || result === null) && typeof result !== "function") {
    %Throw("ITERATOR_RESULT_NOT_OBJECT");
  }
  if (checkOnly === 1) {
    return false;
  }
  return result.done ? true : false;
}

// AsyncFromSyncIteratorContinuation (clause 27.1.5.4): `promise` follows the sync result's value, awaited.
function _routine_async_from_sync_continuation(result, promise, iterator, closeOnRejection) {
  let done;
  let value;
  let wrapper;
  try {
    %Routine("iterator_done", result, 1);
    done = result.done ? true : false;
    value = result.value;
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
    return promise;
  }
  try {
    wrapper = %Routine("promise_resolve_with", %Get("%Promise%"), value);
  } catch (e) {
    if (!done && closeOnRejection) {
      %Routine("iterator_close", iterator, 1);
    }
    %Routine("promise_settle", promise, 2, e);
    return promise;
  }
  let onRejected;
  if (!done && closeOnRejection) {
    onRejected = %hidden_function("builtin_async_from_sync_close", iterator, undefined, undefined, undefined);
  }
  %Routine("promise_perform_then", wrapper, %hidden_function("builtin_async_from_sync_unwrap", done, undefined, undefined, undefined),
      onRejected, promise);
  return promise;
}

function builtin_async_from_sync_unwrap(thisv, newTarget, callee, data, args, value) {
  return {value: value, done: %GetSlot(callee, 7, 33)};
}

function builtin_async_from_sync_close(thisv, newTarget, callee, data, args, error) {
  %Routine("iterator_close", %GetSlot(callee, 7, 33), 1);
  throw error;
}

function builtin_async_from_sync_next(thisv, newTarget, callee, data, args, value) {
  const record = %GetSlot(thisv, 7, 23);
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  let result;
  try {
    if (%Ordinary("ListLength", args) === 0) {
      result = %Call(record[1], record[0]);
    } else {
      result = %Call(record[1], record[0], value);
    }
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
    return promise;
  }
  return %Routine("async_from_sync_continuation", result, promise, record[0], true);
}

function builtin_async_from_sync_return(thisv, newTarget, callee, data, args, value) {
  const record = %GetSlot(thisv, 7, 23);
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  let result;
  try {
    const method = %GetMethod(record[0], "return");
    if (method === undefined) {
      %Routine("promise_resolve", promise, {value: value, done: true});
      return promise;
    }
    if (%Ordinary("ListLength", args) === 0) {
      result = %Call(method, record[0]);
    } else {
      result = %Call(method, record[0], value);
    }
    %Routine("iterator_done", result, 1);
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
    return promise;
  }
  return %Routine("async_from_sync_continuation", result, promise, record[0], false);
}

function builtin_async_from_sync_throw(thisv, newTarget, callee, data, args, exception) {
  const record = %GetSlot(thisv, 7, 23);
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  let result;
  try {
    const method = %GetMethod(record[0], "throw");
    if (method === undefined) {
      %Routine("iterator_close", record[0], 0);
      %Throw("ITERATOR_NO_THROW");
    }
    if (%Ordinary("ListLength", args) === 0) {
      result = %Call(method, record[0]);
    } else {
      result = %Call(method, record[0], exception);
    }
    %Routine("iterator_done", result, 1);
  } catch (e) {
    %Routine("promise_settle", promise, 2, e);
    return promise;
  }
  return %Routine("async_from_sync_continuation", result, promise, record[0], true);
}

// isFinite (clause 19.2.2) and isNaN (clause 19.2.3).
function builtin_is_finite(thisv, newTarget, callee, data, args, number) {
  const n = +number;
  return n - n === 0;
}

function builtin_is_nan(thisv, newTarget, callee, data, args, number) {
  const n = +number;
  return n !== n;
}

// decodeURI, decodeURIComponent, encodeURI and encodeURIComponent (clause 19.2.6): `data` is 1 for the two that take
// a whole URI.
function builtin_decode_uri(thisv, newTarget, callee, data, args, encoded) {
  return %uri_decode(`${encoded}`, data);
}

function builtin_encode_uri(thisv, newTarget, callee, data, args, uri) {
  return %uri_encode(`${uri}`, data);
}

// escape and unescape (clause B.2.1).
function builtin_escape(thisv, newTarget, callee, data, args, string) {
  return %global_escape(`${string}`);
}

function builtin_unescape(thisv, newTarget, callee, data, args, string) {
  return %global_unescape(`${string}`);
}

/* ---- Object (clause 20.1) ------------------------------------------------------------------------------- */

// Object.assign (clause 20.1.2.1).
function builtin_object_assign(thisv, newTarget, callee, data, args, target) {
  const to = %ToObject(target);
  const n = %Ordinary("ListLength", args);
  for (let i = 1; i < n; i++) {
    const source = %Ordinary("ListGet", args, i);
    if (source !== undefined && source !== null) {
      const from = %ToObject(source);
      const keys = %OwnKeys(from);
      const count = %Ordinary("ListLength", keys);
      for (let j = 0; j < count; j++) {
        const k = %Ordinary("ListGet", keys, j);
        const desc = %InternalMethod("GetOwnProperty", from, k);
        if (desc !== undefined && desc.enumerable) {
          %Routine("set_or_throw", to, k, %InternalMethod("Get", from, k, from));
        }
      }
    }
  }
  return to;
}

// ObjectDefineProperties (clause 20.1.2.3.1): every descriptor is read before the first property is defined.
function _routine_define_properties(O, Properties) {
  const props = %ToObject(Properties);
  const keys = %OwnKeys(props);
  const n = %Ordinary("ListLength", keys);
  const names = [];
  const descriptors = [];
  let count = 0;
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    const own = %InternalMethod("GetOwnProperty", props, k);
    if (own !== undefined && own.enumerable) {
      const descriptor = %Routine("to_property_descriptor", %InternalMethod("Get", props, k, props));
      %CreateDataPropertyOrThrow(names, count, k);
      %CreateDataPropertyOrThrow(descriptors, count, descriptor);
      count = count + 1;
    }
  }
  for (let i = 0; i < count; i++) {
    %Routine("define_property_or_throw", O, names[i], descriptors[i]);
  }
  return O;
}

// Object.create (clause 20.1.2.2).
function builtin_object_create(thisv, newTarget, callee, data, args, O, Properties) {
  if (O !== null && typeof O !== "object" && typeof O !== "function") {
    %Throw("PROTOTYPE_NOT_OBJECT_OR_NULL");
  }
  const obj = {};
  %InternalMethod("SetPrototypeOf", obj, O);
  if (Properties !== undefined) {
    return %Routine("define_properties", obj, Properties);
  }
  return obj;
}

// Object.defineProperties (clause 20.1.2.3).
function builtin_object_define_properties(thisv, newTarget, callee, data, args, O, Properties) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  return %Routine("define_properties", O, Properties);
}

// Object.getOwnPropertyDescriptors (clause 20.1.2.9).
function builtin_object_get_own_property_descriptors(thisv, newTarget, callee, data, args, O) {
  const obj = %ToObject(O);
  const keys = %OwnKeys(obj);
  const n = %Ordinary("ListLength", keys);
  const result = {};
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    const desc = %Routine("from_property_descriptor", %InternalMethod("GetOwnProperty", obj, k));
    if (desc !== undefined) {
      %CreateDataPropertyOrThrow(result, k, desc);
    }
  }
  return result;
}

// GetOwnPropertyKeys (clause 20.1.2.11.1): `data` is 1 for the symbol keys and 0 for the string keys.
function builtin_object_get_own_property_keys(thisv, newTarget, callee, data, args, O) {
  const obj = %ToObject(O);
  const keys = %OwnKeys(obj);
  const n = %Ordinary("ListLength", keys);
  const result = [];
  let count = 0;
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    if ((typeof k === "symbol") === (data === 1)) {
      // An array index is a Number inside the engine; script sees the String.
      %CreateDataPropertyOrThrow(result, count, typeof k === "number" ? "" + k : k);
      count = count + 1;
    }
  }
  return result;
}

// Object.hasOwn (clause 20.1.2.14).
function builtin_object_has_own(thisv, newTarget, callee, data, args, O, P) {
  const obj = %ToObject(O);
  const key = %ToPropertyKey(P);
  return %InternalMethod("GetOwnProperty", obj, key) !== undefined;
}

// Object.preventExtensions (clause 20.1.2.19).
function builtin_object_prevent_extensions(thisv, newTarget, callee, data, args, O) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    return O;
  }
  if (!%InternalMethod("PreventExtensions", O)) {
    %Throw("PREVENT_EXTENSIONS_FAILED");
  }
  return O;
}

// Object.seal and Object.freeze (clauses 20.1.2.22 and 20.1.2.6): `data` is the integrity level.
function builtin_object_set_integrity(thisv, newTarget, callee, data, args, O) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    return O;
  }
  if (!%Routine("set_integrity_level", O, data)) {
    %Throw("PREVENT_EXTENSIONS_FAILED");
  }
  return O;
}

// Object.setPrototypeOf (clause 20.1.2.23).
function builtin_object_set_prototype_of(thisv, newTarget, callee, data, args, O, proto) {
  if (O === undefined || O === null) {
    %ToObject(O);
  }
  if (proto !== null && typeof proto !== "object" && typeof proto !== "function") {
    %Throw("PROTOTYPE_NOT_OBJECT_OR_NULL");
  }
  if (typeof O !== "object" && typeof O !== "function") {
    return O;
  }
  if (!%InternalMethod("SetPrototypeOf", O, proto)) {
    %Throw("PROTOTYPE_SET_FAILED");
  }
  return O;
}

// Object.isExtensible (clause 20.1.2.15).
function builtin_object_is_extensible(thisv, newTarget, callee, data, args, O) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    return false;
  }
  return %InternalMethod("IsExtensible", O);
}

// Object.isFrozen and Object.isSealed (clauses 20.1.2.16 and 20.1.2.17): `data` is the integrity level.
function builtin_object_test_integrity(thisv, newTarget, callee, data, args, O) {
  if (O === null || (typeof O !== "object" && typeof O !== "function")) {
    return true;
  }
  return %Routine("test_integrity_level", O, data);
}

// Object.keys, Object.entries and Object.values (clauses 20.1.2.18, 20.1.2.5 and 20.1.2.24): EnumerableOwnProperties
// (clause 7.3.24), `data` 0 for keys, 1 for values and 2 for entries.
function builtin_object_enumerate(thisv, newTarget, callee, data, args, O) {
  const obj = %ToObject(O);
  const keys = %OwnKeys(obj);
  const n = %Ordinary("ListLength", keys);
  const result = [];
  let count = 0;
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    if (typeof k !== "symbol") {
      const desc = %InternalMethod("GetOwnProperty", obj, k);
      if (desc !== undefined && desc.enumerable) {
        let item = typeof k === "number" ? "" + k : k;
        if (data !== 0) {
          const value = %InternalMethod("Get", obj, k, obj);
          item = data === 1 ? value : [item, value];
        }
        %CreateDataPropertyOrThrow(result, count, item);
        count = count + 1;
      }
    }
  }
  return result;
}

// Object.fromEntries (clause 20.1.2.7): AddEntriesFromIterable with CreateDataPropertyOrThrow as the adder. What
// reading or adding an entry throws closes the iterator; what the iterator itself throws does not.
function builtin_object_from_entries(thisv, newTarget, callee, data, args, iterable) {
  if (iterable === undefined || iterable === null) {
    %ToObject(iterable);
  }
  const obj = {};
  const record = %Routine("get_iterator", iterable);
  const iterator = %Ordinary("ListGet", record, 0);
  const next = %Ordinary("ListGet", record, 1);
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return obj;
    }
    const entry = result.value;
    try {
      if (entry === null || (typeof entry !== "object" && typeof entry !== "function")) {
        %Throw("NOT_AN_OBJECT");
      }
      const key = entry[0];
      const value = entry[1];
      %CreateDataPropertyOrThrow(obj, %ToPropertyKey(key), value);
    } catch (error) {
      %Routine("iterator_close", iterator, true);
      throw error;
    }
  }
}

// Object.groupBy (clause 20.1.2.13) and Map.groupBy (clause 24.1.2.1) over GroupBy (clause 7.3.35): `data` is 1 for a Map,
// whose keys are not converted. A program does not see the groups before they are all made, so each is an array, and its key a
// property or an entry, from the start: the order of both is that of the keys' first appearance.
function builtin_group_by(thisv, newTarget, callee, data, args, items, callback) {
  if (items === undefined || items === null) {
    %ToObject(items);
  }
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const groups = data === 1 ? %collection_create(%Get("%Map.prototype%"), 0) : {};
  if (data === 0) {
    %InternalMethod("SetPrototypeOf", groups, null);
  }
  const record = %Routine("get_iterator", items);
  const iterator = %Ordinary("ListGet", record, 0);
  const next = %Ordinary("ListGet", record, 1);
  let k = 0;
  for (;;) {
    if (k >= 9007199254740991) {
      %Routine("iterator_close", iterator, true);
      %Throw("LENGTH_OVERFLOW");
    }
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return groups;
    }
    const value = result.value;
    let key;
    try {
      key = %Call(callback, undefined, value, k);
      if (data === 0) {
        key = %ToPropertyKey(key);
      }
    } catch (error) {
      %Routine("iterator_close", iterator, true);
      throw error;
    }
    let group;
    if (data === 1) {
      group = %map_get(groups, key);
      if (group === undefined) {
        group = [];
        %map_set(groups, key, group);
      }
    } else {
      if (%InternalMethod("GetOwnProperty", groups, key) === undefined) {
        %CreateDataPropertyOrThrow(groups, key, []);
      }
      group = groups[key];
    }
    %CreateDataPropertyOrThrow(group, group.length, value);
    k = k + 1;
  }
}

// Object.prototype.isPrototypeOf (clause 20.1.3.3).
function builtin_object_is_prototype_of(thisv, newTarget, callee, data, args, V) {
  if (V === null || (typeof V !== "object" && typeof V !== "function")) {
    return false;
  }
  const O = %ToObject(thisv);
  let current = %InternalMethod("GetPrototypeOf", V);
  while (current !== null) {
    if (current === O) {
      return true;
    }
    current = %InternalMethod("GetPrototypeOf", current);
  }
  return false;
}

// Object.prototype.propertyIsEnumerable (clause 20.1.3.4).
function builtin_object_property_is_enumerable(thisv, newTarget, callee, data, args, V) {
  const P = %ToPropertyKey(V);
  const O = %ToObject(thisv);
  const desc = %InternalMethod("GetOwnProperty", O, P);
  return desc === undefined ? false : desc.enumerable;
}

// Object.prototype.toLocaleString (clause 20.1.3.5).
function builtin_object_to_locale_string(thisv) {
  return thisv.toString();
}

// get and set Object.prototype.__proto__ (clause 20.1.3.8).
function builtin_object_get_proto(thisv) {
  return %InternalMethod("GetPrototypeOf", %ToObject(thisv));
}

function builtin_object_set_proto(thisv, newTarget, callee, data, args, proto) {
  if (thisv === undefined || thisv === null) {
    %ToObject(thisv);
  }
  if (proto !== null && typeof proto !== "object" && typeof proto !== "function") {
    return undefined;
  }
  if (typeof thisv !== "object" && typeof thisv !== "function") {
    return undefined;
  }
  if (!%InternalMethod("SetPrototypeOf", thisv, proto)) {
    %Throw("PROTOTYPE_SET_FAILED");
  }
  return undefined;
}

// __defineGetter__ and __defineSetter__ (clauses 20.1.3.6 and 20.1.3.7): `data` is 0 for the getter.
function builtin_object_define_accessor(thisv, newTarget, callee, data, args, P, accessor) {
  const O = %ToObject(thisv);
  if (typeof accessor !== "function") {
    if (data === 0) {
      %Throw("GETTER_NOT_FUNCTION");
    }
    %Throw("SETTER_NOT_FUNCTION");
  }
  const desc = {};
  %InternalMethod("SetPrototypeOf", desc, null);
  %CreateDataPropertyOrThrow(desc, data === 0 ? "get" : "set", accessor);
  %CreateDataPropertyOrThrow(desc, "enumerable", true);
  %CreateDataPropertyOrThrow(desc, "configurable", true);
  const key = %ToPropertyKey(P);
  %Routine("define_property_or_throw", O, key, desc);
  return undefined;
}

// __lookupGetter__ and __lookupSetter__ (clauses 20.1.3.9 and 20.1.3.10): `data` is 0 for the getter.
function builtin_object_lookup_accessor(thisv, newTarget, callee, data, args, P) {
  let O = %ToObject(thisv);
  const key = %ToPropertyKey(P);
  while (O !== null) {
    const desc = %InternalMethod("GetOwnProperty", O, key);
    if (desc !== undefined) {
      return data === 0 ? desc.get : desc.set;
    }
    O = %InternalMethod("GetPrototypeOf", O);
  }
  return undefined;
}

// Symbol.for (clause 20.4.2.2).
function builtin_symbol_for(thisv, newTarget, callee, data, args, key) {
  return %symbol_for(`${key}`);
}

// Function.prototype.apply of an array-like that runs script when read (CreateListFromArrayLike, clause 7.3.19): its
// elements go into an array of the engine's own, which `apply` then reads without running any.
function _routine_apply_array_like(apply, func, thisArg, arrayLike) {
  const len = %ToLength(arrayLike.length);
  if (len > 65536) {
    %Throw("STACK_BYTES");
  }
  const list = [];
  for (let i = 0; i < len; i++) {
    %CreateDataPropertyOrThrow(list, i, arrayLike[i]);
  }
  return %TailCall(apply, func, thisArg, list);
}

// [[Construct]] of a bound function (clause 10.4.1.2): the target, the argument list and the new target.
function _routine_bound_construct(target, list, newTarget) {
  const args = [];
  const n = %Ordinary("ListLength", list);
  for (let i = 0; i < n; i++) {
    %CreateDataPropertyOrThrow(args, i, %Ordinary("ListGet", list, i));
  }
  return %Construct(target, args, newTarget);
}

// ---- Iterator and the iterator helpers (clauses 27.1.2 to 27.1.4) -----------------------------------------------
//
// A helper is a generator of the dialect: `function*` below, called with %Routine by the method that validates the
// arguments. The object it answers is an ordinary object over %IteratorHelperPrototype% with a suspended frame, as a
// generator's is, and what a program may ask of it goes through the two methods of that prototype. Slot 31 is
// [[UnderlyingIterators]], which only a helper has: the iterator, or null for Iterator.concat, whose list is empty.
//
// A `yield` below comes back by falling through (next) or as a return completion (return), never as a throw: no method
// throws into a helper. What closes the underlying iterator when it is left is therefore a `finally` that the
// fall-through passes by, and an error of that closing is the call's, as IteratorClose of a return completion has it.

// Iterator (clause 27.1.3.1.1).
function builtin_iterator(thisv, newTarget, callee, data, args) {
  if (newTarget === undefined) {
    %Throw("ITERATOR_REQUIRES_NEW");
  }
  if (newTarget === callee) {
    %Throw("ITERATOR_ABSTRACT");
  }
  const O = {};
  %InternalMethod("SetPrototypeOf", O, %Routine("proto_from_ctor", newTarget, %Get("%Iterator.prototype%")));
  return O;
}

// GetIteratorFlattenable (clause 7.4.5) as the pair of the iterator and its next method; `strings` says that a
// primitive string is iterated rather than refused.
function _routine_get_iterator_flattenable(obj, strings) {
  if ((typeof obj !== "object" || obj === null) && typeof obj !== "function" && !(strings && typeof obj === "string")) {
    %Throw("NOT_AN_OBJECT");
  }
  const method = %GetMethod(obj, %WellKnown("Symbol.iterator"));
  const iterator = method === undefined ? obj : %Call(method, obj);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  return %Ordinary("ListPair", iterator, %InternalMethod("Get", iterator, "next", iterator));
}

// Iterator.from (clause 27.1.3.2.2). OrdinaryHasInstance of %Iterator% walks to its `prototype`, which cannot change.
function builtin_iterator_from(thisv, newTarget, callee, data, args, O) {
  const record = %Routine("get_iterator_flattenable", O, true);
  const iterator = %Ordinary("ListGet", record, 0);
  const home = %Get("%Iterator.prototype%");
  let current = %InternalMethod("GetPrototypeOf", iterator);
  while (current !== null) {
    if (current === home) {
      return iterator;
    }
    current = %InternalMethod("GetPrototypeOf", current);
  }
  const wrapper = {};
  %InternalMethod("SetPrototypeOf", wrapper, %Get("%WrapForValidIteratorPrototype%"));
  %SetSlot(wrapper, 7, 32, [iterator, %Ordinary("ListGet", record, 1)]);
  return wrapper;
}

function builtin_wrap_iterator_next(thisv, newTarget, callee, data, args) {
  const iterated = %GetSlot(thisv, 7, 32);
  if (iterated === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  return %Call(iterated[1], iterated[0]);
}

function builtin_wrap_iterator_return(thisv, newTarget, callee, data, args) {
  const iterated = %GetSlot(thisv, 7, 32);
  if (iterated === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const iterator = iterated[0];
  const closer = %GetMethod(iterator, "return");
  if (closer === undefined) {
    return {value: undefined, done: true};
  }
  return %Call(closer, iterator);
}

// SetterThatIgnoresPrototypeProperties (clause 7.3.37): `home` is the object whose property a program must
// not be able to change by assigning to the property of an object that inherits from it.
function _routine_set_ignoring_prototype(O, home, key, value) {
  if ((typeof O !== "object" || O === null) && typeof O !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  if (O === home) {
    %Throw("CANNOT_ASSIGN_READ_ONLY");
  }
  if (%InternalMethod("GetOwnProperty", O, key) === undefined) {
    %CreateDataPropertyOrThrow(O, key, value);
  } else {
    O[key] = value;
  }
  return undefined;
}

function builtin_iterator_get_constructor(thisv, newTarget, callee, data, args) {
  return %Get("%Iterator%");
}

function builtin_iterator_set_constructor(thisv, newTarget, callee, data, args, v) {
  return %Routine("set_ignoring_prototype", thisv, %Get("%Iterator.prototype%"), "constructor", v);
}

function builtin_iterator_get_to_string_tag(thisv, newTarget, callee, data, args) {
  return "Iterator";
}

function builtin_iterator_set_to_string_tag(thisv, newTarget, callee, data, args, v) {
  return %Routine("set_ignoring_prototype", thisv, %Get("%Iterator.prototype%"), %WellKnown("Symbol.toStringTag"), v);
}

// What every method of the prototype asks of its receiver before its argument.
function _routine_iterator_receiver(O) {
  if ((typeof O !== "object" || O === null) && typeof O !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
}

// The callback of a method, which closes the receiver when it is not callable.
function _routine_iterator_callback(O, callback) {
  %Routine("iterator_receiver", O);
  if (typeof callback !== "function") {
    %Routine("iterator_close", O, true);
    %Throw("NOT_CALLABLE");
  }
}

// The limit of take and drop as an integer or +Infinity, closing the receiver when it is not one.
function _routine_iterator_limit(O, limit) {
  %Routine("iterator_receiver", O);
  let n;
  try {
    n = +%ToPrimitive(limit, 1);
  } catch (e) {
    %Routine("iterator_close", O, true);
    throw e;
  }
  if (n !== n || n <= -1) {
    %Routine("iterator_close", O, true);
    %Throw("ITERATOR_LIMIT");
  }
  return n === 1 / 0 ? n : n - (n % 1);
}

function* _routine_iterator_helper_map(iterator, next, mapper) {
  for (let counter = 0;; counter++) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    const value = result.value;
    let mapped;
    try {
      mapped = %Call(mapper, undefined, value, counter);
    } catch (e) {
      %Routine("iterator_close", iterator, true);
      throw e;
    }
    let left = true;
    try {
      yield mapped;
      left = false;
    } finally {
      if (left) {
        %Routine("iterator_close", iterator, false);
      }
    }
  }
}

function* _routine_iterator_helper_filter(iterator, next, predicate) {
  for (let counter = 0;; counter++) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    const value = result.value;
    let selected;
    try {
      selected = %Call(predicate, undefined, value, counter);
    } catch (e) {
      %Routine("iterator_close", iterator, true);
      throw e;
    }
    if (selected) {
      let left = true;
      try {
        yield value;
        left = false;
      } finally {
        if (left) {
          %Routine("iterator_close", iterator, false);
        }
      }
    }
  }
}

function* _routine_iterator_helper_take(iterator, next, limit) {
  for (let remaining = limit;; remaining--) {
    if (remaining === 0) {
      %Routine("iterator_close", iterator, false);
      return undefined;
    }
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    const value = result.value;
    let left = true;
    try {
      yield value;
      left = false;
    } finally {
      if (left) {
        %Routine("iterator_close", iterator, false);
      }
    }
  }
}

function* _routine_iterator_helper_drop(iterator, next, limit) {
  for (let remaining = limit; remaining > 0; remaining--) {
    const skipped = %Call(next, iterator);
    if ((typeof skipped !== "object" || skipped === null) && typeof skipped !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (skipped.done) {
      return undefined;
    }
  }
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    const value = result.value;
    let left = true;
    try {
      yield value;
      left = false;
    } finally {
      if (left) {
        %Routine("iterator_close", iterator, false);
      }
    }
  }
}

// Closing the inner iterator and then the outer one for a return completion: an error of the first is the call's, and
// the outer one is closed under it.
function _routine_iterator_helper_close_both(inner, outer) {
  try {
    %Routine("iterator_close", inner, false);
  } catch (e) {
    %Routine("iterator_close", outer, true);
    throw e;
  }
  %Routine("iterator_close", outer, false);
}

function* _routine_iterator_helper_flat_map(iterator, next, mapper) {
  for (let counter = 0;; counter++) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return undefined;
    }
    const value = result.value;
    let inner;
    let innerNext;
    try {
      const record = %Routine("get_iterator_flattenable", %Call(mapper, undefined, value, counter), false);
      inner = %Ordinary("ListGet", record, 0);
      innerNext = %Ordinary("ListGet", record, 1);
    } catch (e) {
      %Routine("iterator_close", iterator, true);
      throw e;
    }
    for (;;) {
      let innerDone;
      let innerValue;
      try {
        const step = %Call(innerNext, inner);
        if ((typeof step !== "object" || step === null) && typeof step !== "function") {
          %Throw("ITERATOR_RESULT_NOT_OBJECT");
        }
        innerDone = step.done ? true : false;
        if (!innerDone) {
          innerValue = step.value;
        }
      } catch (e) {
        %Routine("iterator_close", iterator, true);
        throw e;
      }
      if (innerDone) {
        break;
      }
      let left = true;
      try {
        yield innerValue;
        left = false;
      } finally {
        if (left) {
          %Routine("iterator_helper_close_both", inner, iterator);
        }
      }
    }
  }
}

// `iterables` is the engine's own array of iterable and @@iterator method, two entries each.
function* _routine_iterator_helper_concat(iterables, count) {
  for (let i = 0; i < count; i = i + 2) {
    const iterator = %Call(iterables[i + 1], iterables[i]);
    if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
      %Throw("NOT_AN_OBJECT");
    }
    const next = %InternalMethod("Get", iterator, "next", iterator);
    for (;;) {
      const result = %Call(next, iterator);
      if ((typeof result !== "object" || result === null) && typeof result !== "function") {
        %Throw("ITERATOR_RESULT_NOT_OBJECT");
      }
      if (result.done) {
        break;
      }
      const value = result.value;
      let left = true;
      try {
        yield value;
        left = false;
      } finally {
        if (left) {
          %Routine("iterator_close", iterator, false);
        }
      }
    }
  }
  return undefined;
}

function builtin_iterator_concat(thisv, newTarget, callee, data, args) {
  const n = %Ordinary("ListLength", args);
  const iterables = [];
  for (let i = 0; i < n; i++) {
    const item = %Ordinary("ListGet", args, i);
    if ((typeof item !== "object" || item === null) && typeof item !== "function") {
      %Throw("NOT_AN_OBJECT");
    }
    const method = %GetMethod(item, %WellKnown("Symbol.iterator"));
    if (method === undefined) {
      %Throw("NOT_ITERABLE");
    }
    %CreateDataPropertyOrThrow(iterables, 2 * i, item);
    %CreateDataPropertyOrThrow(iterables, 2 * i + 1, method);
  }
  const helper = %Routine("iterator_helper_concat", iterables, 2 * n);
  %SetSlot(helper, 7, 31, null);
  return helper;
}

function builtin_iterator_map(thisv, newTarget, callee, data, args, mapper) {
  %Routine("iterator_callback", thisv, mapper);
  const helper = %Routine("iterator_helper_map", thisv, %InternalMethod("Get", thisv, "next", thisv), mapper);
  %SetSlot(helper, 7, 31, thisv);
  return helper;
}

function builtin_iterator_filter(thisv, newTarget, callee, data, args, predicate) {
  %Routine("iterator_callback", thisv, predicate);
  const helper = %Routine("iterator_helper_filter", thisv, %InternalMethod("Get", thisv, "next", thisv), predicate);
  %SetSlot(helper, 7, 31, thisv);
  return helper;
}

function builtin_iterator_flat_map(thisv, newTarget, callee, data, args, mapper) {
  %Routine("iterator_callback", thisv, mapper);
  const helper = %Routine("iterator_helper_flat_map", thisv, %InternalMethod("Get", thisv, "next", thisv), mapper);
  %SetSlot(helper, 7, 31, thisv);
  return helper;
}

function builtin_iterator_take(thisv, newTarget, callee, data, args, limit) {
  const n = %Routine("iterator_limit", thisv, limit);
  const helper = %Routine("iterator_helper_take", thisv, %InternalMethod("Get", thisv, "next", thisv), n);
  %SetSlot(helper, 7, 31, thisv);
  return helper;
}

function builtin_iterator_drop(thisv, newTarget, callee, data, args, limit) {
  const n = %Routine("iterator_limit", thisv, limit);
  const helper = %Routine("iterator_helper_drop", thisv, %InternalMethod("Get", thisv, "next", thisv), n);
  %SetSlot(helper, 7, 31, thisv);
  return helper;
}

// %IteratorHelperPrototype%.next (clause 27.1.2.1.1): GeneratorResume with the brand of a helper.
function builtin_iterator_helper_next(thisv, newTarget, callee, data, args) {
  const state = %coroutine_state(thisv, 3);
  if (state === -1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state === 2) {
    %Throw("GENERATOR_RUNNING");
  }
  if (state === 3) {
    return {value: undefined, done: true};
  }
  return %ResumeGenerator(thisv, 0, undefined);
}

// %IteratorHelperPrototype%.return (clause 27.1.2.1.2). One that has not started is completed first, so that what
// closing the underlying iterator runs finds it completed.
function builtin_iterator_helper_return(thisv, newTarget, callee, data, args) {
  const state = %coroutine_state(thisv, 3);
  if (state === -1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state === 2) {
    %Throw("GENERATOR_RUNNING");
  }
  if (state === 1) {
    return %ResumeGenerator(thisv, 1, undefined);
  }
  if (state === 0) {
    %coroutine_close(thisv);
    const underlying = %GetSlot(thisv, 7, 31);
    if (underlying !== null) {
      %Routine("iterator_close", underlying, false);
    }
  }
  return {value: undefined, done: true};
}

// The methods that consume the receiver. `data` tells some (0), every (1), find (2) and forEach (3) apart: they differ
// only in what a callback's answer ends the walk with.
function builtin_iterator_search(thisv, newTarget, callee, data, args, callback) {
  %Routine("iterator_callback", thisv, callback);
  const next = %InternalMethod("Get", thisv, "next", thisv);
  for (let counter = 0;; counter++) {
    const result = %Call(next, thisv);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return data === 0 ? false : data === 1 ? true : undefined;
    }
    const value = result.value;
    let answer;
    try {
      answer = %Call(callback, undefined, value, counter);
    } catch (e) {
      %Routine("iterator_close", thisv, true);
      throw e;
    }
    if (data !== 3 && (data === 1 ? !answer : answer)) {
      %Routine("iterator_close", thisv, false);
      return data === 0 ? true : data === 1 ? false : value;
    }
  }
}

function builtin_iterator_reduce(thisv, newTarget, callee, data, args, reducer, initialValue) {
  %Routine("iterator_callback", thisv, reducer);
  const next = %InternalMethod("Get", thisv, "next", thisv);
  let accumulator = initialValue;
  let counter = 0;
  if (%Ordinary("ListLength", args) < 2) {
    const first = %Call(next, thisv);
    if ((typeof first !== "object" || first === null) && typeof first !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (first.done) {
      %Throw("REDUCE_OF_NOTHING");
    }
    accumulator = first.value;
    counter = 1;
  }
  for (;; counter++) {
    const result = %Call(next, thisv);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return accumulator;
    }
    const value = result.value;
    try {
      accumulator = %Call(reducer, undefined, accumulator, value, counter);
    } catch (e) {
      %Routine("iterator_close", thisv, true);
      throw e;
    }
  }
}

function builtin_iterator_to_array(thisv, newTarget, callee, data, args) {
  %Routine("iterator_receiver", thisv);
  const next = %InternalMethod("Get", thisv, "next", thisv);
  const items = [];
  for (let n = 0;; n++) {
    const result = %Call(next, thisv);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return items;
    }
    %CreateDataPropertyOrThrow(items, n, result.value);
  }
}

// ---- ArrayBuffer (clause 25.1) --------------------------------------------------------------------------------------
//
// The kernels read, make and copy the bytes; the order of the steps, and every step that may run script, is here. After
// each of those steps the buffer is measured again: a valueOf or a species constructor may have detached or resized it.

// The constructors of ArrayBuffer (clause 25.1.4.1) and, with `data` 1, of SharedArrayBuffer (clause 25.2.3.1). The lengths are
// compared before the prototype is read.
function builtin_array_buffer(thisv, newTarget, callee, data, args, length, options) {
  if (newTarget === undefined) {
    %Throw("BUFFER_REQUIRES_NEW");
  }
  if (data === 1) {
    %sharedarraybuffer_permitted();
  }
  const byteLength = %Routine("to_index", length);
  let max;
  if (options !== null && (typeof options === "object" || typeof options === "function")) {
    max = options.maxByteLength;
    if (max !== undefined) {
      max = %Routine("to_index", max);
      if (byteLength > max) {
        %Throw("BUFFER_PAST_MAXIMUM");
      }
    }
  }
  if (data === 1) {
    return %sharedarraybuffer_allocate(byteLength, max, %Routine("proto_from_ctor", newTarget, %Get("%SharedArrayBuffer.prototype%")));
  }
  return %arraybuffer_allocate(byteLength, max, %Routine("proto_from_ctor", newTarget, %Get("%ArrayBuffer.prototype%")));
}

// ArrayBuffer.prototype.resize (clause 25.1.6.6).
function builtin_array_buffer_resize(thisv, newTarget, callee, data, args, newLength) {
  const max = %arraybuffer_max_length(thisv);
  if (max === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const byteLength = %Routine("to_index", newLength);
  if (%arraybuffer_length(thisv) < 0) {
    %Throw("BUFFER_DETACHED");
  }
  if (byteLength > max) {
    %Throw("BUFFER_PAST_MAXIMUM");
  }
  %arraybuffer_resize(thisv, byteLength);
}

// ArrayBuffer.prototype.slice (clause 25.1.6.7).
function builtin_array_buffer_slice(thisv, newTarget, callee, data, args, start, end) {
  const len = %arraybuffer_length(thisv);
  if (len === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (len < 0) {
    %Throw("BUFFER_DETACHED");
  }
  const first = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  const newLen = final > first ? final - first : 0;
  let made;
  if (%buffer_species(thisv) !== undefined) {
    made = %arraybuffer_allocate(newLen, undefined, %Get("%ArrayBuffer.prototype%"));
  } else {
    const C = %Routine("species_constructor", thisv, %Get("%ArrayBuffer%"));
    made = %Construct(C, [newLen], C);
    const room = %arraybuffer_length(made);
    if (room === undefined) {
      %Throw("INCOMPATIBLE_RECEIVER");
    }
    if (made === thisv || room < newLen) {
      %Throw("BUFFER_SPECIES"); // a detached one has a length of -1 here
    }
  }
  const currentLen = %arraybuffer_length(thisv);
  if (currentLen < 0) {
    %Throw("BUFFER_DETACHED");
  }
  if (first < currentLen) {
    %arraybuffer_copy(made, 0, thisv, first, currentLen - first < newLen ? currentLen - first : newLen, 0);
  }
  return made;
}

// ArrayBuffer.prototype.transfer and transferToFixedLength (clauses 25.1.6.8 and 25.1.6.9): ArrayBufferCopyAndDetach
// (clause 25.1.3.3). `data` is 1 for the second. A resizable buffer's own maximum bounds the new length.
function builtin_array_buffer_transfer(thisv, newTarget, callee, data, args, newLength) {
  let length = %arraybuffer_length(thisv);
  if (length === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (newLength !== undefined) {
    length = %Routine("to_index", newLength);
  }
  if (%arraybuffer_length(thisv) < 0) {
    %Throw("BUFFER_DETACHED");
  }
  const max = data === 0 ? %arraybuffer_max_length(thisv) : undefined;
  if (max !== undefined && length > max) {
    %Throw("BUFFER_PAST_MAXIMUM");
  }
  return %arraybuffer_transfer(thisv, length, max, %Get("%ArrayBuffer.prototype%"));
}

// ---- SharedArrayBuffer (clause 25.2) --------------------------------------------------------------------------------
//
// A shared buffer is never detached and never shorter, so a length once read stays inside it.

// SharedArrayBuffer.prototype.grow (clause 25.2.5.3).
function builtin_shared_array_buffer_grow(thisv, newTarget, callee, data, args, newLength) {
  if (!%sharedarraybuffer_get_growable(thisv)) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  %sharedarraybuffer_grow(thisv, %Routine("to_index", newLength));
}

// SharedArrayBuffer.prototype.slice (clause 25.2.5.6).
function builtin_shared_array_buffer_slice(thisv, newTarget, callee, data, args, start, end) {
  const len = %sharedarraybuffer_get_byte_length(thisv);
  const first = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  const newLen = final > first ? final - first : 0;
  const C = %Routine("species_constructor", thisv, %Get("%SharedArrayBuffer%"));
  const made = %Construct(C, [newLen], C);
  const room = %sharedarraybuffer_get_byte_length(made);
  if (%buffer_same(made, thisv) || room < newLen) {
    %Throw("SHARED_BUFFER_SPECIES");
  }
  %arraybuffer_copy(made, 0, thisv, first, newLen, 0);
  return made;
}

// ---- Atomics (clause 25.4) --------------------------------------------------------------------------------------------
//
// The array is validated, then the index is converted and compared with the length from before, then the values are converted. The
// kernel validates the place again, since the conversions may run script, and does the one operation.

// ValidateAtomicAccessOnIntegerTypedArray (clause 25.4.3.3), as the index of an element.
function _routine_atomics_index(ta, index) {
  const length = %atomics_length(ta);
  const i = %Routine("to_index", index);
  if (i >= length) {
    %Throw("INDEX_OUT_OF_RANGE");
  }
  return i;
}

// The conversion of a value for the array: ToBigInt, or ToIntegerOrInfinity, which has no -0.
function _routine_atomics_value(ta, value) {
  return %typedarray_is_big(ta) ? %Routine("to_bigint", value) : %math_trunc(+value) || 0;
}

// Atomics.load (clause 25.4.9).
function builtin_atomics_load(thisv, newTarget, callee, data, args, ta, index) {
  return %atomics_load(ta, %Routine("atomics_index", ta, index));
}

// Atomics.store (clause 25.4.11).
function builtin_atomics_store(thisv, newTarget, callee, data, args, ta, index, value) {
  const i = %Routine("atomics_index", ta, index);
  return %atomics_store(ta, i, %Routine("atomics_value", ta, value));
}

// AtomicReadModifyWrite (clause 25.4.3.14): add, sub, and, or, xor and exchange, which are 0 to 5 in `data`.
function builtin_atomics_modify(thisv, newTarget, callee, data, args, ta, index, value) {
  const i = %Routine("atomics_index", ta, index);
  return %atomics_modify(ta, i, %Routine("atomics_value", ta, value), data);
}

// Atomics.compareExchange (clause 25.4.6).
function builtin_atomics_compare_exchange(thisv, newTarget, callee, data, args, ta, index, expected) {
  const replacement = %Ordinary("ListLength", args) > 3 ? %Ordinary("ListGet", args, 3) : undefined;
  const i = %Routine("atomics_index", ta, index);
  const before = %Routine("atomics_value", ta, expected);
  return %atomics_compare_exchange(ta, i, before, %Routine("atomics_value", ta, replacement));
}

// The same for what an agent waits on: an Int32Array or BigInt64Array, and over a SharedArrayBuffer when `shared`.
function _routine_atomics_wait_index(ta, index, shared) {
  const length = %atomics_wait_length(ta, shared);
  const i = %Routine("to_index", index);
  if (i >= length) {
    %Throw("INDEX_OUT_OF_RANGE");
  }
  return i;
}

// The timeout of a wait, the fourth argument, in milliseconds: at least 0, and infinite for none.
function _routine_atomics_timeout(args) {
  const q = +(%Ordinary("ListLength", args) > 3 ? %Ordinary("ListGet", args, 3) : undefined);
  return q !== q ? 1 / 0 : q > 0 ? q : 0;
}

// Atomics.wait (clause 25.4.14): DoWait with ~sync~.
function builtin_atomics_wait(thisv, newTarget, callee, data, args, ta, index, value) {
  const i = %Routine("atomics_wait_index", ta, index, true);
  const v = %Routine("atomics_value", ta, value);
  const end = %atomics_wait(ta, i, v, %Routine("atomics_timeout", args), undefined);
  return end === 0 ? "ok" : end === 1 ? "not-equal" : "timed-out";
}

// Atomics.waitAsync (clause 25.4.16): DoWait with ~async~. All it answers with is made before the wait is queued.
function builtin_atomics_wait_async(thisv, newTarget, callee, data, args, ta, index, value) {
  const i = %Routine("atomics_wait_index", ta, index, true);
  const v = %Routine("atomics_value", ta, value);
  const t = %Routine("atomics_timeout", args);
  const promise = %Routine("promise_create", %Get("%Promise.prototype%"));
  const result = {};
  %CreateDataPropertyOrThrow(result, "async", true);
  %CreateDataPropertyOrThrow(result, "value", promise);
  const settle = %hidden_function("builtin_atomics_settle_job", promise, undefined, undefined, undefined);
  const end = %atomics_wait_async(ta, i, v, t, settle, promise);
  if (end !== 0) {
    %CreateDataPropertyOrThrow(result, "async", false);
    %CreateDataPropertyOrThrow(result, "value", end === 1 ? "not-equal" : "timed-out");
  }
  return result;
}

// The job of a wait that another agent's notify ended, or the clock.
function builtin_atomics_settle_job(thisv, newTarget, callee, data, args, timedOut) {
  %Routine("atomics_settle", %GetSlot(callee, 7, 33), timedOut ? "timed-out" : "ok");
}

// Resolves the promise of a wait, unless a notify that was cut short had done it.
function _routine_atomics_settle(promise, how) {
  if (%GetSlot(promise, 7, 5) === 0) {
    %Routine("promise_resolve", promise, how);
  }
}

// Atomics.notify (clause 25.4.15).
function builtin_atomics_notify(thisv, newTarget, callee, data, args, ta, index, count) {
  const i = %Routine("atomics_wait_index", ta, index, false);
  const c = count === undefined ? 1 / 0 : %math_trunc(+count) || 0;
  const n = %atomics_notify(ta, i, c > 0 ? c : 0);
  if (n > 0) {
    // NotifyWaiter (clause 25.4.3.11): an asynchronous wait of this agent is resolved here and now, the oldest first.
    %atomics_take_own();
    let promise = %atomics_next_own(false);
    while (promise !== undefined) {
      %Routine("atomics_settle", promise, "ok");
      promise = %atomics_next_own(true);
    }
  }
  return n;
}

// Atomics.isLockFree (clause 25.4.8).
function builtin_atomics_is_lock_free(thisv, newTarget, callee, data, args, size) {
  return %atomics_is_lock_free(%math_trunc(+size) || 0);
}

// ---- The typed arrays (clause 23.2) ---------------------------------------------------------------------------------
//
// `data` of a constructor is its element type, a number of src/buffer/kinds.def. As with ArrayBuffer, a kernel is given a
// range measured after the last step that may run script.

// %TypedArray% (clause 23.2.1.1).
function builtin_typed_array() {
  %Throw("TYPED_ARRAY_ABSTRACT");
}

// AllocateTypedArray with a length (clause 23.2.5.1.1): a typed array of `length` elements, all zero.
function _routine_typed_array_allocate(kind, length, proto) {
  const bytes = length * %typedarray_width(kind);
  // Past the integers that a Number holds, any length is as impossible as the greatest.
  const buffer = %arraybuffer_allocate(bytes > 9007199254740991 ? 9007199254740991 : bytes, undefined, %Get("%ArrayBuffer.prototype%"));
  return %typedarray_create(kind, buffer, 0, length, proto);
}

// The twelve constructors (clause 23.2.5.1).
function builtin_typed_array_constructor(thisv, newTarget, callee, data, args, first, byteOffset, length) {
  if (newTarget === undefined) {
    %Throw("BUFFER_REQUIRES_NEW");
  }
  const fallback = %typedarray_intrinsic(data, true);
  if (first === null || (typeof first !== "object" && typeof first !== "function")) {
    const elements = %Routine("to_index", first);
    return %Routine("typed_array_allocate", data, elements, %Routine("proto_from_ctor", newTarget, fallback));
  }
  const proto = %Routine("proto_from_ctor", newTarget, fallback);
  if (%typedarray_is_big(first) !== undefined) {
    // InitializeTypedArrayFromTypedArray (clause 23.2.5.1.2).
    const count = %typedarray_length(first);
    if (count < 0) {
      %Throw("VIEW_OUT_OF_BOUNDS");
    }
    const made = %Routine("typed_array_allocate", data, count, proto);
    if (%typedarray_is_big(made) !== %typedarray_is_big(first)) {
      %Throw("TYPED_ARRAY_CONTENT");
    }
    %typedarray_convert(made, 0, first, 0, count, 0);
    return made;
  }
  if (%buffer_length(first) !== undefined) {
    return %Routine("typed_array_of_buffer", data, first, byteOffset, length, proto);
  }
  const using = %GetMethod(first, %WellKnown("Symbol.iterator"));
  if (using !== undefined) {
    const values = %Routine("iterator_to_list", first, using);
    return %Routine("typed_array_fill_from", %Routine("typed_array_allocate", data, values.length, proto), values, values.length, undefined, undefined);
  }
  const count = %ToLength(first.length);
  return %Routine("typed_array_fill_from", %Routine("typed_array_allocate", data, count, proto), first, count, undefined, undefined);
}

// InitializeTypedArrayFromArrayBuffer (clause 23.2.5.1.3). Whether the buffer can be resized is read between the two
// conversions; nothing changes it.
function _routine_typed_array_of_buffer(kind, buffer, byteOffset, length, proto) {
  const width = %typedarray_width(kind);
  const offset = %Routine("to_index", byteOffset);
  if (offset % width !== 0) {
    %Throw("VIEW_OFFSET");
  }
  const resizable = %buffer_max_length(buffer) !== undefined;
  const elements = length === undefined ? undefined : %Routine("to_index", length);
  const bytes = %buffer_length(buffer);
  if (bytes < 0) {
    %Throw("BUFFER_DETACHED");
  }
  if (elements !== undefined) {
    if (offset + elements * width > bytes) {
      %Throw("VIEW_LENGTH");
    }
    return %typedarray_create(kind, buffer, offset, elements, proto);
  }
  if (offset > bytes) {
    %Throw("VIEW_OFFSET");
  }
  if (!resizable && bytes % width !== 0) {
    %Throw("VIEW_LENGTH");
  }
  return %typedarray_create(kind, buffer, offset, resizable ? undefined : (bytes - offset) / width, proto);
}

// IteratorToList of GetIteratorFromMethod (clauses 7.4.4 and 7.4.15).
function _routine_iterator_to_list(items, method) {
  const iterator = %Call(method, items);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const next = iterator.next;
  const values = [];
  for (let n = 0;; n++) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return values;
    }
    %CreateDataPropertyOrThrow(values, n, result.value);
  }
}

// The elements of `source`, mapped when there is a mapper, stored one by one: the end of `from` and of the constructors
// (clauses 23.2.2.1, 23.2.5.1.4 and 23.2.5.1.5). Each step may run script, and a store checks the target anew.
function _routine_typed_array_fill_from(target, source, count, mapper, thisArg) {
  for (let k = 0; k < count; k++) {
    const value = source[k];
    target[k] = mapper === undefined ? value : %Call(mapper, thisArg, value, k);
  }
  return target;
}

// TypedArrayCreateFromCtor with a length (clause 23.2.4.2).
function _routine_typed_array_construct(C, length) {
  const made = %Construct(C, [length], C);
  const now = %typedarray_length(made);
  if (now === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (now < 0) {
    %Throw("VIEW_OUT_OF_BOUNDS");
  }
  if (now < length) {
    %Throw("TYPED_ARRAY_TOO_SHORT");
  }
  return made;
}

// %TypedArray%.from (clause 23.2.2.1). An iterable is read to its end before the constructor runs; an array-like is read
// element by element between the mapper's calls.
function builtin_typed_array_from(thisv, newTarget, callee, data, args, source, mapper, thisArg) {
  if (!%Ordinary("IsConstructor", thisv)) {
    %Throw("NOT_CONSTRUCTOR");
  }
  if (mapper !== undefined && typeof mapper !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const using = %GetMethod(source, %WellKnown("Symbol.iterator"));
  let from, count;
  if (using !== undefined) {
    from = %Routine("iterator_to_list", source, using);
    count = from.length;
  } else {
    from = %ToObject(source);
    count = %ToLength(from.length);
  }
  return %Routine("typed_array_fill_from", %Routine("typed_array_construct", thisv, count), from, count, mapper, thisArg);
}

// %TypedArray%.of (clause 23.2.2.2).
function builtin_typed_array_of(thisv, newTarget, callee, data, args) {
  const count = %Ordinary("ListLength", args);
  if (!%Ordinary("IsConstructor", thisv)) {
    %Throw("NOT_CONSTRUCTOR");
  }
  const made = %Routine("typed_array_construct", thisv, count);
  for (let k = 0; k < count; k++) {
    made[k] = %Ordinary("ListGet", args, k);
  }
  return made;
}

// ValidateTypedArray (clause 23.2.4.4): the length now.
function _routine_typed_array_validate(O) {
  const len = %typedarray_length(O);
  if (len === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (len < 0) {
    %Throw("VIEW_OUT_OF_BOUNDS");
  }
  return len;
}

// TypedArraySpeciesCreate (clause 23.2.4.1) with a length. No script runs between the last look at the new object and the
// caller's next step.
function _routine_typed_array_species_create(exemplar, length) {
  const kind = %typedarray_kind(exemplar);
  if (%buffer_species(exemplar) !== undefined) {
    return %Routine("typed_array_allocate", kind, length, %typedarray_intrinsic(kind, true));
  }
  const made = %Routine("typed_array_construct", %Routine("species_constructor", exemplar, %typedarray_intrinsic(kind, false)), length);
  if (%typedarray_is_big(made) !== %typedarray_is_big(exemplar)) {
    %Throw("TYPED_ARRAY_CONTENT");
  }
  return made;
}

// The value as an element of a typed array of O's content type.
function _routine_typed_array_element_value(O, value) {
  return %typedarray_is_big(O) ? %Routine("to_bigint", value) : +value;
}

// %TypedArray%.prototype.at (clause 23.2.3.1).
function builtin_typed_array_at(thisv, newTarget, callee, data, args, index) {
  const len = %Routine("typed_array_validate", thisv);
  const relative = %math_trunc(+index);
  const k = relative >= 0 ? relative : relative < 0 ? len + relative : 0;
  return k < 0 || k >= len ? undefined : thisv[k];
}

// %TypedArray%.prototype.copyWithin (clause 23.2.3.6). The bytes that both the source and the target still have are copied.
function builtin_typed_array_copy_within(thisv, newTarget, callee, data, args, target, start, end) {
  const len = %Routine("typed_array_validate", thisv);
  const to = %Routine("relative_index", target, len);
  const from = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  let count = final - from < len - to ? final - from : len - to;
  if (count > 0) {
    const now = %Routine("typed_array_validate", thisv);
    count = count < now - from ? count : now - from;
    count = count < now - to ? count : now - to;
    if (count > 0) {
      %typedarray_convert(thisv, to, thisv, from, count, 0);
    }
  }
  return thisv;
}

// %TypedArray%.prototype.fill (clause 23.2.3.9): the value is converted once, before the range.
function builtin_typed_array_fill(thisv, newTarget, callee, data, args, value, start, end) {
  const len = %Routine("typed_array_validate", thisv);
  const element = %Routine("typed_array_element_value", thisv, value);
  const first = %Routine("relative_index", start, len);
  const final = end === undefined ? len : %Routine("relative_index", end, len);
  const now = %Routine("typed_array_validate", thisv);
  %typedarray_fill(thisv, first, final < now ? final : now, element);
  return thisv;
}

// %TypedArray%.prototype.includes and indexOf (clauses 23.2.3.16 and 23.2.3.17; `data` 0 and 1). An index that the length
// had and has no more reads as undefined, which `includes` finds and `indexOf` passes over.
function builtin_typed_array_search(thisv, newTarget, callee, data, args, searchElement, fromIndex) {
  const len = %Routine("typed_array_validate", thisv);
  if (len === 0) {
    return data === 0 ? false : -1;
  }
  const k = %Routine("relative_index", fromIndex, len);
  if (data === 0) {
    if (searchElement === undefined) {
      const now = %typedarray_length(thisv);
      return k < len && now < len;
    }
    return %typedarray_search(thisv, searchElement, k, len, 0) >= 0;
  }
  return %typedarray_search(thisv, searchElement, k, len, 1);
}

// %TypedArray%.prototype.lastIndexOf (clause 23.2.3.20). It asks whether fromIndex is there, not whether it is undefined.
function builtin_typed_array_last_index_of(thisv, newTarget, callee, data, args, searchElement, fromIndex) {
  const len = %Routine("typed_array_validate", thisv);
  if (len === 0) {
    return -1;
  }
  let k = len - 1;
  if (%Ordinary("ListLength", args) > 1) {
    const n = %math_trunc(+fromIndex);
    k = n < 0 ? len + n : n < len ? n : n >= len ? len - 1 : 0; // NaN is 0
  }
  return k < 0 ? -1 : %typedarray_search(thisv, searchElement, 0, k + 1, 2);
}

// %TypedArray%.prototype.join (clause 23.2.3.18): elements that the separator's conversion took away are empty strings.
function builtin_typed_array_join(thisv, newTarget, callee, data, args, separator) {
  const len = %Routine("typed_array_validate", thisv);
  const sep = separator === undefined ? "," : `${separator}`;
  const now = %typedarray_length(thisv);
  const width = sep.length;
  const cap = %string_units_cap();
  if ((len - 1) * width > cap) {
    %Throw("STRING_LENGTH");
  }
  const count = now < 0 ? 0 : now < len ? now : len;
  const parts = [];
  let units = (len - 1) * width;
  for (let k = 0; k < count; k++) {
    const S = `${thisv[k]}`;
    %CreateDataPropertyOrThrow(parts, k, S);
    units = units + S.length;
    if (units > cap) {
      %Throw("STRING_LENGTH");
    }
  }
  if (count < len) {
    %CreateDataPropertyOrThrow(parts, count, len - count); // so many empty ones
  }
  return %array_join_copy(parts, sep);
}

// %TypedArray%.prototype.reverse (clause 23.2.3.25).
function builtin_typed_array_reverse(thisv) {
  %Routine("typed_array_validate", thisv);
  %typedarray_reverse(thisv);
  return thisv;
}

// %TypedArray%.prototype.set (clause 23.2.3.26).
function builtin_typed_array_set(thisv, newTarget, callee, data, args, source, offset) {
  if (%typedarray_kind(thisv) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const targetOffset = %math_trunc(+offset);
  if (targetOffset < 0) {
    %Throw("TYPED_ARRAY_OFFSET");
  }
  const at = targetOffset > 0 ? targetOffset : 0;
  const targetLength = %Routine("typed_array_validate", thisv);
  if (%typedarray_kind(source) !== undefined) {
    // SetTypedArrayFromTypedArray (clause 23.2.3.26.1).
    const count = %Routine("typed_array_validate", source);
    if (count + at > targetLength) {
      %Throw("TYPED_ARRAY_OFFSET");
    }
    if (%typedarray_is_big(thisv) !== %typedarray_is_big(source)) {
      %Throw("TYPED_ARRAY_CONTENT");
    }
    %typedarray_convert(thisv, at, source, 0, count, 0);
    return undefined;
  }
  // SetTypedArrayFromArrayLike (clause 23.2.3.26.2).
  const src = %ToObject(source);
  const srcLength = %ToLength(src.length);
  if (srcLength + at > targetLength) {
    %Throw("TYPED_ARRAY_OFFSET");
  }
  for (let k = 0; k < srcLength; k++) {
    thisv[at + k] = src[k];
  }
}

// %TypedArray%.prototype.slice (clause 23.2.3.27). A species may answer a view of the same buffer: the bytes, or the elements
// of two types, are then copied upward one by one, each read seeing the writes before it.
function builtin_typed_array_slice(thisv, newTarget, callee, data, args, start, end) {
  const len = %Routine("typed_array_validate", thisv);
  const first = %Routine("relative_index", start, len);
  let final = end === undefined ? len : %Routine("relative_index", end, len);
  const count = final > first ? final - first : 0;
  const A = %Routine("typed_array_species_create", thisv, count);
  if (count > 0) {
    const now = %Routine("typed_array_validate", thisv);
    final = final < now ? final : now;
    if (final > first) {
      %typedarray_convert(A, 0, thisv, first, final - first, 1);
    }
  }
  return A;
}

// The elements of a typed array sorted by a comparator (clause 23.2.4.7), in `target`.
function _routine_typed_array_sort_into(target, source, len, comparator) {
  const items = [];
  for (let k = 0; k < len; k++) {
    %CreateDataPropertyOrThrow(items, k, source[k]);
  }
  %Routine("merge_sort", items, len, comparator);
  for (let k = 0; k < len; k++) {
    target[k] = items[k];
  }
  return target;
}

// %TypedArray%.prototype.sort (clause 23.2.3.29).
function builtin_typed_array_sort(thisv, newTarget, callee, data, args, comparator) {
  if (comparator !== undefined && typeof comparator !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const len = %Routine("typed_array_validate", thisv);
  if (comparator === undefined) {
    %typedarray_sort(thisv);
    return thisv;
  }
  return len < 2 ? thisv : %Routine("typed_array_sort_into", thisv, thisv, len, comparator);
}

// %TypedArray%.prototype.subarray (clause 23.2.3.30). The view may be out of bounds: the constructor looks. The offset is the
// one the view was made with, and a view that follows its buffer gives one that does when no end is asked for.
function builtin_typed_array_subarray(thisv, newTarget, callee, data, args, start, end) {
  const kind = %typedarray_kind(thisv);
  if (kind === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const buffer = %typedarray_get_buffer(thisv);
  const now = %typedarray_length(thisv);
  const len = now < 0 ? 0 : now;
  const first = %Routine("relative_index", start, len);
  const tracks = end === undefined && %typedarray_tracks(thisv);
  let length;
  if (!tracks) {
    const final = end === undefined ? len : %Routine("relative_index", end, len);
    length = final > first ? final - first : 0;
  }
  const byteOffset = %typedarray_offset(thisv) + first * %typedarray_width(kind);
  if (%buffer_species(thisv) !== undefined) {
    return %Routine("typed_array_of_buffer", kind, buffer, byteOffset, length, %typedarray_intrinsic(kind, true));
  }
  const C = %Routine("species_constructor", thisv, %typedarray_intrinsic(kind, false));
  const made = tracks ? %Construct(C, [buffer, byteOffset], C) : %Construct(C, [buffer, byteOffset, length], C);
  %Routine("typed_array_validate", made);
  if (%typedarray_is_big(made) !== %typedarray_is_big(thisv)) {
    %Throw("TYPED_ARRAY_CONTENT");
  }
  return made;
}

// A new typed array of O's element type with the first `count` elements of O, and `len` in all (TypedArrayCreateSameType,
// clause 23.2.4.3).
function _routine_typed_array_copy(O, len, count) {
  const kind = %typedarray_kind(O);
  const A = %Routine("typed_array_allocate", kind, len, %typedarray_intrinsic(kind, true));
  %typedarray_convert(A, 0, O, 0, count, 0);
  return A;
}

// %TypedArray%.prototype.toReversed (clause 23.2.3.32).
function builtin_typed_array_to_reversed(thisv) {
  const len = %Routine("typed_array_validate", thisv);
  const A = %Routine("typed_array_copy", thisv, len, len);
  %typedarray_reverse(A);
  return A;
}

// %TypedArray%.prototype.toSorted (clause 23.2.3.33).
function builtin_typed_array_to_sorted(thisv, newTarget, callee, data, args, comparator) {
  if (comparator !== undefined && typeof comparator !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const len = %Routine("typed_array_validate", thisv);
  const A = %Routine("typed_array_copy", thisv, len, len);
  if (comparator === undefined) {
    %typedarray_sort(A);
    return A;
  }
  return len < 2 ? A : %Routine("typed_array_sort_into", A, thisv, len, comparator);
}

// %TypedArray%.prototype.with (clause 23.2.3.36). The index is looked at again after the value's conversion. An element that
// the conversion took away reads as undefined, which is no BigInt: the error of its conversion goes to the caller, as in
// every engine, and as the text has it after the 17th edition (tc39/ecma262 pull request 3979).
function builtin_typed_array_with(thisv, newTarget, callee, data, args, index, value) {
  const len = %Routine("typed_array_validate", thisv);
  const relative = %math_trunc(+index);
  const actualIndex = relative >= 0 ? relative : relative < 0 ? len + relative : 0;
  const element = %Routine("typed_array_element_value", thisv, value);
  const now = %typedarray_length(thisv);
  if (actualIndex < 0 || actualIndex >= now) {
    %Throw("INDEX_OUT_OF_RANGE");
  }
  const A = %Routine("typed_array_copy", thisv, len, now < len ? now : len);
  for (let k = now; k < len; k++) {
    A[k] = undefined;
  }
  A[actualIndex] = element;
  return A;
}

// The methods with a callback. The length is the one before the first call: an element that is gone by its turn reads as
// undefined, and one that a growth adds is not visited.

// %TypedArray%.prototype.some and every (clauses 23.2.3.28 and 23.2.3.8; `data` 0 and 1).
function builtin_typed_array_some(thisv, newTarget, callee, data, args, callback, thisArg) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  for (let k = 0; k < len; k++) {
    if (%Call(callback, thisArg, thisv[k], k, thisv)) {
      if (data === 0) {
        return true;
      }
    } else if (data === 1) {
      return false;
    }
  }
  return data === 1;
}

// %TypedArray%.prototype.find, findIndex, findLast and findLastIndex (clauses 23.2.3.11 to 23.2.3.14; `data` 0 to 3).
function builtin_typed_array_find(thisv, newTarget, callee, data, args, predicate, thisArg) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof predicate !== "function") {
    %Throw("NOT_CALLABLE");
  }
  for (let i = 0; i < len; i++) {
    const k = data < 2 ? i : len - 1 - i;
    const kValue = thisv[k];
    if (%Call(predicate, thisArg, kValue, k, thisv)) {
      return data === 0 || data === 2 ? kValue : k;
    }
  }
  return data === 0 || data === 2 ? undefined : -1;
}

// %TypedArray%.prototype.forEach (clause 23.2.3.15).
function builtin_typed_array_for_each(thisv, newTarget, callee, data, args, callback, thisArg) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  for (let k = 0; k < len; k++) {
    %Call(callback, thisArg, thisv[k], k, thisv);
  }
}

// %TypedArray%.prototype.reduce and reduceRight (clauses 23.2.3.23 and 23.2.3.24; `data` 0 and 1).
function builtin_typed_array_reduce(thisv, newTarget, callee, data, args, callback, initialValue) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  let accumulator = initialValue;
  let i = 0;
  if (%Ordinary("ListLength", args) < 2) {
    if (len === 0) {
      %Throw("REDUCE_OF_EMPTY_ARRAY");
    }
    accumulator = thisv[data === 0 ? 0 : len - 1];
    i = 1;
  }
  for (; i < len; i++) {
    const k = data === 0 ? i : len - 1 - i;
    accumulator = %Call(callback, undefined, accumulator, thisv[k], k, thisv);
  }
  return accumulator;
}

// %TypedArray%.prototype.map (clause 23.2.3.22): the result is made before the first call.
function builtin_typed_array_map(thisv, newTarget, callee, data, args, callback, thisArg) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const A = %Routine("typed_array_species_create", thisv, len);
  for (let k = 0; k < len; k++) {
    A[k] = %Call(callback, thisArg, thisv[k], k, thisv);
  }
  return A;
}

// %TypedArray%.prototype.filter (clause 23.2.3.10): the result is made after the last call, of the number kept.
function builtin_typed_array_filter(thisv, newTarget, callee, data, args, callback, thisArg) {
  const len = %Routine("typed_array_validate", thisv);
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const kept = [];
  let captured = 0;
  for (let k = 0; k < len; k++) {
    const kValue = thisv[k];
    if (%Call(callback, thisArg, kValue, k, thisv)) {
      %CreateDataPropertyOrThrow(kept, captured, kValue);
      captured = captured + 1;
    }
  }
  const A = %Routine("typed_array_species_create", thisv, captured);
  for (let n = 0; n < captured; n++) {
    A[n] = kept[n];
  }
  return A;
}

// %TypedArray%.prototype.toLocaleString (clause 23.2.3.31): the text of Array.prototype.toLocaleString, with the array's own
// length. An element that is gone is an empty string.
function builtin_typed_array_to_locale_string(thisv) {
  const len = %Routine("typed_array_validate", thisv);
  const cap = %string_units_cap();
  if (len - 1 > cap) {
    %Throw("STRING_LENGTH");
  }
  const parts = [];
  let units = len - 1;
  for (let k = 0; k < len; k++) {
    const element = thisv[k];
    let S = "";
    if (element !== undefined) {
      const f = element.toLocaleString;
      if (typeof f !== "function") {
        %Throw("NOT_CALLABLE");
      }
      S = `${%Call(f, element)}`;
      units = units + S.length;
      if (units > cap) {
        %Throw("STRING_LENGTH");
      }
    }
    %CreateDataPropertyOrThrow(parts, k, S);
  }
  return %array_join_copy(parts, ",");
}

// %TypedArray%.prototype.values, keys and entries (clauses 23.2.3.35, 23.2.3.19 and 23.2.3.7; `data` as an array's).
function builtin_typed_array_values(thisv, newTarget, callee, data) {
  %Routine("typed_array_validate", thisv);
  return %Routine("array_iterator", thisv, data + 3);
}

// ---- Uint8Array in base64 and hexadecimal (clause 23.3) --------------------------------------------------------------
//
// The options are read here, and may run script, before a kernel measures the view. The kernels work in increments.

// ValidateUint8Array (clause 23.3.3.1), which asks nothing of the buffer.
function _routine_uint8_array_validate(O) {
  if (%typedarray_kind(O) !== 1) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
}

// GetOptionsObject (clause 7.3.36) and the option `alphabet`: whether it is base64url.
function _routine_base64_url(options) {
  if (options === undefined) {
    return false;
  }
  if ((typeof options !== "object" || options === null) && typeof options !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const alphabet = options.alphabet;
  if (alphabet === undefined || alphabet === "base64") {
    return false;
  }
  if (alphabet !== "base64url") {
    %Throw("CODEC_OPTION");
  }
  return true;
}

// The option `lastChunkHandling`, read after it, as the kernel's number.
function _routine_base64_last_chunk(options) {
  const handling = options === undefined ? undefined : options.lastChunkHandling;
  if (handling === undefined || handling === "loose") {
    return 0;
  }
  if (handling === "strict") {
    return 1;
  }
  if (handling !== "stop-before-partial") {
    %Throw("CODEC_OPTION");
  }
  return 2;
}

// A Uint8Array of this realm over a buffer no script has seen.
function _routine_uint8_array_over(buffer) {
  return %typedarray_create(1, buffer, 0, %buffer_length(buffer), %Get("%Uint8Array.prototype%"));
}

// The { read, written } of the methods that write in a view.
function _routine_codec_counts(counts) {
  return { read: %Ordinary("ListGet", counts, 0), written: %Ordinary("ListGet", counts, 1) };
}

// Uint8Array.fromBase64 (clause 23.3.1.1), which has no use for its receiver.
function builtin_uint8_array_from_base64(thisv, newTarget, callee, data, args, string, options) {
  if (typeof string !== "string") {
    %Throw("CODEC_STRING");
  }
  const url = %Routine("base64_url", options);
  const last = %Routine("base64_last_chunk", options);
  return %Routine("uint8_array_over", %uint8array_from_base64(string, url, last, undefined, %Get("%ArrayBuffer.prototype%"), undefined));
}

// Uint8Array.fromHex (clause 23.3.1.2).
function builtin_uint8_array_from_hex(thisv, newTarget, callee, data, args, string) {
  if (typeof string !== "string") {
    %Throw("CODEC_STRING");
  }
  return %Routine("uint8_array_over", %uint8array_from_hex(string, undefined, %Get("%ArrayBuffer.prototype%"), undefined));
}

// Uint8Array.prototype.setFromBase64 (clause 23.3.2.1).
function builtin_uint8_array_set_from_base64(thisv, newTarget, callee, data, args, string, options) {
  %Routine("uint8_array_validate", thisv);
  if (typeof string !== "string") {
    %Throw("CODEC_STRING");
  }
  const url = %Routine("base64_url", options);
  const last = %Routine("base64_last_chunk", options);
  return %Routine("codec_counts", %uint8array_from_base64(string, url, last, thisv, undefined, undefined));
}

// Uint8Array.prototype.setFromHex (clause 23.3.2.2).
function builtin_uint8_array_set_from_hex(thisv, newTarget, callee, data, args, string) {
  %Routine("uint8_array_validate", thisv);
  if (typeof string !== "string") {
    %Throw("CODEC_STRING");
  }
  return %Routine("codec_counts", %uint8array_from_hex(string, thisv, undefined, undefined));
}

// Uint8Array.prototype.toBase64 (clause 23.3.2.3).
function builtin_uint8_array_to_base64(thisv, newTarget, callee, data, args, options) {
  %Routine("uint8_array_validate", thisv);
  const url = %Routine("base64_url", options);
  const omit = options === undefined ? false : !!options.omitPadding;
  return %uint8array_to_base64(thisv, url, omit, undefined);
}

// Uint8Array.prototype.toHex (clause 23.3.2.4).
function builtin_uint8_array_to_hex(thisv) {
  %Routine("uint8_array_validate", thisv);
  return %uint8array_to_hex(thisv, undefined);
}

// ---- DataView (clause 25.3) ------------------------------------------------------------------------------------------

// The constructor (clause 25.3.2.1). The buffer is measured again after the prototype is read.
function builtin_data_view(thisv, newTarget, callee, data, args, buffer, byteOffset, byteLength) {
  if (newTarget === undefined) {
    %Throw("BUFFER_REQUIRES_NEW");
  }
  if (%buffer_length(buffer) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const offset = %Routine("to_index", byteOffset);
  let bytes = %buffer_length(buffer);
  if (bytes < 0) {
    %Throw("BUFFER_DETACHED");
  }
  if (offset > bytes) {
    %Throw("VIEW_START");
  }
  let length;
  if (byteLength !== undefined) {
    length = %Routine("to_index", byteLength);
    if (offset + length > bytes) {
      %Throw("VIEW_LENGTH");
    }
  } else if (%buffer_max_length(buffer) === undefined) {
    length = bytes - offset;
  }
  const proto = %Routine("proto_from_ctor", newTarget, %Get("%DataView.prototype%"));
  bytes = %buffer_length(buffer);
  if (bytes < 0) {
    %Throw("BUFFER_DETACHED");
  }
  if (offset > bytes) {
    %Throw("VIEW_START");
  }
  if (length !== undefined && offset + length > bytes) {
    %Throw("VIEW_LENGTH");
  }
  return %dataview_create(buffer, offset, length, proto);
}

// GetViewValue and SetViewValue (clauses 25.3.1.6 and 25.3.1.7) after the conversions: the view is measured, and the index
// looked at.
function _routine_data_view_check(view, index, kind) {
  const bytes = %dataview_length(view);
  if (bytes < 0) {
    %Throw("VIEW_OUT_OF_BOUNDS");
  }
  if (index + %typedarray_width(kind) > bytes) {
    %Throw("VIEW_INDEX");
  }
}

// DataView.prototype.getInt8 and its like (clause 25.3.4). `data` is the element type.
function builtin_data_view_get(thisv, newTarget, callee, data, args, byteOffset, littleEndian) {
  if (%dataview_length(thisv) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const index = %Routine("to_index", byteOffset);
  %Routine("data_view_check", thisv, index, data);
  return %dataview_get(thisv, index, !!littleEndian, data);
}

// DataView.prototype.setInt8 and its like, of a Number.
function builtin_data_view_set(thisv, newTarget, callee, data, args, byteOffset, value, littleEndian) {
  if (%dataview_length(thisv) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const index = %Routine("to_index", byteOffset);
  const number = +value;
  %Routine("data_view_check", thisv, index, data);
  %dataview_set(thisv, index, number, !!littleEndian, data);
}

// DataView.prototype.setBigInt64 and setBigUint64.
function builtin_data_view_set_big(thisv, newTarget, callee, data, args, byteOffset, value, littleEndian) {
  if (%dataview_length(thisv) === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  const index = %Routine("to_index", byteOffset);
  const number = %Routine("to_bigint", value);
  %Routine("data_view_check", thisv, index, data);
  %dataview_set(thisv, index, number, !!littleEndian, data);
}

// ---- Map, Set, WeakMap and WeakSet (clauses 24.1 to 24.4) -------------------------------------------------------
//
// The kernels name them by a number: 0 a Map, 1 a Set, 2 a WeakMap, 3 a WeakSet.

// The constructors (clauses 24.1.1.1, 24.2.2.1, 24.3.1.1 and 24.4.1.1), with AddEntriesFromIterable (clause 24.1.1.2); `data` is the number. An
// adder that is the built-in one is not called: its kernel runs, which no program can tell. With such an adder a collection
// of the same kind that nothing has changed the iteration of is copied whole.
function builtin_collection(thisv, newTarget, callee, data, args, iterable) {
  if (newTarget === undefined) {
    %Throw("COLLECTION_REQUIRES_NEW");
  }
  const fallback = data === 0 ? %Get("%Map.prototype%") : data === 1 ? %Get("%Set.prototype%")
      : data === 2 ? %Get("%WeakMap.prototype%") : %Get("%WeakSet.prototype%");
  const pairs = data === 0 || data === 2;
  const made = %collection_create(%Routine("proto_from_ctor", newTarget, fallback), data);
  if (iterable === undefined || iterable === null) {
    return made;
  }
  const adder = pairs ? made.set : made.add;
  if (typeof adder !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const plain = %collection_adder(adder, data);
  if (plain && data < 2 && %collection_intact(iterable, data) && %collection_copy(made, iterable, data)) {
    return made;
  }
  const record = %Routine("get_iterator", iterable);
  const iterator = %Ordinary("ListGet", record, 0);
  const next = %Ordinary("ListGet", record, 1);
  for (;;) {
    const result = %Call(next, iterator);
    if ((typeof result !== "object" || result === null) && typeof result !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (result.done) {
      return made;
    }
    const item = result.value;
    try {
      if (!pairs) {
        if (plain && data === 1) {
          %set_add(made, item);
        } else if (plain) {
          %weakset_add(made, item);
        } else {
          %Call(adder, made, item);
        }
      } else {
        if (item === null || (typeof item !== "object" && typeof item !== "function")) {
          %Throw("NOT_AN_OBJECT");
        }
        const key = item[0];
        const value = item[1];
        if (plain && data === 0) {
          %map_set(made, key, value);
        } else if (plain) {
          %weakmap_set(made, key, value);
        } else {
          %Call(adder, made, key, value);
        }
      }
    } catch (error) {
      %Routine("iterator_close", iterator, true);
      throw error;
    }
  }
}

// keys, values and entries (CreateMapIterator, clause 24.1.5.1, and CreateSetIterator, clause 24.2.6.1): `data` is what is given
// of an entry (0 its key, 1 its value, 2 both), and 4 more for a Set. next is a kernel.
function builtin_collection_iterator(thisv, newTarget, callee, data) {
  const which = data < 4 ? 0 : 1;
  const cursor = %cursor_open(thisv, which, data < 4 ? data : data - 4);
  const iterator = {};
  %InternalMethod("SetPrototypeOf", iterator, which === 0 ? %Get("%MapIteratorPrototype%") : %Get("%SetIteratorPrototype%"));
  if (which === 0) {
    %SetSlot(iterator, 7, 38, cursor);
  } else {
    %SetSlot(iterator, 7, 39, cursor);
  }
  return iterator;
}

// forEach (clauses 24.1.3.5 and 24.2.4.7): a walk's cursor holds the key in its word 6 and the value in its word 7.
function builtin_collection_for_each(thisv, newTarget, callee, data, args, callback, thisArg) {
  if (data === 0) {
    %map_get_size(thisv); // RequireInternalSlot
  } else {
    %set_get_size(thisv);
  }
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const cursor = %cursor_open(thisv, data, 3);
  while (%cursor_next(cursor)) {
    %Call(callback, thisArg, %Ordinary("ListGet", cursor, 7), %Ordinary("ListGet", cursor, 6), thisv);
  }
  return undefined;
}

// Map.prototype.getOrInsertComputed (clause 24.1.3.8). The callback is given the key as the Map would hold it. What it did to the
// Map stands, but for the key's own value.
function builtin_map_get_or_insert_computed(thisv, newTarget, callee, data, args, key, callback) {
  const found = %map_has(thisv, key); // RequireInternalSlot
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  if (found) {
    return %map_get(thisv, key);
  }
  const value = %Call(callback, undefined, key === 0 ? 0 : key);
  %map_set(thisv, key, value);
  return value;
}

// GetSetRecord (clause 24.2.1.2) of the other operand of a set method, after the receiver is seen to be a Set: the object, its
// size, its has and its keys.
function _routine_set_record(thisv, other) {
  %set_get_size(thisv); // RequireInternalSlot
  if (other === null || (typeof other !== "object" && typeof other !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const size = +other.size;
  if (size !== size) {
    %Throw("SET_LIKE_SIZE");
  }
  if (size <= -1) {
    %Throw("SET_LIKE_NEGATIVE");
  }
  const has = other.has;
  if (typeof has !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const keys = other.keys;
  if (typeof keys !== "function") {
    %Throw("NOT_CALLABLE");
  }
  return [other, size === 1 / 0 ? size : size - (size % 1), has, keys];
}

// The set methods (clauses 24.2.4.5, 24.2.4.9 to 24.2.4.12, 24.2.4.15 and 24.2.4.16); `data`: 0 union, 1 intersection,
// 2 difference, 3 symmetricDifference, 4 isSubsetOf, 5 isSupersetOf, 6 isDisjointFrom. Each asks the other's `has` about every
// element of one set, or walks the other's `keys`. That set is the receiver itself, which a `has` may change under the
// walk, and for difference a copy. A result is a Set of the running realm: no species is read.
function builtin_set_method(thisv, newTarget, callee, data, args, value) {
  const record = %Routine("set_record", thisv, value);
  const other = record[0];
  const size = %set_get_size(thisv);
  if (data === 4 ? size > record[1] : data === 5 && size < record[1]) {
    return false;
  }
  let result;
  if (data === 1 || data === 2) {
    result = %collection_create(%Get("%Set.prototype%"), 1);
    if (data === 2) {
      %collection_copy(result, thisv, 1);
    }
  }
  if (data === 4 || ((data === 1 || data === 2 || data === 6) && size <= record[1])) {
    const has = record[2];
    const cursor = %cursor_open(data === 2 ? result : thisv, 1, 3);
    while (%cursor_next(cursor)) {
      const element = %Ordinary("ListGet", cursor, 6);
      const inOther = %Call(has, other, element);
      if (data === 4) {
        if (!inOther) {
          return false;
        }
      } else if (inOther) {
        if (data === 6) {
          return false;
        }
        if (data === 1) {
          %set_add(result, element);
        } else {
          %set_delete(result, element);
        }
      }
    }
    return data < 4 ? result : true;
  }
  const iterator = %Call(record[3], other);
  if ((typeof iterator !== "object" || iterator === null) && typeof iterator !== "function") {
    %Throw("NOT_AN_OBJECT");
  }
  const next = iterator.next;
  if (data === 0 || data === 3) {
    result = %collection_create(%Get("%Set.prototype%"), 1);
    %collection_copy(result, thisv, 1);
  }
  for (;;) {
    const step = %Call(next, iterator);
    if ((typeof step !== "object" || step === null) && typeof step !== "function") {
      %Throw("ITERATOR_RESULT_NOT_OBJECT");
    }
    if (step.done) {
      return data < 4 ? result : true;
    }
    const element = step.value;
    if (data === 0) {
      %set_add(result, element);
    } else if (data === 2) {
      %set_delete(result, element);
    } else {
      const here = %set_has(thisv, element);
      if (data >= 5) {
        if (here === (data === 6)) {
          %Routine("iterator_close", iterator, 0);
          return false;
        }
      } else if (data === 1) {
        if (here) {
          %set_add(result, element);
        }
      } else if (here) {
        %set_delete(result, element);
      } else {
        %set_add(result, element);
      }
    }
  }
}

// WeakMap.prototype.getOrInsertComputed (clause 24.3.3.5): the key is looked at before the callback.
function builtin_weak_map_get_or_insert_computed(thisv, newTarget, callee, data, args, key, callback) {
  const found = %weakmap_has(thisv, key); // RequireInternalSlot
  if (!found && !%can_be_held_weakly(key)) {
    %Throw("NOT_HELD_WEAKLY");
  }
  if (typeof callback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  if (found) {
    return %weakmap_get(thisv, key);
  }
  const value = %Call(callback, undefined, key);
  %weakmap_set(thisv, key, value);
  return value;
}

// WeakRef (clause 26.1.1.1).
function builtin_weak_ref(thisv, newTarget, callee, data, args, target) {
  if (newTarget === undefined) {
    %Throw("COLLECTION_REQUIRES_NEW");
  }
  if (!%can_be_held_weakly(target)) {
    %Throw("NOT_HELD_WEAKLY");
  }
  return %weakref_create(%Routine("proto_from_ctor", newTarget, %Get("%WeakRef.prototype%")), target);
}

// FinalizationRegistry (clause 26.2.1.1). The function of its cleanup job is made here, with [[CleanupCallback]] and what
// HostMakeJobCallback answers for it, so a job that is due needs little memory.
function builtin_finalization_registry(thisv, newTarget, callee, data, args, cleanupCallback) {
  if (newTarget === undefined) {
    %Throw("COLLECTION_REQUIRES_NEW");
  }
  if (typeof cleanupCallback !== "function") {
    %Throw("NOT_CALLABLE");
  }
  const proto = %Routine("proto_from_ctor", newTarget, %Get("%FinalizationRegistry.prototype%"));
  const host = %CallHook(0, cleanupCallback);
  const realm = %CurrentRealm();
  return %finreg_create(proto,
      %hidden_function("builtin_finalization_cleanup", cleanupCallback, host, undefined, realm), realm);
}

// CleanupFinalizationRegistry (clause 9.13): the callback for each record whose target has died, the oldest first. One
// that throws ends the job; what is left is found by the next one.
function builtin_finalization_cleanup(thisv, newTarget, callee, data, args, registry) {
  const callback = %GetSlot(callee, 7, 33);
  const host = %GetSlot(callee, 7, 34);
  for (;;) {
    const held = %finreg_take(registry, callee);
    if (held === callee) {
      return undefined;
    }
    %CallHook(1, host);
    try {
      %Call(callback, undefined, held);
    } finally {
      %CallHook(2, host);
    }
  }
}

// ---- JSON (clause 25.5) ----------------------------------------------------------------------------------------

// JSON.parse (clause 25.5.2). The text is read by a kernel, in parts. With a reviver it answers a record: the value and, for a
// primitive, where its source text begins and ends; for an array the records of its elements, in an array without a prototype; for another
// object those of its properties, by name, in an object without one. Nothing runs between the reading and the first call of the
// reviver, so the records are the snapshot of CreateJSONParseRecord (clause 25.5.2.3).
function builtin_json_parse(thisv, newTarget, callee, data, args, text, reviver) {
  const source = typeof text === "string" ? text : `${text}`;
  if (typeof reviver !== "function") {
    return %json_parse(source, false, undefined);
  }
  const record = %json_parse(source, true, undefined);
  return %Routine("json_internalize", { "": record[0] }, "", reviver, record, source);
}

// EnumerableOwnProperties with the kind key (clause 7.3.24), a list of Strings in an array of the realm's.
function _routine_enumerable_names(O) {
  const keys = %OwnKeys(O);
  const n = %Ordinary("ListLength", keys);
  const names = [];
  let count = 0;
  for (let i = 0; i < n; i++) {
    const k = %Ordinary("ListGet", keys, i);
    if (typeof k !== "symbol") {
      const desc = %InternalMethod("GetOwnProperty", O, k);
      if (desc !== undefined && desc.enumerable) {
        %CreateDataPropertyOrThrow(names, count, typeof k === "number" ? `${k}` : k);
        count = count + 1;
      }
    }
  }
  return names;
}

// InternalizeJSONProperty (clause 25.5.2.4). `record` is undefined for a value the text has no part for. A name the text has not is no
// property of the records, whose prototypes are null.
function _routine_json_internalize(holder, name, reviver, record, source) {
  const val = holder[name];
  const context = {};
  let records;
  if (record !== undefined && %object_is(record[0], val)) {
    if (record.length === 3) {
      %CreateDataPropertyOrThrow(context, "source", %string_substring(source, record[1], record[2]));
    } else {
      records = record[1];
    }
  }
  if (val !== null && (typeof val === "object" || typeof val === "function")) {
    if (%IsArray(val)) {
      const len = %ToLength(val.length);
      const known = records === undefined ? 0 : records.length;
      for (let i = 0; i < len; i++) {
        const element = %Routine("json_internalize", val, `${i}`, reviver, i < known ? records[i] : undefined, source);
        const key = %ToPropertyKey(i);
        if (element === undefined) {
          %InternalMethod("Delete", val, key);
        } else {
          %InternalMethod("DefineOwnProperty", val, key, %Ordinary("Descriptor", element, undefined, undefined, 127));
        }
      }
    } else {
      const keys = %Routine("enumerable_names", val);
      const n = keys.length;
      for (let i = 0; i < n; i++) {
        const P = keys[i];
        const element = %Routine("json_internalize", val, P, reviver, records === undefined ? undefined : records[P], source);
        const key = %ToPropertyKey(P);
        if (element === undefined) {
          %InternalMethod("Delete", val, key);
        } else {
          %InternalMethod("DefineOwnProperty", val, key, %Ordinary("Descriptor", element, undefined, undefined, 127));
        }
      }
    }
  }
  return %Call(reviver, holder, name, val, context);
}

// JSON.rawJSON (clause 25.5.3).
function builtin_json_raw_json(thisv, newTarget, callee, data, args, text) {
  const source = typeof text === "string" ? text : `${text}`;
  if (!%json_raw_text(source)) {
    %Throw("JSON_RAW_TEXT");
  }
  %json_parse(source, false, undefined);
  return %json_raw_create(source);
}

// JSON.stringify (clause 25.5.4). The text is one string that grows: a part is copied into it a constant number of times.
// `state` is [the replacer function, the names of the property list, the gap, how many objects are still to be written without asking for the
// plain text, how many that will be after the next time there is none]. The last two are not used with a replacer.
function builtin_json_stringify(thisv, newTarget, callee, data, args, value, replacer, space) {
  let call;
  let names;
  if (typeof replacer === "function") {
    call = replacer;
  } else if (replacer !== null && typeof replacer === "object" && %IsArray(replacer)) {
    names = [];
    const seen = %collection_create(%Get("%Set.prototype%"), 1);
    const len = %ToLength(replacer.length);
    for (let k = 0; k < len; k++) {
      const v = replacer[k];
      let item;
      if (typeof v === "string") {
        item = v;
      } else if (typeof v === "number") {
        item = `${v}`;
      } else if (v !== null && typeof v === "object") {
        const kind = %json_kind(v);
        if (kind === 1 || kind === 2) {
          item = `${v}`;
        }
      }
      if (item !== undefined && !%set_has(seen, item)) {
        %set_add(seen, item);
        %CreateDataPropertyOrThrow(names, names.length, item);
      }
    }
  }
  let gap = "";
  if (space !== null && typeof space === "object") {
    const kind = %json_kind(space);
    if (kind === 1) {
      space = +space;
    } else if (kind === 2) {
      space = `${space}`;
    }
  }
  if (typeof space === "number") {
    gap = space >= 1 ? %string_repeat(" ", space >= 10 ? 10 : space - (space % 1)) : "";
  } else if (typeof space === "string") {
    gap = space.length <= 10 ? space : %string_substring(space, 0, 10);
  }
  return %Routine("json_property", [call, names, gap, 0, 1], "", { "": value }, "", undefined);
}

// SerializeJSONProperty (clause 25.5.4.2): the text, or undefined. `key` is a String, or the Number of an array's index. `open` is the
// chain of the objects the holder is in, itself among them.
function _routine_json_property(state, key, holder, indent, open) {
  let value = holder[key];
  // The last is an object whose typeof is "undefined" (Annex B.3.6).
  if ((typeof value === "object" && value !== null) || typeof value === "function" || typeof value === "bigint" ||
      (typeof value === "undefined" && value !== undefined)) {
    const toJSON = value.toJSON;
    if (typeof toJSON === "function") {
      value = %Call(toJSON, value, `${key}`);
    }
  }
  if (state[0] !== undefined) {
    value = %Call(state[0], holder, `${key}`, value);
  }
  if (typeof value === "object" && value !== null) {
    const kind = %json_kind(value);
    if (kind === 1) {
      value = +value;
    } else if (kind === 2) {
      value = `${value}`;
    } else if (kind === 3) {
      value = %boolean_value_of(value);
    } else if (kind === 4) {
      value = %bigint_value_of(value);
    } else if (kind === 5) {
      return value.rawJSON;
    }
  }
  if (typeof value === "string") {
    return %json_quote(value);
  }
  if (typeof value === "number") {
    return value - value === 0 ? `${value}` : "null";
  }
  if (value === null) {
    return "null";
  }
  if (typeof value === "boolean") {
    return value ? "true" : "false";
  }
  if (typeof value === "bigint") {
    %Throw("JSON_BIGINT");
  }
  if (typeof value !== "object") {
    return undefined; // undefined, a symbol, a function, and the object whose typeof is "undefined", which is callable
  }
  if (state[0] === undefined && state[1] === undefined) {
    if (state[3] !== 0) {
      state[3] = state[3] - 1;
    } else {
      const text = %json_plain(value, indent, state[2]);
      if (text !== undefined) {
        state[4] = 1;
        return text;
      }
      state[3] = state[4];
      state[4] = state[4] === 64 ? 64 : state[4] * 2;
    }
  }
  if (%IsArray(value)) {
    return %Routine("json_array", state, value, indent, open);
  }
  return %Routine("json_object", state, value, indent, open);
}

// SerializeJSONObject (clause 25.5.4.5). A name is written once its value is known to be there.
function _routine_json_object(state, value, stepBack, outer) {
  const open = %json_enter(outer, value);
  if (open === undefined) {
    %Throw("JSON_CYCLIC");
  }
  const gap = state[2];
  const indent = gap === "" ? "" : stepBack + gap;
  const names = state[1] === undefined ? %Routine("enumerable_names", value) : state[1];
  const n = names.length;
  let text = "";
  for (let i = 0; i < n; i++) {
    const P = names[i];
    const part = %Routine("json_property", state, P, value, indent, open);
    if (part !== undefined) {
      if (gap === "") {
        text += text === "" ? "{" : ",";
        text += %json_quote(P);
        text += ":";
      } else {
        text += text === "" ? "{\n" : ",\n";
        text += indent;
        text += %json_quote(P);
        text += ": ";
      }
      text += part;
    }
  }
  if (text === "") {
    return "{}";
  }
  if (gap !== "") {
    text += "\n";
    text += stepBack;
  }
  return text + "}";
}

// SerializeJSONArray (clause 25.5.4.6).
function _routine_json_array(state, value, stepBack, outer) {
  const open = %json_enter(outer, value);
  if (open === undefined) {
    %Throw("JSON_CYCLIC");
  }
  const gap = state[2];
  const indent = gap === "" ? "" : stepBack + gap;
  const len = %ToLength(value.length);
  let text = "";
  for (let i = 0; i < len; i++) {
    const part = %Routine("json_property", state, i, value, indent, open);
    if (gap === "") {
      text += i === 0 ? "[" : ",";
    } else {
      text += i === 0 ? "[\n" : ",\n";
      text += indent;
    }
    text += part === undefined ? "null" : part;
  }
  if (len === 0) {
    return "[]";
  }
  if (gap !== "") {
    text += "\n";
    text += stepBack;
  }
  return text + "]";
}

// RegExpInitialize (clause 22.2.3.3) but for its last step, the store of `lastIndex`, which each caller does: the strings the pattern
// and the flags come to, their program, and the record that holds them, in place of the object's by one store. `from` is a RegExp
// object whose program may serve, or undefined. A refusal leaves the object as it was.
function _routine_regexp_initialize(rx, pattern, flags, from) {
  const P = pattern === undefined ? "" : `${pattern}`;
  const F = flags === undefined ? "" : `${flags}`;
  const program = %regexp_compile(P, F, from);
  %regexp_install(rx, P, F, program);
  rx.lastIndex = 0;
}

// RegExp(pattern, flags) (clause 22.2.4.1).
function builtin_regexp(thisv, newTarget, callee, data, args, pattern, flags) {
  const isRegExp = %Routine("is_regexp", pattern);
  let target = newTarget;
  if (newTarget === undefined) {
    target = callee;
    if (isRegExp && flags === undefined) {
      if (pattern.constructor === callee) {
        return pattern;
      }
    }
  }
  let P = pattern;
  let F = flags;
  let from = undefined;
  if (pattern !== null && (typeof pattern === "object" || typeof pattern === "function")) {
    const source = %regexp_original(pattern, 0);
    if (source !== undefined) {
      P = source;
      if (flags === undefined) {
        F = %regexp_original(pattern, 1);
      }
      from = pattern;
    } else if (isRegExp) {
      P = pattern.source;
      if (flags === undefined) {
        F = pattern.flags;
      }
    }
  }
  const proto = %Routine("proto_from_ctor", target, %Get("%RegExp.prototype%"));
  const O = %regexp_alloc(proto, target === %Get("%RegExp%"));
  %Routine("regexp_initialize", O, P, F, from);
  return O;
}

// RegExp.prototype.compile (clause B.2.4.1).
function builtin_regexp_compile(thisv, newTarget, callee, data, args, pattern, flags) {
  if (%regexp_original(thisv, 0) === undefined) {
    %Throw("NOT_A_REGEXP");
  }
  if (!%regexp_may_compile(thisv)) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  let P = pattern;
  let F = flags;
  let from = thisv;
  const source = %regexp_original(pattern, 0);
  if (source !== undefined) {
    if (flags !== undefined) {
      %Throw("REGEXP_COMPILE_FLAGS");
    }
    P = source;
    F = %regexp_original(pattern, 1);
    from = pattern;
  }
  %Routine("regexp_initialize", thisv, P, F, from);
  return thisv;
}

// get RegExp.prototype.source (clause 22.2.6.13).
function builtin_regexp_source(thisv) {
  const source = %regexp_source(thisv);
  if (source !== undefined) {
    return source;
  }
  if (thisv === %Get("%RegExp.prototype%")) {
    return "(?:)";
  }
  %Throw("NOT_A_REGEXP");
}

// The getters of the flags (RegExpHasFlag, clause 22.2.6.4.1): the row's data word is the flag's bit.
function builtin_regexp_has_flag(thisv, newTarget, callee, data) {
  const has = %regexp_flag(thisv, data);
  if (has !== undefined) {
    return has;
  }
  if (thisv === %Get("%RegExp.prototype%")) {
    return undefined;
  }
  %Throw("NOT_A_REGEXP");
}

// get RegExp.prototype.flags (clause 22.2.6.4): the flags as the getters give them, whatever the object is.
function builtin_regexp_flags(thisv) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  let result = "";
  if (thisv.hasIndices) {
    result += "d";
  }
  if (thisv.global) {
    result += "g";
  }
  if (thisv.ignoreCase) {
    result += "i";
  }
  if (thisv.multiline) {
    result += "m";
  }
  if (thisv.dotAll) {
    result += "s";
  }
  if (thisv.unicode) {
    result += "u";
  }
  if (thisv.unicodeSets) {
    result += "v";
  }
  if (thisv.sticky) {
    result += "y";
  }
  return result;
}

// RegExp.prototype.toString (clause 22.2.6.17).
function builtin_regexp_to_string(thisv) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const source = `${thisv.source}`;
  const flags = `${thisv.flags}`;
  return "/" + source + "/" + flags;
}

// RegExpBuiltinExec (clause 22.2.7.2).
function _routine_regexp_builtin_exec(R, S) {
  let lastIndex = %ToLength(R.lastIndex);
  const global = %regexp_flag(R, 2);
  const sticky = %regexp_flag(R, 128);
  if (!global && !sticky) {
    lastIndex = 0;
  }
  let match = null;
  if (lastIndex <= S.length) {
    match = %regexp_match(R, S, lastIndex, undefined);
  }
  if (match === null) {
    if (global || sticky) {
      R.lastIndex = 0;
    }
    return null;
  }
  if (global || sticky) {
    R.lastIndex = %regexp_end(match);
  }
  %regexp_matched(match);
  return %regexp_build_result(match);
}

// RegExpExec (clause 22.2.7.1): the object's `exec`, or the built-in one for a RegExp with none.
function _routine_regexp_exec(R, S) {
  const exec = R.exec;
  if (typeof exec === "function") {
    const result = %Call(exec, R, S);
    if (result !== null && typeof result !== "object" && typeof result !== "function") {
      %Throw("REGEXP_EXEC_RESULT");
    }
    return result;
  }
  if (%regexp_original(R, 0) === undefined) {
    %Throw("NOT_A_REGEXP");
  }
  return %Routine("regexp_builtin_exec", R, S);
}

// RegExp.prototype.exec (clause 22.2.6.2).
function builtin_regexp_exec(thisv, newTarget, callee, data, args, string) {
  if (%regexp_original(thisv, 0) === undefined) {
    %Throw("NOT_A_REGEXP");
  }
  return %Routine("regexp_builtin_exec", thisv, `${string}`);
}

// RegExp.prototype.test (clause 22.2.6.16).
function builtin_regexp_test(thisv, newTarget, callee, data, args, string) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  return %Routine("regexp_exec", thisv, S) !== null;
}

// RegExpCreate (clause 22.2.3.1).
function _routine_regexp_create(P, F) {
  const rx = %regexp_alloc(%Get("%RegExp.prototype%"), true);
  %Routine("regexp_initialize", rx, P, F, undefined);
  return rx;
}

// AdvanceStringIndex (clause 22.2.7.3).
function _routine_regexp_advance(S, index, unicode) {
  return unicode && index + 1 < S.length && %string_unit_at(S, index, 1) > 65535 ? index + 2 : index + 1;
}

// Whether the flags a `flags` getter answered name a mode where a character is a code point.
function _routine_regexp_full_unicode(flags) {
  return %string_search(flags, "u", 0, 0) >= 0 || %string_search(flags, "v", 0, 0) >= 0;
}

// The `lastIndex` of a RegExp moved past an empty match at it.
function _routine_regexp_skip_empty(rx, S, unicode) {
  const thisIndex = %ToLength(rx.lastIndex);
  rx.lastIndex = %Routine("regexp_advance", S, thisIndex, unicode);
}

// RegExp.prototype[@@match] (clause 22.2.6.8).
function builtin_regexp_symbol_match(thisv, newTarget, callee, data, args, string) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  if (%regexp_flag(thisv, 2) && %regexp_pristine(thisv, false)) {
    thisv.lastIndex = 0;
    return %regexp_match_all(thisv, S, 0, 0, undefined);
  }
  const flags = `${thisv.flags}`;
  if (%string_search(flags, "g", 0, 0) < 0) {
    return %Routine("regexp_exec", thisv, S);
  }
  const fullUnicode = %Routine("regexp_full_unicode", flags);
  thisv.lastIndex = 0;
  const A = [];
  let n = 0;
  for (;;) {
    const result = %Routine("regexp_exec", thisv, S);
    if (result === null) {
      return n === 0 ? null : A;
    }
    const matchStr = `${result[0]}`;
    %CreateDataPropertyOrThrow(A, n, matchStr);
    if (matchStr === "") {
      %Routine("regexp_skip_empty", thisv, S, fullUnicode);
    }
    n = n + 1;
  }
}

// RegExp.prototype[@@matchAll] (clause 22.2.6.9).
function builtin_regexp_symbol_match_all(thisv, newTarget, callee, data, args, string) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  const C = %Routine("species_constructor", thisv, %Get("%RegExp%"));
  const flags = `${thisv.flags}`;
  const matcher = new C(thisv, flags);
  matcher.lastIndex = %ToLength(thisv.lastIndex);
  const global = %string_search(flags, "g", 0, 0) >= 0;
  const fullUnicode = %Routine("regexp_full_unicode", flags);
  const iterator = {};
  %InternalMethod("SetPrototypeOf", iterator, %Get("%RegExpStringIteratorPrototype%"));
  %SetSlot(iterator, 7, 46, [matcher, S, global, fullUnicode, false]);
  return iterator;
}

// %RegExpStringIteratorPrototype%.next (clause 22.2.9.2.1).
function builtin_regexp_string_iterator_next(thisv) {
  const state = thisv !== null && typeof thisv === "object" ? %GetSlot(thisv, 7, 46) : undefined;
  if (state === undefined) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (state[4]) {
    return { value: undefined, done: true };
  }
  const match = %Routine("regexp_exec", state[0], state[1]);
  if (match === null) {
    state[4] = true;
    return { value: undefined, done: true };
  }
  if (state[2]) {
    if (`${match[0]}` === "") {
      %Routine("regexp_skip_empty", state[0], state[1], state[3]);
    }
  } else {
    state[4] = true;
  }
  return { value: match, done: false };
}

// GetSubstitution (clause 22.1.3.19.1), its pieces appended to `parts` from place `n`; the new count is answered. The captures are
// strings or undefined, and the named captures undefined or an object.
function _routine_regexp_substitution(parts, n, matched, str, position, captures, namedCaptures, template) {
  const length = template.length;
  const m = captures.length;
  let at = 0;
  while (at < length) {
    let dollar = %string_search(template, "$", at, 0);
    if (dollar < 0) {
      dollar = length;
    }
    if (dollar > at) {
      %CreateDataPropertyOrThrow(parts, n, %string_substring(template, at, dollar));
      n = n + 1;
    }
    if (dollar === length) {
      break;
    }
    const next = dollar + 1 < length ? %string_unit_at(template, dollar + 1, 3) : undefined;
    let used = 1;
    let piece = "$";
    if (next === "$") {
      used = 2;
    } else if (next === "&") {
      used = 2;
      piece = matched;
    } else if (next === "`") {
      used = 2;
      piece = %string_substring(str, 0, position);
    } else if (next === "'") {
      used = 2;
      const tail = position + matched.length;
      piece = tail >= str.length ? "" : %string_substring(str, tail, str.length);
    } else if (next !== undefined && next >= "0" && next <= "9") {
      let digits = 1;
      let index = +next;
      const second = dollar + 2 < length ? %string_unit_at(template, dollar + 2, 3) : undefined;
      if (second !== undefined && second >= "0" && second <= "9") {
        const two = index * 10 + +second;
        if (two >= 1 && two <= m) {
          digits = 2;
          index = two;
        }
      }
      if (index >= 1 && index <= m) {
        used = 1 + digits;
        const capture = captures[index - 1];
        piece = capture === undefined ? "" : capture;
      }
    } else if (next === "<" && namedCaptures !== undefined) {
      const close = %string_search(template, ">", dollar + 2, 0);
      if (close >= 0) {
        used = close + 1 - dollar;
        const capture = namedCaptures[%string_substring(template, dollar + 2, close)];
        piece = capture === undefined ? "" : `${capture}`;
      }
    }
    %CreateDataPropertyOrThrow(parts, n, piece);
    n = n + 1;
    at = dollar + used;
  }
  return n;
}

// RegExp.prototype[@@replace] (clause 22.2.6.11). Every result is collected before the first of them is used.
function builtin_regexp_symbol_replace(thisv, newTarget, callee, data, args, string, replaceValue) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  const lengthS = S.length;
  const functional = typeof replaceValue === "function";
  const template = functional ? undefined : `${replaceValue}`;
  // Every result is collected before the first of them is used, so for a pristine object the matches can all be found first.
  const whole = %regexp_flag(thisv, 2) && %regexp_pristine(thisv, false);
  let global = whole;
  let fullUnicode = false;
  if (!whole) {
    const flags = `${thisv.flags}`;
    global = %string_search(flags, "g", 0, 0) >= 0;
    if (global) {
      fullUnicode = %Routine("regexp_full_unicode", flags);
    }
  }
  if (global) {
    thisv.lastIndex = 0;
  }
  const results = [];
  let count = 0;
  if (whole) {
    const matches = %regexp_match_all(thisv, S, 1, 0, undefined);
    while (count < matches.length) {
      %CreateDataPropertyOrThrow(results, count, %regexp_build_result(matches[count]));
      count = count + 1;
    }
  }
  while (!whole) {
    const result = %Routine("regexp_exec", thisv, S);
    if (result === null) {
      break;
    }
    %CreateDataPropertyOrThrow(results, count, result);
    count = count + 1;
    if (!global) {
      break;
    }
    if (`${result[0]}` === "") {
      %Routine("regexp_skip_empty", thisv, S, fullUnicode);
    }
  }
  const parts = [];
  let n = 0;
  let nextSourcePosition = 0;
  let units = 0;
  const cap = %string_units_cap();
  for (let r = 0; r < count; r = r + 1) {
    const result = results[r];
    const resultLength = %ToLength(result.length);
    const nCaptures = resultLength > 1 ? resultLength - 1 : 0;
    const matched = `${result[0]}`;
    const place = +result.index;
    let position = place !== place ? 0 : %math_trunc(place);
    position = position > lengthS ? lengthS : position > 0 ? position : 0;
    const captures = [];
    for (let i = 1; i <= nCaptures; i = i + 1) {
      let capture = result[i];
      if (capture !== undefined) {
        capture = `${capture}`;
      }
      %CreateDataPropertyOrThrow(captures, i - 1, capture);
    }
    let namedCaptures = result.groups;
    // A match that begins before the last one ended gives nothing, though the function is still called and the template read.
    // Otherwise the text between the two goes before what this one gives.
    const keep = position >= nextSourcePosition;
    const kept = n;
    if (keep) {
      %CreateDataPropertyOrThrow(parts, n, %string_substring(S, nextSourcePosition, position));
      n = n + 1;
    }
    if (functional) {
      const list = [matched];
      for (let i = 0; i < nCaptures; i = i + 1) {
        %CreateDataPropertyOrThrow(list, i + 1, captures[i]);
      }
      %CreateDataPropertyOrThrow(list, nCaptures + 1, position);
      %CreateDataPropertyOrThrow(list, nCaptures + 2, S);
      if (namedCaptures !== undefined) {
        %CreateDataPropertyOrThrow(list, nCaptures + 3, namedCaptures);
      }
      const replacement = `${%CallList(replaceValue, undefined, %Routine("create_list_from_array_like", list))}`;
      %CreateDataPropertyOrThrow(parts, n, replacement);
      n = n + 1;
    } else {
      if (namedCaptures !== undefined) {
        namedCaptures = %ToObject(namedCaptures);
      }
      n = %Routine("regexp_substitution", parts, n, matched, S, position, captures, namedCaptures, template);
    }
    if (keep) {
      let i = kept;
      while (i < n) {
        units = units + parts[i].length;
        i = i + 1;
      }
      if (units > cap) {
        %Throw("STRING_LENGTH");
      }
      nextSourcePosition = position + matched.length;
    } else {
      n = kept;
    }
  }
  if (nextSourcePosition < lengthS) {
    %CreateDataPropertyOrThrow(parts, n, %string_substring(S, nextSourcePosition, lengthS));
    n = n + 1;
  }
  parts.length = n;
  return %array_join_copy(parts, "");
}

// RegExp.prototype[@@search] (clause 22.2.6.12).
function builtin_regexp_symbol_search(thisv, newTarget, callee, data, args, string) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  const previous = thisv.lastIndex;
  if (!%Routine("same_value", previous, 0)) {
    thisv.lastIndex = 0;
  }
  const result = %Routine("regexp_exec", thisv, S);
  if (!%Routine("same_value", thisv.lastIndex, previous)) {
    thisv.lastIndex = previous;
  }
  return result === null ? -1 : result.index;
}

// SameValue (clause 7.2.10).
function _routine_same_value(a, b) {
  if (a === b) {
    return a !== 0 || 1 / a === 1 / b;
  }
  return a !== a && b !== b;
}

// RegExp.prototype[@@split] (clause 22.2.6.14).
function builtin_regexp_symbol_split(thisv, newTarget, callee, data, args, string, limit) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("NOT_AN_OBJECT");
  }
  const S = `${string}`;
  // A pristine object's splitter is its own pattern with `y`; a limit that is an object is converted after the splitter is
  // made, so it takes the long way, as an empty string does.
  if (S.length !== 0 && (limit === undefined || typeof limit === "number") && %regexp_pristine(thisv, true)) {
    const most = limit === undefined ? 4294967295 : limit >>> 0;
    return most === 0 ? [] : %regexp_match_all(thisv, S, 2, most, undefined);
  }
  const C = %Routine("species_constructor", thisv, %Get("%RegExp%"));
  const flags = `${thisv.flags}`;
  const unicode = %Routine("regexp_full_unicode", flags);
  const splitter = new C(thisv, %string_search(flags, "y", 0, 0) >= 0 ? flags : flags + "y");
  const A = [];
  let lengthA = 0;
  const lim = limit === undefined ? 4294967295 : limit >>> 0;
  if (lim === 0) {
    return A;
  }
  const size = S.length;
  if (size === 0) {
    if (%Routine("regexp_exec", splitter, S) === null) {
      %CreateDataPropertyOrThrow(A, 0, S);
    }
    return A;
  }
  let p = 0;
  let q = 0;
  while (q < size) {
    splitter.lastIndex = q;
    const z = %Routine("regexp_exec", splitter, S);
    if (z === null) {
      q = %Routine("regexp_advance", S, q, unicode);
    } else {
      let e = %ToLength(splitter.lastIndex);
      e = e < size ? e : size;
      if (e === p) {
        q = %Routine("regexp_advance", S, q, unicode);
      } else {
        %CreateDataPropertyOrThrow(A, lengthA, %string_substring(S, p, q));
        lengthA = lengthA + 1;
        if (lengthA === lim) {
          return A;
        }
        p = e;
        const count = %ToLength(z.length);
        for (let i = 1; i < count; i = i + 1) {
          %CreateDataPropertyOrThrow(A, lengthA, z[i]);
          lengthA = lengthA + 1;
          if (lengthA === lim) {
            return A;
          }
        }
        q = p;
      }
    }
  }
  %CreateDataPropertyOrThrow(A, lengthA, %string_substring(S, p, size));
  return A;
}

// The legacy static accessors of %RegExp%, for this realm's %RegExp% alone. `data` is which one.
function builtin_regexp_static(thisv, newTarget, callee, data) {
  if (thisv !== %Get("%RegExp%")) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  return %regexp_static(data, undefined);
}

function builtin_regexp_set_input(thisv, newTarget, callee, data, args, value) {
  if (thisv !== %Get("%RegExp%")) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  %regexp_static(0, `${value}`);
}

// RegExp.escape (clause 22.2.5.1).
function builtin_regexp_escape(thisv, newTarget, callee, data, args, S) {
  if (typeof S !== "string") {
    %Throw("CODEC_STRING");
  }
  return %regexp_escape(S);
}


// ---- Date (clauses 21.4 and B.2.3) ---------------------------------------------------------------------------
//
// A Date's [[DateValue]] is slot 45. The kernels do the arithmetic (src/interp/kernel_date.c); the steps that run
// script, and their order, are here.

// The Date constructor (clause 21.4.2.1). Called as a function it writes the current time and looks at no argument.
// The time value is complete before the prototype is read.
function builtin_date(thisv, newTarget, callee, data, args, value) {
  if (newTarget === undefined) {
    return %date_write(%date_now(), 0);
  }
  const n = %Ordinary("ListLength", args);
  let tv;
  if (n === 0) {
    tv = %date_now();
  } else if (n === 1) {
    let v = value;
    if (v !== null && (typeof v === "object" || typeof v === "function")) {
      tv = %GetSlot(v, 7, 47);
      if (tv === undefined) {
        v = %ToPrimitive(v, 0);
      }
    }
    if (tv === undefined) {
      tv = typeof v === "string" ? %date_parse(v) : +v;
    }
  } else {
    const year = +value;
    const month = +%Ordinary("ListGet", args, 1);
    const date = n > 2 ? +%Ordinary("ListGet", args, 2) : 1;
    const hours = n > 3 ? +%Ordinary("ListGet", args, 3) : 0;
    const minutes = n > 4 ? +%Ordinary("ListGet", args, 4) : 0;
    const seconds = n > 5 ? +%Ordinary("ListGet", args, 5) : 0;
    const ms = n > 6 ? +%Ordinary("ListGet", args, 6) : 0;
    tv = %date_make(year, month, date, hours, minutes, seconds, ms, true);
  }
  return %date_create(%Routine("proto_from_ctor", newTarget, %Get("%Date.prototype%")), tv);
}

// Date.UTC (clause 21.4.3.4).
function builtin_date_utc(thisv, newTarget, callee, data, args, value) {
  const n = %Ordinary("ListLength", args);
  const year = +value;
  const month = n > 1 ? +%Ordinary("ListGet", args, 1) : 0;
  const date = n > 2 ? +%Ordinary("ListGet", args, 2) : 1;
  const hours = n > 3 ? +%Ordinary("ListGet", args, 3) : 0;
  const minutes = n > 4 ? +%Ordinary("ListGet", args, 4) : 0;
  const seconds = n > 5 ? +%Ordinary("ListGet", args, 5) : 0;
  const ms = n > 6 ? +%Ordinary("ListGet", args, 6) : 0;
  return %date_make(year, month, date, hours, minutes, seconds, ms, false);
}

// Date.parse (clause 21.4.3.2).
function builtin_date_parse(thisv, newTarget, callee, data, args, string) {
  return %date_parse(`${string}`);
}

// The setters of fields (clauses 21.4.4.20 to 21.4.4.34, and setYear, B.2.3.2). `data` is the setter's number, with 8
// for a UTC one, plus 16 times the most arguments it reads. The time value is read before an argument is converted,
// and the kernel is given that one whatever the conversions did to the Date.
function builtin_date_set(thisv, newTarget, callee, data, args, first) {
  const t = %date_value_of(thisv);
  const most = data >>> 4;
  const n = %Ordinary("ListLength", args);
  const count = n < 1 ? 1 : n > most ? most : n;
  const a = +first;
  const b = count > 1 ? +%Ordinary("ListGet", args, 1) : 0;
  const c = count > 2 ? +%Ordinary("ListGet", args, 2) : 0;
  const d = count > 3 ? +%Ordinary("ListGet", args, 3) : 0;
  return %date_set(thisv, t, data & 15, a, b, c, d, count);
}

// Date.prototype.setTime (clause 21.4.4.27).
function builtin_date_set_time(thisv, newTarget, callee, data, args, time) {
  %date_value_of(thisv);
  return %date_set(thisv, 0, 16, +time, 0, 0, 0, 1);
}

// toString, toDateString, toTimeString, toUTCString and toISOString (clause 21.4.4): `data` is the form.
function builtin_date_to_string(thisv, newTarget, callee, data) {
  return %date_write(%date_value_of(thisv), data);
}

// Date.prototype.toJSON (clause 21.4.4.37): generic.
function builtin_date_to_json(thisv) {
  const O = %ToObject(thisv);
  const tv = %ToPrimitive(O, 1);
  if (typeof tv === "number" && tv - tv !== 0) {
    return null;
  }
  const toISOString = O.toISOString;
  if (typeof toISOString !== "function") {
    %Throw("NOT_CALLABLE", "toISOString");
  }
  return %Call(toISOString, O);
}

// Date.prototype[@@toPrimitive] (clause 21.4.4.45): the receiver is any object, and "default" is "string".
function builtin_date_to_primitive(thisv, newTarget, callee, data, args, hint) {
  if (thisv === null || (typeof thisv !== "object" && typeof thisv !== "function")) {
    %Throw("INCOMPATIBLE_RECEIVER");
  }
  if (hint !== "string" && hint !== "default" && hint !== "number") {
    %Throw("INVALID_HINT");
  }
  // OrdinaryToPrimitive (clause 7.1.1.1)
  const first = hint === "number" ? "valueOf" : "toString";
  const second = hint === "number" ? "toString" : "valueOf";
  const a = thisv[first];
  if (typeof a === "function") {
    const result = %Call(a, thisv);
    if (result === null || (typeof result !== "object" && typeof result !== "function")) {
      return result;
    }
  }
  const b = thisv[second];
  if (typeof b === "function") {
    const result = %Call(b, thisv);
    if (result === null || (typeof result !== "object" && typeof result !== "function")) {
      return result;
    }
  }
  %Throw("CANNOT_CONVERT_TO_PRIMITIVE");
}

// toLocaleString, toLocaleDateString and toLocaleTimeString (clauses 21.4.4.38 to 21.4.4.40) without ECMA-402: `data`
// is which. No argument is looked at.
function builtin_date_to_locale_string(thisv, newTarget, callee, data) {
  return %date_format_pattern(%date_value_of(thisv), data);
}
