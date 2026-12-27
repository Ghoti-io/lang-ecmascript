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
 * The code unit: one function, script, module body, eval body or class field
 * initializer as bytecode. Never installed.
 *
 * A unit is made as a draft, filled through the functions below (by the
 * compiler, by the loader of the serialized form, or by the tests'
 * assembler), and sealed: sealing runs the verifier and, when it accepts,
 * makes the unit immutable and counted through runtime-core's code handle.
 * A unit holds no heap reference and belongs to no agent; everything it
 * needs is in the memory of the allocator it was made with.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_UNIT_H
#define GHOTI_IO_GLECMA_SRC_UNIT_UNIT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/allocator.h>
#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/goals.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/runtime-core/a/code.h>

#include "unit/catalog.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The core format version this build writes and reads. */
#define GLECMA_CORE_VERSION 1u
/** @brief The version of the privileged set this build has. */
#define GLECMA_PRIVILEGED_VERSION 1u
/** @brief The version of the coverage set: reserved, its table empty. */
#define GLECMA_COVERAGE_VERSION 0u
/** @brief The version of the disposal set: reserved, nothing of it legal. */
#define GLECMA_DISPOSAL_VERSION 0u

/** @brief The bytes of a source identity (SHA-256). */
#define GLECMA_IDENTITY_SIZE 32u

/** @brief "No index": a scope's parent when it has none. */
#define GLECMA_NO_INDEX UINT32_MAX

/** @brief The most loops one unit nests; the liveness passes grow with it. */
#define GLECMA_UNIT_LOOP_DEPTH_MAX 1024u

/**
 * @brief The kind of a unit: a function kind of goals.h
 *   (::GLECMA_FNKIND_FUNCTION and the others), or one of these.
 */
typedef enum GLECMA_UnitKind {
  GLECMA_UNITKIND_SCRIPT = 32,
  GLECMA_UNITKIND_MODULE = 33,
  GLECMA_UNITKIND_EVAL = 34,
} GLECMA_UnitKind;

/** @name The header's flags. */
///@{
#define GLECMA_UNIT_STRICT 0x1u
#define GLECMA_UNIT_USES_ARGUMENTS 0x2u
#define GLECMA_UNIT_DIRECT_EVAL 0x4u
#define GLECMA_UNIT_HAS_WITH 0x8u
#define GLECMA_UNIT_NEEDS_THIS 0x10u
#define GLECMA_UNIT_NEEDS_HOME_OBJECT 0x20u
#define GLECMA_UNIT_NEEDS_NEW_TARGET 0x40u
#define GLECMA_UNIT_GENERATOR 0x80u
#define GLECMA_UNIT_ASYNC 0x100u
#define GLECMA_UNIT_MODULE_CODE 0x200u ///< Inside a Module: `import.meta` is allowed.
/** A function that has own `caller` and `arguments` (a plain function of sloppy code): its frame keeps the argument
 * list, in the slot after the parameters, when the call gave more arguments than there are parameters. */
#define GLECMA_UNIT_KEEPS_ARGUMENTS 0x400u
#define GLECMA_UNIT_FLAGS_MASK 0x7FFu
///@}

/** @brief Who may see a privileged unit; 0 for a unit that is not privileged. */
typedef enum GLECMA_Visibility {
  GLECMA_VISIBILITY_NONE = 0,
  GLECMA_VISIBILITY_PUBLIC_BUILTIN = 1,
  GLECMA_VISIBILITY_PRIVATE_HELPER = 2,
} GLECMA_Visibility;

/** @brief The kinds of slot a frame has. */
typedef enum GLECMA_SlotType {
  GLECMA_SLOT_VALUE = 0,
  GLECMA_SLOT_RAW = 1,
} GLECMA_SlotType;

/** @brief A string of UTF-16 code units; `units` is NULL when `length` is 0. */
typedef struct GLECMA_UString {
  uint32_t length;
  uint16_t * units;
} GLECMA_UString;

/** @brief The kinds of constant. */
typedef enum GLECMA_ConstantType {
  GLECMA_CONSTANT_NUMBER = 1,
  GLECMA_CONSTANT_BIGINT = 2,
  GLECMA_CONSTANT_STRING = 3,
  GLECMA_CONSTANT_UNIT = 4,
  GLECMA_CONSTANT_UNCOMPILED = 5,
  GLECMA_CONSTANT_TABLE = 6,
} GLECMA_ConstantType;

