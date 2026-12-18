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