/** @name The scope summary's flags of an uncompiled function. */
///@{
#define GLECMA_SUMMARY_EVAL 0x1u
#define GLECMA_SUMMARY_WITH 0x2u
#define GLECMA_SUMMARY_ARGUMENTS 0x4u
#define GLECMA_SUMMARY_SUPER 0x8u
#define GLECMA_SUMMARY_MASK 0xFu
///@}

/** @brief Where a free name of an uncompiled function lives. */
typedef enum GLECMA_FreeHome {
  GLECMA_FREE_ENVIRONMENT = 0, ///< An environment binding of the code around the function.
  GLECMA_FREE_GLOBAL = 1,      ///< A binding of the script's top level, which is reached by name.
} GLECMA_FreeHome;

/**
 * @brief One free name of an uncompiled function, resolved where the function was made: the part of the scope
 *   summary that lets the function be compiled alone, after the code around it is gone.
 *
 * A name no declaration of the code around the function binds (an undeclared global) has no entry: it is looked
 * up by name at run time, as every unresolved reference is.
 */
typedef struct GLECMA_FreeBinding {
  uint32_t name;    ///< An index into the name table of the unit that holds the constant.
  uint32_t hops;    ///< Environments between the closure's own and the binding's: 0 is the closure's environment.
  uint32_t index;   ///< The binding's place in its environment.
  uint8_t home;     ///< A ::GLECMA_FreeHome.
  uint8_t kind;     ///< A ::GLECMA_BindingKind: what declared it (const, let, a function's own name, ...).
  uint8_t check;    ///< 1 when a read or a write must check the temporal dead zone: it was not initialized where the function was made.
  uint8_t reserved; ///< Zero.
} GLECMA_FreeBinding;

/** A bit of GLECMA_Uncompiled::flags beside the parser's: the function is written inside a `with`, so a name it
 * declares nowhere, and no free binding lists, is looked up at run time. */
#define GLECMA_UNCOMPILED_DYNAMIC 0x400u

/**
 * @brief The uncompiled-function constant: exactly the inputs of the function
 *   re-parse goal (::GLECMA_FunctionContext) and the scope summary. Its
 *   feature set is its unit's.
 *
 * Beyond the contract's list it holds what the function's closure and its compile need and the code around the
 * function will not be there to give: the unit ordinal the function will have (so a closure names it and a
 * record is made for it when it is first called), its nesting level (the script is 1), the formal length (the
 * closure's `length`), and each free name resolved (::GLECMA_FreeBinding).
 */
typedef struct GLECMA_Uncompiled {
  uint64_t start;  ///< The source range, in source units.
  uint64_t end;
  uint32_t kind;   ///< A ::GLECMA_FNKIND_FUNCTION and the others.
  uint32_t flags;  ///< Strictness and the inherited flags, and ::GLECMA_FNCTX_DECLARATION.
  uint32_t private_name_count;
  uint32_t * private_names; ///< Indices into the unit's name table.
  uint32_t summary;         ///< GLECMA_SUMMARY_ bits.
  uint32_t suspends;        ///< GLECMA_UNIT_GENERATOR and GLECMA_UNIT_ASYNC: what kind of function object it makes.
  uint32_t free_count;
  GLECMA_FreeBinding * free; ///< The free names, sorted by name's text, each resolved.
  uint32_t compiler_cap;    ///< 0, or the cap a compile met (a ::GLECMA_CompilerCap); written by the eager mode.
  uint32_t ordinal;         ///< The unit's ordinal, later than its parent's.
  uint32_t level;           ///< Nesting level: its parent's plus one.
  uint32_t formal_length;   ///< The function's `length`.
} GLECMA_Uncompiled;

/** @brief The caps a function can meet at its first call, and the text of an `eval` or a dynamic function when it is
 * read and compiled, each a catchable RangeError. */
typedef enum GLECMA_CompilerCap {
  GLECMA_CAP_NONE = 0,
  GLECMA_CAP_INSTRUCTION_BYTES = 1,
  GLECMA_CAP_CONSTANTS = 2,
  GLECMA_CAP_SLOTS = 3,
  GLECMA_CAP_HANDLERS = 4,
  GLECMA_CAP_FUNCTION_DEPTH = 5,
  GLECMA_CAP_NATIVE_STACK = 6,
  GLECMA_CAP_SOURCE_UNITS = 7,
  GLECMA_CAP_TOKENS = 8,
  GLECMA_CAP_LITERAL_LENGTH = 9,
  GLECMA_CAP_NESTING = 10,
  GLECMA_CAP_NODES = 11,
  GLECMA_CAP_COUNT = 12,
} GLECMA_CompilerCap;

/** @brief The cap a limit's name is (as ::GLECMA_Failure::limit spells it), or ::GLECMA_CAP_NONE. */
GLECMA_INTERNAL_API uint32_t glecma_compiler_cap_of_limit(const char * limit);
/** @brief The limit's name of a cap, or NULL. */
GLECMA_INTERNAL_API const char * glecma_compiler_cap_limit(uint32_t cap);

/** @brief A script: the source its units were compiled from, kept for compiling its functions on their first
 *    call. Counted; a unit holds one reference. See unit/script.h. */
typedef struct GLECMA_Script GLECMA_Script;

typedef struct GLECMA_Unit GLECMA_Unit;

/** @brief One constant of the pool. */
typedef struct GLECMA_Constant {
  uint32_t type; ///< A ::GLECMA_ConstantType.
  /* A function constant whose source text is wider than its own range: a class's constructor, whose [[SourceText]] is the
   * whole class (clause 15.7.14). Both are 0 when the text is the function's own range. */
  uint64_t text_start;
  uint64_t text_end;
  union {
    uint64_t number_bits; ///< The IEEE 754 bits.
    struct {
      uint32_t negative;
      uint32_t count;
      uint32_t * words; ///< The magnitude, least significant first, no high zero word.
    } bigint;
    GLECMA_UString string;
    GLECMA_Unit * unit; ///< A counted reference.
    GLECMA_Uncompiled uncompiled;
    struct {
      uint32_t count;
      uint32_t * targets; ///< Instruction offsets.
    } table;
  } u;
} GLECMA_Constant;

/** @brief A template site: its cooked and raw strings. */
typedef struct GLECMA_TemplateSite {
  uint32_t count;           ///< Strings of each list.
  GLECMA_UString * raw;
  GLECMA_UString * cooked;
  uint8_t * cooked_present; ///< 0 where the cooked string is undefined.
} GLECMA_TemplateSite;

/** @brief The kinds of scope. */
typedef enum GLECMA_ScopeKind {
  GLECMA_SCOPE_BLOCK = 1,
  GLECMA_SCOPE_FUNCTION = 2,
  GLECMA_SCOPE_CATCH = 3,
  GLECMA_SCOPE_WITH = 4,
  GLECMA_SCOPE_GLOBAL = 5,
  GLECMA_SCOPE_EVAL = 6,
  GLECMA_SCOPE_MODULE = 7,
  GLECMA_SCOPE_CLASS = 8,
  GLECMA_SCOPE_DISPOSABLE = 9, ///< Reserved (the disposal set): owns a disposable-resource list.
} GLECMA_ScopeKind;

/** @brief Where a binding lives. */
typedef enum GLECMA_BindingHome {
  GLECMA_HOME_SLOT = 0,
  GLECMA_HOME_ENVIRONMENT = 1,
} GLECMA_BindingHome;

/** @brief What declared a binding; the scope that creates an environment, or the global declaration instantiation, reads it. */
typedef enum GLECMA_BindingKind {
  GLECMA_BKIND_VAR = 0,
  GLECMA_BKIND_FUNCTION = 1,      ///< A function declaration's name: a var-scoped binding that starts with the function.
  GLECMA_BKIND_LET = 2,
  GLECMA_BKIND_CONST = 3,         ///< Immutable once initialized.
  GLECMA_BKIND_CLASS = 4,
  GLECMA_BKIND_PARAM = 5,
  GLECMA_BKIND_FUNCTION_NAME = 6, ///< A function expression's own name: immutable, silently in sloppy code.
  GLECMA_BKIND_CATCH = 7,
  GLECMA_BKIND_ARGUMENTS = 8,
  GLECMA_BKIND_ANNEX_B = 9,       ///< A block function of sloppy eval code (Annex B.3.3.3): its slot says whether its value is copied to the variable environment.
  GLECMA_BKIND_COUNT = 10,
} GLECMA_BindingKind;

typedef struct GLECMA_Binding {
  uint32_t name;  ///< An index into the name table.
  uint32_t index; ///< A slot, or an index in the scope's environment.
  uint8_t home;   ///< A ::GLECMA_BindingHome.
  uint8_t tdz;    ///< 1 when it can be read before it is initialized.
  uint8_t kind;   ///< A ::GLECMA_BindingKind: what declared it.
} GLECMA_Binding;

typedef struct GLECMA_UnitScope {
  uint32_t kind;   ///< A ::GLECMA_ScopeKind.
  uint32_t parent; ///< An earlier scope, or ::GLECMA_NO_INDEX.
  uint32_t start;  ///< The instructions where it is live: [start, end).
  uint32_t end;
  uint32_t binding_count;
  GLECMA_Binding * bindings;
} GLECMA_UnitScope;

/** @brief The kinds of handler. */
typedef enum GLECMA_HandlerKind {
  GLECMA_HANDLER_CATCH = 1,
  GLECMA_HANDLER_FINALLY = 2,
  GLECMA_HANDLER_ITERATOR_CLOSE = 3,
  GLECMA_HANDLER_DISPOSAL = 4, ///< Reserved (the disposal set).
} GLECMA_HandlerKind;

/** @brief The handler flag of an asynchronous disposal; zero until used. */
#define GLECMA_HANDLER_ASYNC_HINT 0x1u

typedef struct GLECMA_Handler {
  uint32_t start;  ///< The protected instructions: [start, end).
  uint32_t end;
  uint32_t target; ///< The handler, at or after `end`.
  uint32_t slot;   ///< The value slot that receives the exception.
  uint8_t kind;    ///< A ::GLECMA_HandlerKind.
  uint8_t flags;
} GLECMA_Handler;

/** @brief The breakable-location kinds of the position table. */
typedef enum GLECMA_LocationKind {
  GLECMA_LOCATION_NONE = 0,
  GLECMA_LOCATION_STATEMENT,
  GLECMA_LOCATION_CALL,
  GLECMA_LOCATION_RETURN,
  GLECMA_LOCATION_RESUMPTION,
  GLECMA_LOCATION_LOOP_TEST,
  GLECMA_LOCATION_LOOP_UPDATE,
  GLECMA_LOCATION_ARROW_BODY,
  GLECMA_LOCATION_DEBUGGER,
  GLECMA_LOCATION_KIND_COUNT,
} GLECMA_LocationKind;

/**
 * @brief An entry of the position table: the location of the instructions from
 *   `offset` to the next entry's, and the breakable kind of `offset` alone.
 */
typedef struct GLECMA_Position {
  uint32_t offset;
  uint32_t line;          ///< 1-based.
  uint32_t column;        ///< 0-based, in UTF-16 code units.
  uint32_t kind;          ///< A ::GLECMA_LocationKind.
  uint64_t source_offset; ///< In source units.
} GLECMA_Position;

/** @brief A row of the block-range table (the coverage set; empty in this milestone). */
typedef struct GLECMA_BlockRange {
  uint32_t offset;  ///< The block's first instruction.
  uint32_t counter;
  uint64_t start;   ///< The source range.
  uint64_t end;
} GLECMA_BlockRange;

/**
 * @brief The unit. Read its members; write them only before it is sealed, and
 *   through the functions below.
 */
/**
 * @brief What an entry of a Module unit's record says (clause 16.2.1.7.2, ParseModule). Every name is an index into the
 *   unit's names, every request an index into its requests; ::GLECMA_NO_INDEX where a member does not apply.
 */
typedef enum GLECMA_ModuleEntryKind {
  GLECMA_MODULE_IMPORT = 0,        ///< `import {name as local} from`: request, the imported name, the local binding.
  GLECMA_MODULE_IMPORT_NAMESPACE,  ///< `import * as local from`: request, the local binding.
  GLECMA_MODULE_EXPORT_LOCAL,      ///< A local export: the exported name, the local binding.
  GLECMA_MODULE_EXPORT_INDIRECT,   ///< `export {local as name} from`, or an import passed on: request, the exported name, the imported name (in `local`).
  GLECMA_MODULE_EXPORT_NAMESPACE,  ///< `export * as name from`: request, the exported name.
  GLECMA_MODULE_EXPORT_STAR,       ///< `export * from`: request.
  GLECMA_MODULE_ENTRY_COUNT
} GLECMA_ModuleEntryKind;

/** @brief A module the unit's code asks for, with its import attributes (a range of the unit's attributes). */
typedef struct GLECMA_ModuleRequest {
  uint32_t specifier; ///< The module specifier.
  uint32_t attribute_first;
  uint32_t attribute_count;
} GLECMA_ModuleRequest;

/** @brief One import attribute of a request. */
typedef struct GLECMA_ModuleAttribute {
  uint32_t key;
  uint32_t value;
} GLECMA_ModuleAttribute;

/** @brief One import or export entry of a Module unit. */
typedef struct GLECMA_ModuleEntry {
  uint8_t kind; ///< ::GLECMA_ModuleEntryKind.
  uint32_t request;
  uint32_t name;
  uint32_t local;
} GLECMA_ModuleEntry;

struct GLECMA_Unit {
  const GLECMA_Allocator * allocator;
  GRCORE_Code * code; ///< The counted handle; NULL until the unit is sealed.

  /* Header. */
  uint32_t core_version;
  uint32_t set_count;
  struct {
    uint32_t id;
    uint32_t version;
  } sets[8];
  uint32_t kind;
  uint32_t flags;
  uint32_t ordinal; ///< The function's pre-order index in its source.
  uint32_t level;   ///< Its nesting level: the script is 1, a function in it 2. 0 when not known (a hand-made unit).
  GLECMA_Script * script; ///< The script it came from, a counted reference; NULL when the unit has none.
  uint32_t privileged;
  uint32_t visibility;
  GLECMA_FeatureSet features;
  uint8_t identity[GLECMA_IDENTITY_SIZE]; ///< The source identity.
  uint64_t source_start; ///< The function's source range, what toString prints.
  uint64_t source_end;

  /* Frame description. */
  uint32_t slot_count;
  uint32_t param_count;
  uint32_t formal_length;
  uint8_t * slot_types; ///< `slot_count` entries of ::GLECMA_SlotType.

  /* Instructions. */
  uint32_t code_size;
  uint8_t * bytes;

  uint32_t constant_count;
  GLECMA_Constant * constants;
  uint32_t name_count;
  GLECMA_UString * names;
  uint32_t site_count;
  GLECMA_TemplateSite * sites;
  uint32_t scope_count;
  GLECMA_UnitScope * scopes;
  uint32_t handler_count;
  GLECMA_Handler * handlers;
  uint32_t position_count;
  GLECMA_Position * positions;
  uint32_t poll_count;
  uint32_t * polls;
  uint32_t written_param_count; ///< The restart description: parameters the body may write.
  uint32_t * written_params;
  uint32_t block_count;
  GLECMA_BlockRange * blocks;
  /* A Module's imports and exports; all empty in every other kind of unit. Requests are in source order, each once. */
  uint32_t module_request_count;
  GLECMA_ModuleRequest * module_requests;
  uint32_t module_attribute_count;
  GLECMA_ModuleAttribute * module_attributes;
  uint32_t module_entry_count;
  GLECMA_ModuleEntry * module_entries;
  uint32_t counter_count;
  uint32_t feedback_count;
  uint8_t * feedback; ///< For each feedback slot, its ::GLECMA_SiteKind.

  /* Made by the verifier. */
  uint32_t depth;         ///< 1 more than the deepest nested unit's; 1 with none.
  uint32_t block_total;   ///< Basic blocks.
  uint32_t * block_starts;
  uint32_t live_words;    ///< Words of one block's live set.
  uint64_t * live_in;     ///< `block_total * live_words` words.

  /* Capacities, for the draft. */
  uint32_t code_capacity;
  uint32_t constant_capacity;
  uint32_t name_capacity;
  uint32_t site_capacity;
  uint32_t scope_capacity;
  uint32_t handler_capacity;
  uint32_t position_capacity;
  uint32_t poll_capacity;
  uint32_t block_capacity;
  uint32_t module_request_capacity, module_attribute_capacity, module_entry_capacity;
  uint32_t feedback_capacity;
};

/** @brief The verifier's rules. A failure names one. */
typedef enum GLECMA_VerifyRule {
  GLECMA_VERIFY_OK = 0,
#define GLECMA_RULE(id, name) GLECMA_VERIFY_##id,
#include "unit/verify_rules.def"
#undef GLECMA_RULE
  GLECMA_VERIFY_RULE_COUNT,
} GLECMA_VerifyRule;

/** @brief What the verifier refused, and where. */
typedef struct GLECMA_VerifyError {
  GLECMA_VerifyRule rule;
  uint32_t offset; ///< The instruction, or 0.
} GLECMA_VerifyError;

/** @brief The rule's name, for messages and tests; NULL out of range. */
GLECMA_INTERNAL_API const char * glecma_verify_rule_name(GLECMA_VerifyRule rule);

/** @brief Where a unit being sealed came from. */
typedef enum GLECMA_UnitOrigin {
  GLECMA_ORIGIN_COMPILER = 0, ///< The compiler, the tests' assembler, or a loaded cache or snapshot.
  GLECMA_ORIGIN_IMAGE = 1,    ///< The embedded built-in image: the only origin that may be privileged.
} GLECMA_UnitOrigin;

/** @brief How a unit is sealed. */
typedef struct GLECMA_SealOptions {
  uint32_t origin;               ///< A ::GLECMA_UnitOrigin.
  const GLECMA_Limits * limits;  ///< NULL for the defaults.
  GLECMA_VerifyError * verify;   ///< NULL, or receives the rule a refusal broke.
} GLECMA_SealOptions;

/**
 * @brief Makes an empty draft.
 * @param allocator NULL for the default. It must outlive the unit.
 * @return ::GLECMA_OK, or ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_new(const GLECMA_Allocator * allocator,
    GLECMA_Unit ** out, GLECMA_Failure * failure);

/**
 * @brief Verifies a draft and seals it.
 *
 * On success the unit is immutable and has one reference. On failure it is
 * still a draft, and ::glecma_unit_release destroys it.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_CORRUPT for a broken rule (named in
 *   `options->verify`); the unsupported result for a core version, a set, a
 *   set version or a feature this build lacks; ::GLECMA_ERR_LIMIT naming the
 *   field; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_seal(GLECMA_Unit * unit,
    const GLECMA_SealOptions * options, GLECMA_Failure * failure);

/** @brief Adds a reference to a sealed unit; any thread. */
GLECMA_INTERNAL_API GLECMA_Unit * glecma_unit_retain(GLECMA_Unit * unit);

/** @brief Drops a reference (a draft has one); any thread. NULL is a no-op. */
GLECMA_INTERNAL_API void glecma_unit_release(GLECMA_Unit * unit);

/** @brief The references a sealed unit has; 1 for a draft. */
GLECMA_INTERNAL_API size_t glecma_unit_refcount(const GLECMA_Unit * unit);

/* ---- Filling a draft ---------------------------------------------------------------------- */

/** @brief Appends instruction bytes. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_append_code(GLECMA_Unit * unit,
    const uint8_t * bytes, size_t count);

/** @brief Appends a zeroed entry of each table and returns it, or NULL for no memory. */
GLECMA_INTERNAL_API GLECMA_Constant * glecma_unit_add_constant(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_UString * glecma_unit_add_name(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_TemplateSite * glecma_unit_add_site(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_UnitScope * glecma_unit_add_scope(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_Handler * glecma_unit_add_handler(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_Position * glecma_unit_add_position(GLECMA_Unit * unit);
GLECMA_INTERNAL_API uint32_t * glecma_unit_add_poll(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_BlockRange * glecma_unit_add_block_range(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_ModuleRequest * glecma_unit_add_module_request(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_ModuleAttribute * glecma_unit_add_module_attribute(GLECMA_Unit * unit);
GLECMA_INTERNAL_API GLECMA_ModuleEntry * glecma_unit_add_module_entry(GLECMA_Unit * unit);
/** @brief Appends a feedback slot of a site kind; its index is the old count. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_add_feedback(GLECMA_Unit * unit, GLECMA_SiteKind site);
/** @brief Declares an extension set; a second declaration of an id is kept, and refused. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_add_set(GLECMA_Unit * unit, uint32_t id, uint32_t version);
/** @brief Sets the slot count; each slot a value slot. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_set_slots(GLECMA_Unit * unit, uint32_t count);
/** @brief Allocates `count` elements of `size` bytes, zeroed, from the unit's allocator; NULL
 *  for no memory (a count of 0 is a small block, never NULL). */
GLECMA_INTERNAL_API void * glecma_unit_alloc(GLECMA_Unit * unit, size_t count, size_t size);
/** @brief Copies `length` code units into a string of the unit. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_string(GLECMA_Unit * unit, GLECMA_UString * out,
    const uint16_t * units, size_t length);

/* ---- Reading a sealed unit ---------------------------------------------------------------- */

/** @brief One decoded instruction. */
typedef struct GLECMA_Instruction {
  uint32_t opcode;
  uint32_t offset;  ///< Of its first byte, a prefix included.
  uint32_t length;  ///< Bytes, a prefix included.
  uint32_t scale;   ///< 1, 2 or 4.
  const GLECMA_OpInfo * info;
  int64_t operands[GLECMA_OPERANDS_MAX]; ///< A jump's is its displacement from `offset`.
} GLECMA_Instruction;

/** @brief Decodes the instruction at `offset`; false when the bytes there are not one. */
GLECMA_INTERNAL_API bool glecma_decode(const uint8_t * bytes, uint32_t size, uint32_t offset,
    GLECMA_Instruction * out);

/**
 * @brief Appends one instruction, with the smallest scale its operands fit.
 * @param operands One per operand of the opcode; a jump's is the displacement
 *   from the instruction's first byte.
 * @param min_scale 1, 2 or 4: a floor on the scale, for a jump to be patched.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_emit(GLECMA_Unit * unit, uint32_t opcode,
    const int64_t * operands, uint32_t min_scale);

/** @brief Whether `offset` begins an instruction and `step` is a resume step of it: 0, or below its step count. */
GLECMA_INTERNAL_API bool glecma_unit_resume_point_valid(const GLECMA_Unit * unit,
    uint32_t offset, uint32_t step);

/**
 * @brief The slots live on entry to the instruction at `offset`, one bit a slot.
 * @param out `live_words` words.
 * @return false when `offset` begins no instruction.
 */
GLECMA_INTERNAL_API bool glecma_unit_live_at(const GLECMA_Unit * unit, uint32_t offset, uint64_t * out);

/** @brief The position entry that covers `offset`, or NULL. */
GLECMA_INTERNAL_API const GLECMA_Position * glecma_unit_position(const GLECMA_Unit * unit,
    uint32_t offset);

/** @brief The innermost handler protecting the instruction at `offset`, or NULL. */
GLECMA_INTERNAL_API const GLECMA_Handler * glecma_unit_handler(const GLECMA_Unit * unit,
    uint32_t offset);

/** @brief The greatest value the FLAGS or ID operand `operand` of `opcode` may have. */
GLECMA_INTERNAL_API int64_t glecma_unit_small_limit(uint32_t opcode, uint32_t operand);

/** @brief The verifier alone, as ::glecma_unit_seal runs it. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_verify(GLECMA_Unit * unit,
    const GLECMA_SealOptions * options, GLECMA_Failure * failure);

/**
 * @brief The units of a tree in pre-order, the root first, in a list of the
 *   allocator; a unit's nested units follow it in constant order.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_list(const GLECMA_Unit * root,
    const GLECMA_Allocator * allocator, const GLECMA_Unit *** out, uint32_t * out_count);

/* ---- Text and bytes ----------------------------------------------------------------------- */

/**
 * @brief A sealed unit and every unit nested in it, as text, in a buffer of
 *   the allocator. A debug format, not an assembler's input.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_dump(const GLECMA_Unit * unit,
    const GLECMA_Allocator * allocator, char ** out, size_t * out_size);

/** @brief What a serialized unit is for. */
typedef enum GLECMA_SerialPurpose {
  GLECMA_SERIAL_CACHE = 1, ///< A bytecode cache or a snapshot: never a privileged unit.
  GLECMA_SERIAL_IMAGE = 2, ///< The built-in image.
} GLECMA_SerialPurpose;

/**
 * @brief The canonical serialized form of a sealed unit and its nested units,
 *   the same on every target, in a buffer of the allocator.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a privileged unit in a cache;
 *   ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_serialize(const GLECMA_Unit * unit,
    GLECMA_SerialPurpose purpose, const GLECMA_Allocator * allocator, uint8_t ** out,
    size_t * out_size, GLECMA_Failure * failure);

/**
 * @brief Reads the serialized form, verifying every unit.
 *
 * ::GLECMA_ERR_CORRUPT for bytes that break the format they claim;
 * the unsupported result, naming what it met, for a well-formed container
 * this build cannot use (another build, a later format, an unknown set).
 *
 * @param origin ::GLECMA_ORIGIN_IMAGE only for the embedded image.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_deserialize(const uint8_t * bytes, size_t size,
    GLECMA_UnitOrigin origin, const GLECMA_Limits * limits, const GLECMA_Allocator * allocator,
    GLECMA_Unit ** out, GLECMA_VerifyError * verify, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_UNIT_UNIT_H
