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
 * The code generator: a tree and its scope analysis to a tree of sealed code units.
 *
 * One pass over the tree per function, in source order. The scope analysis (analyze.c) has already
 * decided, from the builder's events, which bindings a nested function reads: those get a slot of an
 * environment, every other binding a slot of the frame. A script's own declarations are properties of the
 * global object and entries of the global declarative record, reached by name.
 *
 * The working storage is the caller's allocator's. A failure (an allocation, the native stack, a construct no story has
 * lowered yet) is recorded once in the compiler and every later step becomes a no-op, so the walk unwinds
 * without a check after every emit; the entry reports it.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "compile/compile.h"

#include "compile/analyze.h"
#include "compile/literal.h"
#include "compile/vec.h"
#include "core/core_internal.h"
#include "interp/kernel.h"
#include "parse/builder.h"
#include "object/methods.h"
#include "realm/realm.h"
#include "unit/catalog.h"
#include "source/source_internal.h"
#include "unit/identity.h"
#include "unit/script.h"

#include <ghoti.io/lang-ecmascript/goals.h>

#include <ghoti.io/cutil/allocator.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The compiler's own stack use, per level of recursion, is measured per target by tests/unit/test_compile.cpp
 * (the bound and one level past it); this reserve covers one level's callees below the check. */
#define COMPILE_STACK_RESERVE ((uint64_t)16 * 1024)

#if defined(__GNUC__) || defined(__clang__)
#define COMPILE_STACK_POSITION() ((uintptr_t)__builtin_frame_address(0))
#else
#define COMPILE_STACK_POSITION() ((uintptr_t)&(char){0})
#endif

typedef struct Compiler Compiler;
typedef struct Fn Fn;
typedef struct Frame Frame;
typedef struct Target Target;
typedef struct FinCtx FinCtx;

enum {
  HOME_NONE = 0,
  HOME_SLOT,
  HOME_ENV,
  HOME_GLOBAL,
  HOME_EVAL_VAR, /* A var or function of sloppy eval code: in the variable environment, by name. */
};

/* What the compiler marks an analysis scope with, for the direct evals in it (Compiler::marks). */
#define MARK_LEAKY 0x1u     /* A sloppy eval's variables land here: a name found outward may be shadowed. */
#define MARK_SHADOW 0x2u    /* The same for the scope's own declarations: an expression body's eval over its parameters. */
#define MARK_ENV 0x4u       /* The scope makes an environment whatever it declares. */
#define MARK_VAR 0x8u       /* Its environment is a VariableEnvironment (a function's body scope). */
#define MARK_NOT_VAR 0x10u  /* Its environment is not: a parameter list with its own eval variables outside it. */
#define MARK_NAME_OUT 0x20u /* Its function-expression name is in an environment of its own, outside it. */

/* What the compiler knows of one declaration, by analysis declaration index. */
typedef struct BindInfo {
  uint8_t home;
  uint8_t initialized; /* Known initialized at the point being compiled: a read needs no check. */
  uint8_t assigned_fn; /* A function declaration's value is stored at entry, not by a statement. */
  uint8_t no_elide;  /* Never elide its checks: a switch can jump past the declaration. */
  uint8_t param_tdz; /* A parameter of a list with defaults, patterns or a rest: initialized in order, so lexical. */
  uint32_t index;      /* A slot, or an entry of the frame's environment. */
  uint32_t outer_hops; /* A binding of the code around a function compiled alone: environments beyond its closure's own. */
  Frame * frame;       /* The frame that holds an environment binding. */
} BindInfo;

/* A scope being compiled: the analysis scope, and the environment it makes, if it makes one. */
struct Frame {
  Frame * parent; /* The enclosing frame, across functions: the closure's environment chain. */
  Fn * fn;
  uint32_t scope;      /* The analysis scope. */
  bool has_env;
  uint32_t unit_scope; /* Index in the unit's scope table, or GLECMA_NO_INDEX. */
  uint32_t env_count;  /* Bindings of the environment. */
};

typedef struct Label {
  uint32_t offset;
  bool bound;
} Label;

typedef struct Fixup {
  uint32_t at;    /* The jump instruction's offset. */
  uint32_t label;
} Fixup;

#define TARGET_LOOP 1u
#define TARGET_SWITCH 2u
#define TARGET_BLOCK 3u /* A labelled statement that is not a loop. */

/* What a `break` or `continue` can name. */
struct Target {
  Target * outer;
  uint32_t kind;
  uint32_t brk;  /* Label. */
  uint32_t cont; /* Label; loops only. */
  uint32_t env_depth;     /* Environments of the function live outside the statement: where a break lands. */
  uint32_t cont_depth;    /* Where a continue lands. */
  const GLECMA_Node * labels[8];
  uint32_t label_count;
  bool labelled_only; /* A TARGET_BLOCK: only a labelled break reaches it. */
  uint32_t serial;    /* The order of nesting among the targets and the finally blocks of the function. */
  FinCtx * close_fin; /* A for-of loop: the context that closes its iterator, which a continue to the loop skips. */
};

/* A way out of a try block that runs its finally block first: a break or continue to a target, or a return. */
typedef struct FinExit {
  uint32_t kind; /* FIN_BREAK, FIN_CONTINUE or FIN_RETURN. */
  Target * target;
  const GLECMA_Node * node; /* The first return statement that left this way: where the carried-on return is. */
} FinExit;

#define FIN_BREAK 0u
#define FIN_CONTINUE 1u
#define FIN_RETURN 2u

/* A try statement with a finally block, while its protected blocks are being compiled. The completion is a number in
 * `sel`: 0 normal, 1 a throw (the exception is in `val`), and 2 + i the i'th exit recorded; a return's value is
 * in `val` too. After the finalizer the code dispatches on it. */
struct FinCtx {
  FinCtx * outer;
  uint32_t serial;
  uint32_t env_depth; /* The environments live at the try statement: where the finalizer runs. */
  uint32_t sel, val;  /* Slots. */
  uint32_t entry;     /* The label of the finalizer's code. */
  bool closes;        /* A for-of loop's context: its finalizer closes the iterator in slot `iter`. */
  uint32_t iter;
  FinExit * exits;
  uint32_t exit_count, exit_capacity;
};

struct Fn {
  Compiler * c;
  Fn * outer;
  GLECMA_Unit * unit;
  uint32_t scope; /* The analysis function scope. */
  uint32_t var_scope; /* Where its vars live: `scope`, or the body's own scope when the parameter list holds an expression. */
  uint32_t kind;  /* The unit's kind. */
  bool strict;
  bool arrow;
  bool script;
  bool wide_jumps; /* A forward jump gets a 32-bit displacement. */
  bool overflow;   /* A forward jump did not fit: compile this function again with wide jumps. */
  Frame * top;     /* The innermost frame. */
  uint32_t next_slot;
  uint32_t max_slot;
  uint32_t env_depth;
  Label * labels;
  uint32_t label_count, label_capacity;
  Fixup * fixups;
  uint32_t fixup_count, fixup_capacity;
  Target * targets;
  FinCtx * fin;    /* The innermost finally block whose protected blocks are being compiled. */
  uint32_t serial; /* The next nesting serial. */
  uint32_t * name_of_symbol; /* symbol -> unit name index + 1 */
  uint32_t name_of_symbol_count;
  /* A pending location for the next instruction. */
  bool pos_pending;
  uint32_t pos_kind;
  size_t pos_source;
  uint32_t last_pos_offset;
  uint32_t template_sites;
  bool has_arguments_object;
  bool mapped_arguments;
  bool param_tdz;     /* The parameter list is not simple: its bindings are initialized in order, with a TDZ. */
  bool has_rest;      /* The parameter list ends in a rest element: the call keeps its argument list. */
  uint32_t param_slots;
  uint32_t handler_depth;
  uint32_t catch_depth; /* The try blocks with a catch clause around the code: a call inside one is in no tail position. */
  bool tail_call;       /* Set for the one call whose value the unit returns: it replaces the frame. */
  uint32_t stmt_mark;   /* The first slot above every binding in scope: the temporaries start here. */
  uint32_t chain_nullish; /* The label an optional chain's `?.` jumps to when its base is nullish, or NO_LABEL. */
  const GLECMA_Node * function_node;
  uint32_t ctx;         /* The context flags of the code inside (what a function written in it is enclosed by). */
  uint32_t level;       /* The nesting level: the script is 1. */
  const GLECMA_Node * params; /* The parameter list, or NULL. */
  uint32_t param_total;
  uint32_t completion;  /* A script's completion value. */
  uint32_t raw_slot;    /* The built-in mode's one raw slot, where a kernel leaves its status; 0 when there is none. */
};

struct Compiler {
  const GLECMA_Tree * tree;
  const GLECMA_Allocator * allocator;
  const GLECMA_FeatureSet * features;
  GLECMA_Analysis * an;
  GLECMA_Limits limits;
  uintptr_t stack_base;
  GLECMA_Result result;   /* GLECMA_OK until a failure is recorded. */
  const char * message;
  const char * limit_name;
  const char * reason;
  BindInfo * bind;        /* Per declaration. */
  uint32_t * ordinal_of;  /* Per analysis scope: the unit ordinal, for function-like scopes. */
  uint32_t * scope_by_start; /* Open-addressing: (kind, start) -> scope + 1. */
  uint32_t scope_by_start_capacity;
  uint8_t identity[GLECMA_IDENTITY_SIZE];
  size_t source_end;
  uint32_t stack_levels;  /* The deepest recursion, for the tests. */
  uint32_t ordinals;
  uint32_t this_sym;      /* The analysis's symbol for a derived constructor's binding of `this`. */
  bool this_sym_set;
  uint32_t verify_rule;   /* The verifier's rule when a unit did not seal. */
  uint32_t verify_offset;
  bool eval;              /* Indirect eval code (clause 19.2.1.1): a unit of the eval kind. */
  bool builtin;           /* The built-in mode: the dialect of the image (glecma_compile_builtin). */
  bool eager;             /* Every function is compiled with the script (a test's mode, and the image's). */
  bool module;            /* The tree is a Module's. */
  bool module_default;    /* It has an `export default` of no name of its own, which `*default*` holds. */
  uint32_t default_index; /* The place of `*default*` in the module's environment. */
  GLECMA_Script * script; /* The script record every unit holds; NULL for the image. */
  /* One function compiled alone, from its constant (glecma_compile_function). */
  bool function_mode;
  bool root_dynamic;      /* One function read again that was written inside a `with`. */
  bool root_strict;       /* The strictness the function inherits. */
  uint32_t root_ctx;      /* The context flags of the code around it (the constant's). */
  uint32_t root_level;
  uint32_t base_ordinal;  /* Its own ordinal: pre-order below it follows. */
  Frame outer_frame;      /* Stands for the code around it. */
  /* Direct eval. */
  uint8_t * marks;        /* Per analysis scope: MARK_ bits. */
  uint32_t * annex_slot;  /* Sloppy eval code: per symbol, the slot + 1 that says whether an Annex B function is copied. */
  const GLECMA_PrivateName * outer_private; /* The private names of the code around: an eval's, a re-read function's. */
  uint32_t outer_private_count;
  /* Polls. */
  GLECMA_CompilePoll * poll;
  uint64_t ticks;
};

/* ---- Failure ---------------------------------------------------------------------------------- */

static bool failed(const Compiler * c) {
  return c->result != GLECMA_OK;
}

static void fail(Compiler * c, GLECMA_Result result, const char * message) {
  if (c->result == GLECMA_OK) {
    c->result = result;
    c->message = message;
  }
}

static void fail_oom(Compiler * c) {
  fail(c, GLECMA_ERR_OOM, "allocation failed");
}

#define NO_LABEL UINT32_MAX

/* The two constructs the compiler does not lower: import() and import.meta, which arrive with module loading. It is not
 * GLECMA_ERR_UNSUPPORTED, which means a feature the build lacks: it ends the compile as the interpreter ends a run
 * that meets work not yet built, with the limit result and the reason `unsupported`, naming the construct in the
 * message. */
static void unbuilt(Compiler * c, const char * what) {
  if (c->result == GLECMA_OK) {
    c->result = GLECMA_ERR_LIMIT;
    c->message = what;
    c->reason = "unsupported";
  }
}

/* A tree the parser cannot make: a node of a kind that has no place where it was found. */
static void broken(Compiler * c, const char * what) {
  if (c->result == GLECMA_OK) {
    c->result = GLECMA_ERR_INTERNAL;
    c->message = what;
  }
}

/* Checks the native stack before a recursive step; a step that finds it low records the limit. */
static void tick(Compiler * c, uint64_t work) {
  if (c->poll == NULL || c->result != GLECMA_OK) {
    return;
  }
  c->ticks += work;
  while (c->ticks >= GLECMA_COMPILE_POLL_INTERVAL) {
    c->ticks -= GLECMA_COMPILE_POLL_INTERVAL;
    c->poll->polls++;
    if (c->poll->poll(c->poll->context) != GLECMA_OK) {
      c->poll->aborted = true;
      c->result = GLECMA_ERR_LIMIT;
      c->message = "the compile was ended by a poll";
      c->reason = "aborted";
      return;
    }
  }
}

static bool check_stack(Compiler * c) {
  if (failed(c)) {
    return false;
  }
  tick(c, 1u);
  if (failed(c)) {
    return false;
  }
  uintptr_t here = COMPILE_STACK_POSITION();
  uintptr_t used = c->stack_base > here ? c->stack_base - here : here - c->stack_base;
  if ((uint64_t)used + COMPILE_STACK_RESERVE > c->limits.native_stack_bytes) {
    c->result = GLECMA_ERR_LIMIT;
    c->message = "the program nests deeper than the native stack the compiler may use";
    c->limit_name = "native_stack_bytes";
    return false;
  }
  return true;
}

static uint32_t kind_of(const GLECMA_Node * n) {
  return n == NULL ? GLECMA_NODE_NONE : glecma_node_kind(n);
}

/* ---- Slots, labels, positions --------------------------------------------------------------- */

static uint32_t alloc_slots(Fn * f, uint32_t n) {
  uint32_t first = f->next_slot;
  f->next_slot += n;
  if (f->next_slot > f->max_slot) {
    f->max_slot = f->next_slot;
  }
  return first;
}

static uint32_t alloc_slot(Fn * f) {
  return alloc_slots(f, 1u);
}

static uint32_t new_label(Fn * f) {
  if (!glecma_vec_reserve(f->c->allocator, &f->labels, &f->label_capacity, f->label_count, 1u, sizeof(Label))) {
    fail_oom(f->c);
    return 0;
  }
  f->labels[f->label_count].bound = false;
  f->labels[f->label_count].offset = 0;
  return f->label_count++;
}

static void set_position(Fn * f, const GLECMA_Node * node, uint32_t kind) {
  if (node == NULL) {
    return;
  }
  f->pos_pending = true;
  f->pos_kind = f->c->builtin ? GLECMA_LOCATION_NONE : kind;
  f->pos_source = glecma_node_start(node);
}

static void add_position(Fn * f, uint32_t offset) {
  GLECMA_Unit * u = f->unit;
  if (f->c->builtin && u->position_count != 0) {
    return; /* A built-in has the one entry the table needs, of no kind: nothing of it can be broken on. */
  }
  if (u->position_count != 0 && u->positions[u->position_count - 1u].offset >= offset) {
    return; /* One entry per offset; the first wins. */
  }
  GLECMA_Location loc;
  GLECMA_Position * p = glecma_unit_add_position(u);
  if (p == NULL) {
    fail_oom(f->c);
    return;
  }
  loc.offset = f->pos_source;
  loc.line = 1;
  loc.column = 0;
  if (f->c->builtin) {
    f->pos_source = 0; /* the image says nothing of where its source was */
  } else {
    glecma_source_location(glecma_tree_source(f->c->tree), f->pos_source, &loc);
  }
  p->offset = offset;
  p->line = (uint32_t)loc.line;
  p->column = (uint32_t)loc.column;
  p->kind = f->pos_kind;
  p->source_offset = f->pos_source;
}

/* The built-in dialect's routines run in frames with no function and no environment: what needs either, or the
 * global object, cannot be written in them. */
static bool builtin_forbidden(uint32_t opcode) {
  switch (opcode) {
  case GLECMA_OP_LoadEnv: case GLECMA_OP_LoadEnvChecked: case GLECMA_OP_StoreEnv: case GLECMA_OP_StoreEnvChecked:
  case GLECMA_OP_InitEnv: case GLECMA_OP_PushScope: case GLECMA_OP_CopyScope: case GLECMA_OP_LoadGlobal:
  case GLECMA_OP_LoadGlobalForTypeof: case GLECMA_OP_StoreGlobal: case GLECMA_OP_DeleteGlobal: case GLECMA_OP_CheckGlobalBinding:
  case GLECMA_OP_LoadName: case GLECMA_OP_LoadNameForTypeof: case GLECMA_OP_LoadNameForCall:
  case GLECMA_OP_ResolveName: case GLECMA_OP_LoadResolved: case GLECMA_OP_StoreResolved: case GLECMA_OP_DeleteName: case GLECMA_OP_EnterWith:
  case GLECMA_OP_CreateClosure: case GLECMA_OP_CreateClass: case GLECMA_OP_LoadCallee: case GLECMA_OP_RegExpLiteral:
  case GLECMA_OP_ImportCall: case GLECMA_OP_ImportMeta:
    return true;
  default:
    return false;
  }
}

/* ---- Emitting --------------------------------------------------------------------------------- */

#define NO_OPERAND 0

/* Emits one instruction. A feedback operand is made here: every operand the caller does not know is a slot index
 * of the instruction's own kind. Returns the instruction's offset. */
static uint32_t emit_at(Fn * f, uint32_t opcode, const int64_t * operands, uint32_t min_scale) {
  if (failed(f->c)) {
    return 0;
  }
  GLECMA_Unit * u = f->unit;
  const GLECMA_OpInfo * info = glecma_op_info(opcode);
  uint32_t offset = u->code_size;
  if (f->c->builtin && !f->script && builtin_forbidden(opcode)) {
    fail(f->c, GLECMA_ERR_INVALID, "the built-in dialect has no globals, closures or environments");
    return 0;
  }
  if (f->pos_pending) {
    f->pos_pending = false;
    add_position(f, offset);
  }
  GLECMA_Result r = glecma_unit_emit(u, opcode, operands, min_scale);
  if (r != GLECMA_OK) {
    fail(f->c, r == GLECMA_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_LIMIT, "an instruction does not fit");
    return 0;
  }
  if (info->poll != GLECMA_POLL_NONE) {
    uint32_t * poll = glecma_unit_add_poll(u);
    if (poll == NULL) {
      fail_oom(f->c);
      return offset;
    }
    *poll = offset;
  }
  return offset;
}

/* The feedback slot for an instruction whose last... operand is a site: made on demand. */
static int64_t new_site(Fn * f, uint32_t opcode) {
  const GLECMA_OpInfo * info = glecma_op_info(opcode);
  uint32_t index = f->unit->feedback_count;
  if (glecma_unit_add_feedback(f->unit, info->site) != GLECMA_OK) {
    fail_oom(f->c);
    return 0;
  }
  return index;
}

static uint32_t emit0(Fn * f, uint32_t op) {
  return emit_at(f, op, NULL, 1u);
}

static uint32_t emit1(Fn * f, uint32_t op, int64_t a) {
  int64_t v[1] = {a};
  return emit_at(f, op, v, 1u);
}

static uint32_t emit2(Fn * f, uint32_t op, int64_t a, int64_t b) {
  int64_t v[2] = {a, b};
  return emit_at(f, op, v, 1u);
}

static uint32_t emit3(Fn * f, uint32_t op, int64_t a, int64_t b, int64_t c) {
  int64_t v[3] = {a, b, c};
  return emit_at(f, op, v, 1u);
}

static uint32_t emit4(Fn * f, uint32_t op, int64_t a, int64_t b, int64_t c, int64_t d) {
  int64_t v[4] = {a, b, c, d};
  return emit_at(f, op, v, 1u);
}

static uint32_t emit5(Fn * f, uint32_t op, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e) {
  int64_t v[5] = {a, b, c, d, e};
  return emit_at(f, op, v, 1u);
}

/* The byte position of the jump operand of the instruction at `at`, and its width. */
static bool jump_operand(const GLECMA_Unit * u, uint32_t at, uint32_t * byte, uint32_t * width, uint32_t * index) {
  GLECMA_Instruction in;
  if (!glecma_decode(u->bytes, u->code_size, at, &in)) {
    return false;
  }
  uint32_t b = at + (in.scale == 1u ? 1u : 2u);
  for (uint32_t i = 0; i < in.info->operand_count; i++) {
    if (in.info->operands[i] == GLECMA_OPERAND_JUMP) {
      *byte = b;
      *width = in.scale == 1u ? 2u : 4u;
      *index = i;
      return true;
    }
    b += in.scale;
  }
  return false;
}

static void write_jump(Fn * f, uint32_t at, int64_t displacement) {
  uint32_t byte, width, index;
  if (!jump_operand(f->unit, at, &byte, &width, &index)) {
    fail(f->c, GLECMA_ERR_INTERNAL, "a jump to patch is not a jump");
    return;
  }
  int64_t limit = (int64_t)1 << (8u * width - 1u);
  if (displacement < -limit || displacement >= limit) {
    f->overflow = true;
    return;
  }
  for (uint32_t b = 0; b < width; b++) {
    f->unit->bytes[byte + b] = (uint8_t)((uint64_t)displacement >> (8u * b));
  }
}

static void bind_label(Fn * f, uint32_t label) {
  f->labels[label].bound = true;
  f->labels[label].offset = f->unit->code_size;
}

/* A jump instruction whose target is a label, to be bound later or already bound (a loop head). The operands before
 * the jump are `lead[0 .. n - 2]`, which the caller has made (a feedback slot included). */
static uint32_t jump_with(Fn * f, uint32_t op, const int64_t * lead, uint32_t label) {
  const GLECMA_OpInfo * info = glecma_op_info(op);
  int64_t v[GLECMA_OPERANDS_MAX] = {0};
  uint32_t n = info->operand_count;
  for (uint32_t i = 0; i + 1u < n; i++) {
    v[i] = lead[i];
  }
  if (f->labels[label].bound) {
    /* A backward jump: its displacement is known, and the instruction is as wide as it needs to be. */
    v[n - 1u] = (int64_t)f->labels[label].offset - (int64_t)f->unit->code_size;
    return emit_at(f, op, v, 1u);
  }
  uint32_t at = emit_at(f, op, v, f->wide_jumps ? 2u : 1u);
  if (failed(f->c)) {
    return at;
  }
  if (!glecma_vec_reserve(f->c->allocator, &f->fixups, &f->fixup_capacity, f->fixup_count, 1u, sizeof(Fixup))) {
    fail_oom(f->c);
    return at;
  }
  f->fixups[f->fixup_count].at = at;
  f->fixups[f->fixup_count].label = label;
  f->fixup_count++;
  return at;
}

/* A conditional jump is `JumpIf*(R, FB, JUMP)`: `reg` is its register and its feedback slot is made here; `Jump` and
 * `JumpLoop` take no register. */
static uint32_t jump_to(Fn * f, uint32_t op, int64_t reg, uint32_t label) {
  const GLECMA_OpInfo * info = glecma_op_info(op);
  int64_t lead[GLECMA_OPERANDS_MAX] = {0};
  if (info->operand_count == 3u) {
    lead[0] = reg;
    lead[1] = new_site(f, op);
  }
  return jump_with(f, op, lead, label);
}

static void resolve_fixups(Fn * f) {
  for (uint32_t i = 0; i < f->fixup_count && !failed(f->c); i++) {
    const Label * l = &f->labels[f->fixups[i].label];
    if (!l->bound) {
      fail(f->c, GLECMA_ERR_INTERNAL, "a label was never bound");
      return;
    }
    write_jump(f, f->fixups[i].at, (int64_t)l->offset - (int64_t)f->fixups[i].at);
  }
}

/* ---- Constants and names ---------------------------------------------------------------------- */

static uint32_t add_number(Fn * f, double d) {
  uint64_t bits;
  memcpy(&bits, &d, sizeof(bits));
  GLECMA_Unit * u = f->unit;
  for (uint32_t i = 0; i < u->constant_count; i++) {
    if (u->constants[i].type == GLECMA_CONSTANT_NUMBER && u->constants[i].u.number_bits == bits) {
      return i;
    }
  }
  uint32_t index = u->constant_count;
  GLECMA_Constant * k = glecma_unit_add_constant(u);
  if (k == NULL) {
    fail_oom(f->c);
    return 0;
  }
  k->type = GLECMA_CONSTANT_NUMBER;
  k->u.number_bits = bits;
  return index;
}

static uint32_t add_string_constant(Fn * f, const uint16_t * units, size_t length) {
  GLECMA_Unit * u = f->unit;
  for (uint32_t i = 0; i < u->constant_count; i++) {
    if (u->constants[i].type == GLECMA_CONSTANT_STRING && u->constants[i].u.string.length == length &&
        (length == 0 || memcmp(u->constants[i].u.string.units, units, length * sizeof(uint16_t)) == 0)) {
      return i;
    }
  }
  uint32_t index = u->constant_count;
  GLECMA_Constant * k = glecma_unit_add_constant(u);
  if (k == NULL) {
    fail_oom(f->c);
    return 0;
  }
  k->type = GLECMA_CONSTANT_STRING;
  if (glecma_unit_string(u, &k->u.string, units, length) != GLECMA_OK) {
    fail_oom(f->c);
  }
  return index;
}

/* The unit's name-table index of a name (by analysis symbol, or by text when the name is not one). */
static uint32_t name_index_text(Fn * f, const uint16_t * units, size_t length) {
  GLECMA_Unit * u = f->unit;
  for (uint32_t i = 0; i < u->name_count; i++) {
    if (u->names[i].length == length && (length == 0 || memcmp(u->names[i].units, units, length * sizeof(uint16_t)) == 0)) {
      return i;
    }
  }
  uint32_t index = u->name_count;
  GLECMA_UString * n = glecma_unit_add_name(u);
  if (n == NULL || glecma_unit_string(u, n, units, length) != GLECMA_OK) {
    fail_oom(f->c);
    return 0;
  }
  return index;
}

static uint32_t name_index_symbol(Fn * f, uint32_t symbol) {
  const GLECMA_Analysis * an = f->c->an;
  if (symbol >= f->name_of_symbol_count) {
    return name_index_text(f, an->symbol_units[symbol], an->symbol_lengths[symbol]);
  }
  if (f->name_of_symbol[symbol] == 0) {
    f->name_of_symbol[symbol] = name_index_text(f, an->symbol_units[symbol], an->symbol_lengths[symbol]) + 1u;
  }
  return f->name_of_symbol[symbol] - 1u;
}

static uint32_t name_index_node(Fn * f, const GLECMA_Node * id) {
  const uint16_t * units = NULL;
  size_t length = 0;
  (void)glecma_node_text(id, 0, &units, &length);
  return name_index_text(f, units, length);
}

static uint32_t symbol_of_node(const Compiler * c, const GLECMA_Node * id) {
  const uint16_t * units = NULL;
  size_t length = 0;
  if (!glecma_node_text(id, 0, &units, &length)) {
    return GLECMA_NO_SYMBOL;
  }
  return glecma_analysis_symbol(c->an, units, length);
}

/* ---- Scopes and bindings ----------------------------------------------------------------------- */

static uint64_t scope_key(uint32_t kind, size_t start) {
  return ((uint64_t)start << 8) | kind;
}

static void index_scopes(Compiler * c) {
  const GLECMA_Analysis * an = c->an;
  uint32_t capacity = 16;
  while (capacity < an->scope_count * 2u + 2u) {
    capacity *= 2u;
  }
  c->scope_by_start = gcu_allocator_calloc(c->allocator, capacity, sizeof(uint32_t));
  if (c->scope_by_start == NULL) {
    fail_oom(c);
    return;
  }
  c->scope_by_start_capacity = capacity;
  for (uint32_t i = 0; i < an->scope_count; i++) {
    uint64_t key = scope_key(an->scopes[i].kind, an->scopes[i].start);
    uint32_t at = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (capacity - 1u);
    while (c->scope_by_start[at] != 0) {
      uint32_t other = c->scope_by_start[at] - 1u;
      if (scope_key(an->scopes[other].kind, an->scopes[other].start) == key) {
        break; /* the first wins; two scopes of one kind never start at one offset */
      }
      at = (at + 1u) & (capacity - 1u);
    }
    if (c->scope_by_start[at] == 0) {
      c->scope_by_start[at] = i + 1u;
    }
  }
}

/* The analysis scope that a node of kind `kind` starting at `start` entered. */
static uint32_t find_scope(Compiler * c, uint32_t kind, size_t start) {
  uint64_t key = scope_key(kind, start);
  uint32_t at = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (c->scope_by_start_capacity - 1u);
  while (c->scope_by_start[at] != 0) {
    uint32_t s = c->scope_by_start[at] - 1u;
    if (scope_key(c->an->scopes[s].kind, c->an->scopes[s].start) == key) {
      return s;
    }
    at = (at + 1u) & (c->scope_by_start_capacity - 1u);
  }
  return GLECMA_NO_SCOPE;
}

static bool is_lexical_decl(const GLECMA_Decl * d) {
  return d->kind == GLECMA_BDECL_LET || d->kind == GLECMA_BDECL_CONST || d->kind == GLECMA_BDECL_CLASS ||
      d->kind == GLECMA_BDECL_CLASS_NAME || d->kind == GLECMA_BDECL_IMPORT;
}

/* Whether a read of the binding can find it uninitialized: a let, const or class, a block function, and a parameter
 * of a list that is not simple (clause 10.2.11: each is initialized in turn, so a default can read a later one). */
static bool bind_lexical(const GLECMA_Decl * d, const BindInfo * b) {
  return is_lexical_decl(d) || (d->flags & GLECMA_DF_BLOCK_FUNCTION) != 0 || b->param_tdz != 0;
}

/* The name of a binding kind in the unit's scope table. */
#define BKIND_VAR 0u
#define BKIND_FUNCTION 1u
#define BKIND_LET 2u
#define BKIND_CONST 3u
#define BKIND_CLASS 4u
#define BKIND_PARAM 5u
#define BKIND_FUNCTION_NAME 6u
#define BKIND_CATCH 7u
#define BKIND_ARGUMENTS 8u

static uint8_t binding_kind(const GLECMA_Decl * d) {
  if ((d->flags & GLECMA_DF_BLOCK_FUNCTION) != 0) {
    return BKIND_LET;
  }
  switch (d->kind) {
  case GLECMA_BDECL_LET: return BKIND_LET;
  case GLECMA_BDECL_CONST: return BKIND_CONST;
  case GLECMA_BDECL_IMPORT: return BKIND_CONST; // immutable; linking makes it the other module's binding
  case GLECMA_BDECL_CLASS_NAME: return BKIND_CONST; // a class's inner name: immutable, and in its dead zone until the class is made
  case GLECMA_BDECL_CLASS: return BKIND_CLASS;
  case GLECMA_BDECL_PARAM: return BKIND_PARAM;
  case GLECMA_BDECL_FUNCTION_NAME: return BKIND_FUNCTION_NAME;
  case GLECMA_BDECL_CATCH_PARAM: return BKIND_CATCH;
  case GLECMA_ADECL_ARGUMENTS: return BKIND_ARGUMENTS;
  case GLECMA_BDECL_FUNCTION: return BKIND_FUNCTION;
  default: return BKIND_VAR;
  }
}

/* Environments between the innermost frame and `target`: the `depth` operand of an environment access. */
static uint32_t env_hops_frame(Fn * f, const Frame * target) {
  uint32_t hops = 0;
  for (const Frame * fr = f->top; fr != target; fr = fr->parent) {
    if (fr == NULL) {
      fail(f->c, GLECMA_ERR_INTERNAL, "a binding's environment is not in the chain");
      return 0;
    }
    if (fr->has_env) {
      hops++;
    }
  }
  return hops;
}

/* The `depth` operand of an access to a binding. A binding of the code around a function compiled alone sits in
 * the closure's chain, beyond every environment the function makes. */
static uint32_t bind_hops(Fn * f, const BindInfo * b) {
  return env_hops_frame(f, b->frame) + b->outer_hops;
}

/* Whether a declaration of eval code's top is var-scoped: a var or a top-level function. */
static bool is_eval_var(const GLECMA_Decl * d) {
  return (d->kind == GLECMA_BDECL_VAR || d->kind == GLECMA_BDECL_FUNCTION) && (d->flags & GLECMA_DF_BLOCK_FUNCTION) == 0;
}

static bool decl_visible(const Fn * f, const GLECMA_Decl * d) {
  /* An annex B var exists only in sloppy code. */
  return (d->flags & GLECMA_DF_ANNEX_B_VAR) == 0 || !f->strict;
}

/* The position of the last parameter named `symbol` (a later one of the same name wins), or GLECMA_NO_INDEX. */
static uint32_t param_position(Fn * f, uint32_t symbol) {
  uint32_t found = GLECMA_NO_INDEX;
  for (uint32_t i = 0; i < f->param_total; i++) {
    const GLECMA_Node * p = glecma_node_child(f->params, i);
    if (kind_of(p) == GLECMA_NODE_ASSIGNMENT_PATTERN) {
      p = glecma_node_child(p, 0);
    }
    if (kind_of(p) == GLECMA_NODE_IDENTIFIER && symbol_of_node(f->c, p) == symbol) {
      found = i;
    }
  }
  return found;
}

/* Whether a declaration of the function's own scope is a parameter's binding. A function declared under a parameter's
 * name is stored in that parameter's binding, not in one of its own (clause 10.2.11), so the mapped arguments
 * object shows the function; a list that is not simple is never mapped, and its parameters have a binding each that
 * the list's own instructions fill. */
static bool is_parameter(const Fn * f, const GLECMA_Decl * d) {
  return d->kind == GLECMA_BDECL_PARAM || (!f->param_tdz && (d->flags & GLECMA_DF_PARAM) != 0);
}

static GLECMA_Binding * table_entry(Fn * f, GLECMA_Binding * table, uint32_t * count, uint32_t name_index, uint32_t index,
    uint32_t home, bool tdz, uint32_t kind) {
  (void)f;
  GLECMA_Binding * t = &table[(*count)++];
  t->name = name_index;
  t->index = index;
  t->home = (uint8_t)home;
  t->tdz = tdz ? 1u : 0u;
  t->kind = (uint8_t)kind;
  return t;
}

/* Begins a scope: assigns its bindings a home, and makes the environment when one is needed. The caller owns
 * `fr` (it lives as long as the scope's code is being generated). */
static uint32_t this_symbol(Compiler * c);
static void frame_begin(Fn * f, Frame * fr, uint32_t scope, bool tdz_elision_ok) {
  Compiler * c = f->c;
  const GLECMA_Analysis * an = c->an;
  const GLECMA_ScopeInfo * sc = &an->scopes[scope];
  fr->parent = f->top;
  fr->fn = f;
  fr->scope = scope;
  fr->has_env = false;
  fr->unit_scope = GLECMA_NO_INDEX;
  fr->env_count = 0;
  const bool root = f->script && sc->kind == GLECMA_BSCOPE_SCRIPT;
  const bool module_scope = scope == 0 && c->module;
  const bool global = (root && !c->eval) && !c->module;
  /* Sloppy eval code declares its vars and functions in the caller's VariableEnvironment (clause 19.2.1.1 step 16). */
  const bool eval_vars = root && c->eval && !f->strict;
  const uint32_t marks = c->marks[scope];
  uint32_t eval_var_count = 0;
  const bool mapped_here = f->mapped_arguments && scope == f->scope && f->param_total != 0;
  uint32_t env_bindings = mapped_here ? f->param_total : 0;
  for (uint32_t i = 0; i < sc->decl_count; i++) {
    const GLECMA_Decl * d = &an->decls[an->decl_order[sc->decl_first + i]];
    if (global || !decl_visible(f, d) || (d->kind == GLECMA_BDECL_FUNCTION_NAME && (marks & MARK_NAME_OUT) != 0)) {
      continue;
    }
    if (eval_vars && is_eval_var(d)) {
      eval_var_count++;
      continue;
    }
    if ((d->flags & GLECMA_DF_CAPTURED) != 0 && !(mapped_here && is_parameter(f, d))) {
      env_bindings++;
    }
  }
  /* The Annex B block functions of sloppy eval code, one slot per name. */
  uint32_t annex_count = 0;
  if (eval_vars) {
    for (uint32_t i = 0; i < an->decl_count && !failed(c); i++) {
      const GLECMA_Decl * d = &an->decls[i];
      if ((d->flags & GLECMA_DF_ANNEX_B) == 0 || an->scopes[d->scope].var_scope != scope || c->annex_slot[d->symbol] != 0) {
        continue;
      }
      c->annex_slot[d->symbol] = alloc_slot(f) + 1u;
      emit1(f, GLECMA_OP_LoadUndefined, c->annex_slot[d->symbol] - 1u); /* DeclareEval decides it */
      annex_count++;
    }
  }
  /* The lexical environment of sloppy eval code is its own whatever it holds: DeclareEval starts its checks outside it. */
  const uint32_t star_default_count = module_scope && c->module_default ? 1u : 0u;
  fr->has_env = env_bindings != 0 || (marks & MARK_ENV) != 0 || eval_var_count != 0 || annex_count != 0;
  f->top = fr;
  GLECMA_Binding * table = NULL;
  uint32_t table_count = 0;
  if ((sc->decl_count != 0 || mapped_here || annex_count != 0 || star_default_count != 0) && (fr->has_env || global)) {
    table = glecma_unit_alloc(f->unit,
        sc->decl_count + (mapped_here ? f->param_total : 0u) + annex_count + star_default_count,
        sizeof(GLECMA_Binding));
    if (table == NULL) {
      fail_oom(c);
      return;
    }
  }
  if (mapped_here && table != NULL) {
    /* Environment slot i holds parameter i, for the arguments object to map; a parameter a later one of the same name
     * replaces gets a name no program can write. */
    for (uint32_t i = 0; i < f->param_total && !failed(c); i++) {
      const GLECMA_Node * p = glecma_node_child(f->params, i);
      uint32_t symbol = symbol_of_node(c, p);
      uint32_t name_index;
      if (symbol != GLECMA_NO_SYMBOL && param_position(f, symbol) == i) {
        name_index = name_index_symbol(f, symbol);
      } else {
        uint16_t hidden[3] = {0, (uint16_t)('0' + (i / 10u) % 10u), (uint16_t)('0' + i % 10u)};
        name_index = name_index_text(f, hidden, 3);
      }
      table_entry(f, table, &table_count, name_index, i, GLECMA_HOME_ENVIRONMENT, false, BKIND_PARAM);
    }
    fr->env_count = f->param_total;
  }
  for (uint32_t i = 0; i < sc->decl_count && !failed(c); i++) {
    uint32_t id = an->decl_order[sc->decl_first + i];
    const GLECMA_Decl * d = &an->decls[id];
    if (d->kind == GLECMA_BDECL_FUNCTION_NAME && (marks & MARK_NAME_OUT) != 0) {
      continue; /* its environment is made outside this one */
    }
    BindInfo * b = &c->bind[id];
    memset(b, 0, sizeof(*b));
    if (!decl_visible(f, d)) {
      continue;
    }
    if (eval_vars && is_eval_var(d)) {
      b->home = HOME_EVAL_VAR;
      b->initialized = 1;
      /* An Annex B var is declared only when its function's block passes the checks, by its own entry. */
      if (table != NULL && (d->flags & GLECMA_DF_ANNEX_B_VAR) == 0) {
        table_entry(f, table, &table_count, name_index_symbol(f, d->symbol), f->completion, GLECMA_HOME_SLOT, false,
            binding_kind(d));
      }
      continue;
    }
    const bool param_here = scope == f->scope && is_parameter(f, d);
    b->param_tdz = param_here && f->param_tdz ? 1u : 0u;
    const bool lexical = bind_lexical(d, b);
    if (global) {
      b->home = HOME_GLOBAL;
    } else if (mapped_here && param_here) {
      b->home = HOME_ENV;
      b->index = param_position(f, d->symbol);
      b->frame = fr;
    } else if ((d->flags & GLECMA_DF_CAPTURED) != 0 || module_scope) {
      /* A module's bindings are all in its environment, where another module can be linked to them. */
      b->home = HOME_ENV;
      b->index = fr->env_count++;
      b->frame = fr;
    } else if (param_here) {
      b->home = HOME_SLOT;
      b->index = f->param_tdz ? GLECMA_NO_INDEX : param_position(f, d->symbol);
      if (b->index == GLECMA_NO_INDEX) {
        b->index = alloc_slot(f);
      }
    } else {
      b->home = HOME_SLOT;
      b->index = alloc_slot(f);
    }
    b->initialized = lexical ? 0u : 1u;
    if ((!tdz_elision_ok && lexical) || (d->kind == GLECMA_BDECL_LET && d->symbol == this_symbol(c))) {
      b->no_elide = 1;
    }
    if (table != NULL && !(mapped_here && param_here)) {
      table_entry(f, table, &table_count, name_index_symbol(f, d->symbol), b->index,
          b->home == HOME_SLOT ? GLECMA_HOME_SLOT : GLECMA_HOME_ENVIRONMENT, lexical, binding_kind(d));
    }
  }
  if (star_default_count != 0 && !failed(c)) {
    /* `*default*` (clause 16.2.3.7): the binding an `export default` of no name of its own initializes. */
    static const uint16_t star_default[] = {'*', 'd', 'e', 'f', 'a', 'u', 'l', 't', '*'};
    c->default_index = fr->env_count++;
    if (table != NULL) {
      table_entry(f, table, &table_count, name_index_text(f, star_default, 9), c->default_index, GLECMA_HOME_ENVIRONMENT,
          true, BKIND_CONST);
    }
  }
  for (uint32_t i = 0; table != NULL && annex_count != 0 && i < an->decl_count && !failed(c); i++) {
    const GLECMA_Decl * d = &an->decls[i];
    if ((d->flags & GLECMA_DF_ANNEX_B) == 0 || an->scopes[d->scope].var_scope != scope) {
      continue;
    }
    const uint32_t name = name_index_symbol(f, d->symbol);
    bool listed = false;
    for (uint32_t j = 0; j < table_count; j++) {
      listed = listed || (table[j].kind == GLECMA_BKIND_ANNEX_B && table[j].name == name);
    }
    if (!listed) {
      table_entry(f, table, &table_count, name, c->annex_slot[d->symbol] - 1u, GLECMA_HOME_SLOT, false,
          GLECMA_BKIND_ANNEX_B);
    }
  }
  if (failed(c)) {
    gcu_allocator_free(f->unit->allocator, table); /* no scope holds it yet */
    return;
  }
  if (fr->has_env || global) {
    uint32_t index = f->unit->scope_count;
    GLECMA_UnitScope * us = glecma_unit_add_scope(f->unit);
    if (us == NULL) {
      fail_oom(c);
      gcu_allocator_free(f->unit->allocator, table);
      return;
    }
    us->kind = global ? GLECMA_SCOPE_GLOBAL
        : module_scope ? GLECMA_SCOPE_MODULE
        : (marks & MARK_VAR) != 0 ||
                ((marks & MARK_NOT_VAR) == 0 && (sc->kind == GLECMA_BSCOPE_FUNCTION || sc->kind == GLECMA_BSCOPE_ARROW))
            ? GLECMA_SCOPE_FUNCTION
        : sc->kind == GLECMA_BSCOPE_CATCH ? GLECMA_SCOPE_CATCH
        : GLECMA_SCOPE_BLOCK;
    us->parent = GLECMA_NO_INDEX;
    for (const Frame * p = fr->parent; p != NULL && p->fn == f; p = p->parent) {
      if (p->unit_scope != GLECMA_NO_INDEX) {
        us->parent = p->unit_scope;
        break;
      }
    }
    us->start = 0;
    us->end = 0;
    us->binding_count = table_count;
    us->bindings = table;
    fr->unit_scope = index;
    if (global) {
      return;
    }
    emit1(f, GLECMA_OP_PushScope, index);
    f->env_depth++;
    f->unit->scopes[index].start = f->unit->code_size;
  }
}

/* An environment the analysis has no scope for, which a direct eval needs (clause 10.2.11 steps 20 and 28): a
 * VariableEnvironment for the eval's variables, or a function expression's own name outside one. `decl` is that name's
 * declaration, or GLECMA_NO_DECL. */
static void synthetic_frame(Fn * f, Frame * fr, uint32_t scope, uint32_t kind, uint32_t decl) {
  Compiler * c = f->c;
  fr->parent = f->top;
  fr->fn = f;
  fr->scope = scope;
  fr->has_env = true;
  fr->unit_scope = GLECMA_NO_INDEX;
  fr->env_count = decl != GLECMA_NO_DECL ? 1u : 0u;
  f->top = fr;
  GLECMA_Binding * table = NULL;
  uint32_t table_count = 0;
  if (decl != GLECMA_NO_DECL) {
    const GLECMA_Decl * d = &c->an->decls[decl];
    BindInfo * b = &c->bind[decl];
    memset(b, 0, sizeof(*b));
    b->home = HOME_ENV;
    b->frame = fr;
    b->initialized = 1;
    table = glecma_unit_alloc(f->unit, 1, sizeof(GLECMA_Binding));
    if (table == NULL) {
      fail_oom(c);
      return;
    }
    table_entry(f, table, &table_count, name_index_symbol(f, d->symbol), 0, GLECMA_HOME_ENVIRONMENT, false,
        binding_kind(d));
  }
  const uint32_t index = f->unit->scope_count;
  GLECMA_UnitScope * us = glecma_unit_add_scope(f->unit);
  if (us == NULL) {
    fail_oom(c);
    gcu_allocator_free(f->unit->allocator, table);
    return;
  }
  us->kind = kind;
  us->parent = GLECMA_NO_INDEX;
  for (const Frame * p = fr->parent; p != NULL && p->fn == f; p = p->parent) {
    if (p->unit_scope != GLECMA_NO_INDEX) {
      us->parent = p->unit_scope;
      break;
    }
  }
  us->start = 0;
  us->end = 0;
  us->binding_count = table_count;
  us->bindings = table;
  fr->unit_scope = index;
  emit1(f, GLECMA_OP_PushScope, index);
  f->env_depth++;
  f->unit->scopes[index].start = f->unit->code_size;
}

/* The values bindings begin with: lexical slot bindings are uninitialized until their declaration runs. */
static void frame_initialize_slots(Fn * f, const Frame * fr) {
  const GLECMA_Analysis * an = f->c->an;
  const GLECMA_ScopeInfo * sc = &an->scopes[fr->scope];
  for (uint32_t i = 0; i < sc->decl_count; i++) {
    uint32_t id = an->decl_order[sc->decl_first + i];
    const GLECMA_Decl * d = &an->decls[id];
    const BindInfo * b = &f->c->bind[id];
    if (b->home == HOME_SLOT && bind_lexical(d, b)) {
      emit1(f, GLECMA_OP_LoadUninitialized, b->index);
    }
  }
}

/* Ends a scope on the path that falls out of it. */
static void frame_end(Fn * f, Frame * fr, bool emit_pop) {
  if (fr->has_env) {
    if (fr->unit_scope != GLECMA_NO_INDEX && f->unit->scopes[fr->unit_scope].end == 0) {
      f->unit->scopes[fr->unit_scope].end = f->unit->code_size;
    }
    if (emit_pop) {
      emit0(f, GLECMA_OP_PopScope);
    }
    f->env_depth--;
  } else if (fr->unit_scope != GLECMA_NO_INDEX && f->unit->scopes[fr->unit_scope].end == 0) {
    f->unit->scopes[fr->unit_scope].end = f->unit->code_size;
  }
  f->top = fr->parent;
}

/* ---- Names ------------------------------------------------------------------------------------- */

static uint32_t resolve_decl(Fn * f, uint32_t symbol) {
  const GLECMA_Analysis * an = f->c->an;
  for (uint32_t s = f->top->scope; s != GLECMA_NO_SCOPE; s = an->scopes[s].parent) {
    uint32_t d = glecma_analysis_find(an, s, symbol);
    if (d != GLECMA_NO_DECL && decl_visible(f, &an->decls[d])) {
      return d;
    }
  }
  return GLECMA_NO_DECL;
}

/* Whether a name not declared in the code can be bound by the time a function written here runs: a `with` stands
 * around it, or a sloppy direct eval can add a binding around it. */
static bool inside_dynamic(const Fn * f) {
  const GLECMA_Analysis * an = f->c->an;
  for (uint32_t s = f->top->scope; s != GLECMA_NO_SCOPE; s = an->scopes[s].parent) {
    if (an->scopes[s].kind == GLECMA_BSCOPE_WITH || (f->c->marks[s] & (MARK_LEAKY | MARK_SHADOW)) != 0) {
      return true;
    }
  }
  return f->c->root_dynamic;
}

/* Whether a reference to the name is resolved at run time: a `with`, or an environment a sloppy eval can add to,
 * stands between it and its declaration; the declaration is a sloppy eval's var; or there is no declaration and one
 * could be added by then. */
static bool dynamic_name(const Fn * f, uint32_t symbol) {
  const Compiler * c = f->c;
  const GLECMA_Analysis * an = c->an;
  bool passed = false;
  for (uint32_t s = f->top->scope; s != GLECMA_NO_SCOPE; s = an->scopes[s].parent) {
    uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : glecma_analysis_find(an, s, symbol);
    if (d != GLECMA_NO_DECL && decl_visible(f, &an->decls[d])) {
      const GLECMA_Decl * decl = &an->decls[d];
      if (decl->kind == GLECMA_BDECL_FUNCTION_NAME && (c->marks[s] & MARK_NAME_OUT) != 0) {
        return true;
      }
      return passed || (c->marks[s] & MARK_SHADOW) != 0 || c->bind[d].home == HOME_EVAL_VAR ||
          (c->eval && !c->root_strict && an->scopes[s].kind == GLECMA_BSCOPE_SCRIPT && is_eval_var(decl));
    }
    if (an->scopes[s].kind == GLECMA_BSCOPE_WITH) {
      return true;
    }
    passed = passed || (c->marks[s] & MARK_LEAKY) != 0;
  }
  return passed || c->root_dynamic;
}

static bool dynamic_identifier(const Fn * f, const GLECMA_Node * n) {
  return kind_of(n) == GLECMA_NODE_IDENTIFIER && dynamic_name(f, symbol_of_node(f->c, n));
}

/* A binding is read: its value in a slot (its own, when it has one and `dst` is negative). */
static int32_t load_decl(Fn * f, uint32_t decl, int32_t dst, uint32_t name_symbol) {
  Compiler * c = f->c;
  const GLECMA_Decl * d = &c->an->decls[decl];
  BindInfo * b = &c->bind[decl];
  const bool lexical = bind_lexical(d, b);
  const bool check = lexical && (!b->initialized || b->no_elide);
  switch (b->home) {
  case HOME_SLOT:
    if (check) {
      emit2(f, GLECMA_OP_CheckTdz, b->index, name_index_symbol(f, name_symbol));
    }
    if (dst < 0) {
      return (int32_t)b->index;
    }
    if ((uint32_t)dst != b->index) {
      emit2(f, GLECMA_OP_Mov, dst, b->index);
    }
    return dst;
  case HOME_ENV: {
    uint32_t to = dst >= 0 ? (uint32_t)dst : alloc_slot(f);
    uint32_t hops = bind_hops(f, b);
    emit3(f, check ? GLECMA_OP_LoadEnvChecked : GLECMA_OP_LoadEnv, to, hops, b->index);
    return (int32_t)to;
  }
  case HOME_EVAL_VAR: {
    uint32_t to = dst >= 0 ? (uint32_t)dst : alloc_slot(f);
    emit3(f, GLECMA_OP_LoadName, to, name_index_symbol(f, name_symbol), new_site(f, GLECMA_OP_LoadName));
    return (int32_t)to;
  }
  case HOME_GLOBAL: {
    uint32_t to = dst >= 0 ? (uint32_t)dst : alloc_slot(f);
    emit3(f, GLECMA_OP_LoadGlobal, to, name_index_symbol(f, name_symbol), new_site(f, GLECMA_OP_LoadGlobal));
    return (int32_t)to;
  }
  default:
    fail(c, GLECMA_ERR_INTERNAL, "a binding was read before it was given a home");
    return 0;
  }
}

/* A binding is written: `init` for its declaration's own initialization, which neither checks nor refuses. */
static void store_decl(Fn * f, uint32_t decl, uint32_t src, bool init, uint32_t name_symbol) {
  Compiler * c = f->c;
  const GLECMA_Decl * d = &c->an->decls[decl];
  BindInfo * b = &c->bind[decl];
  const bool lexical = bind_lexical(d, b);
  if (!init) {
    if (d->kind == GLECMA_BDECL_CONST || d->kind == GLECMA_BDECL_CLASS_NAME || d->kind == GLECMA_BDECL_IMPORT) {
      if (lexical && (!b->initialized || b->no_elide)) {
        if (b->home == HOME_SLOT) {
          emit2(f, GLECMA_OP_CheckTdz, b->index, name_index_symbol(f, name_symbol));
        } else if (b->home == HOME_ENV) {
          uint32_t t = alloc_slot(f);
          emit3(f, GLECMA_OP_LoadEnvChecked, t, bind_hops(f, b), b->index);
        }
      }
      emit2(f, GLECMA_OP_ThrowError, 2 /* CONSTANT_ASSIGNMENT */, name_index_symbol(f, name_symbol));
      return;
    }
    if (d->kind == GLECMA_BDECL_FUNCTION_NAME) {
      if (f->strict) {
        emit2(f, GLECMA_OP_ThrowError, 2, name_index_symbol(f, name_symbol));
      }
      return; /* sloppy code ignores the write */
    }
  }
  switch (b->home) {
  case HOME_SLOT:
    if (!init && lexical && (!b->initialized || b->no_elide)) {
      emit2(f, GLECMA_OP_CheckTdz, b->index, name_index_symbol(f, name_symbol));
    }
    if (b->index != src) {
      emit2(f, GLECMA_OP_Mov, b->index, src);
    }
    break;
  case HOME_ENV: {
    uint32_t hops = bind_hops(f, b);
    if (init) {
      emit3(f, GLECMA_OP_InitEnv, hops, b->index, src);
    } else if (lexical && (!b->initialized || b->no_elide)) {
      emit3(f, GLECMA_OP_StoreEnvChecked, hops, b->index, src);
    } else {
      emit3(f, GLECMA_OP_StoreEnv, hops, b->index, src);
    }
    break;
  }
  case HOME_EVAL_VAR: {
    /* The declaration's own write (a function's value) goes to the VariableEnvironment; any other write resolves the
     * name from where it is. */
    const uint32_t mark = f->next_slot;
    const uint32_t base = alloc_slot(f);
    if (init) {
      emit1(f, GLECMA_OP_VarEnv, base);
    } else {
      emit2(f, GLECMA_OP_ResolveName, base, name_index_symbol(f, name_symbol));
    }
    emit3(f, GLECMA_OP_StoreResolved, base, name_index_symbol(f, name_symbol), src);
    f->next_slot = mark;
    break;
  }
  case HOME_GLOBAL:
    if (init && lexical) {
      emit2(f, GLECMA_OP_InitGlobal, name_index_symbol(f, name_symbol), src);
    } else {
      emit3(f, GLECMA_OP_StoreGlobal, name_index_symbol(f, name_symbol), src, new_site(f, GLECMA_OP_StoreGlobal));
    }
    break;
  default:
    fail(c, GLECMA_ERR_INTERNAL, "a binding was written before it was given a home");
    break;
  }
  if (init) {
    b->initialized = 1;
  }
}

/* ---- `this` in a derived constructor ------------------------------------------------------------ */

/* A derived constructor's `this` is a binding of its own, in its dead zone until `super()` returns (clause 10.2.1.2), which
 * an arrow function inside it captures like any other. Its name is `this`, which no program can declare. */
static uint32_t this_symbol(Compiler * c) {
  if (!c->this_sym_set) {
    static const uint16_t name[] = {'t', 'h', 'i', 's'};
    c->this_sym = glecma_analysis_symbol(c->an, name, 4);
    c->this_sym_set = true;
  }
  return c->this_sym;
}

/* Whether the `this` of the code being compiled is that binding: the code of a derived constructor, or of an arrow
 * function inside one (or one compiled alone, which then finds the binding among the names it was given). */
static bool this_is_binding(Fn * f) {
  for (Fn * g = f; g != NULL; g = g->outer) {
    if (g->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR) {
      return true;
    }
    if (!g->arrow) {
      return false;
    }
  }
  return f->arrow;
}

/* Whether `this` is a derived constructor's binding that the code here has no declaration of: eval code in the
 * constructor, or a function read again that was written in eval code. */
static bool this_by_name(const Fn * f) {
  return (f->ctx & GLECMA_CONTEXT_SUPER_CALL) != 0 && (f->c->eval || f->c->root_dynamic);
}

/* The declaration of that binding visible from here, or none. */
static uint32_t this_binding(Fn * f) {
  if (!this_is_binding(f)) {
    return GLECMA_NO_DECL;
  }
  uint32_t symbol = this_symbol(f->c);
  uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
  if (d != GLECMA_NO_DECL) {
    f->c->bind[d].no_elide = 1; // `super()` may be conditional: every read checks
  }
  return d;
}

/* The value of a binding as it is, in its dead zone or not: what `super()` checks before it binds, and what the
 * result of a derived constructor reads. */
static int32_t load_decl_raw(Fn * f, uint32_t decl, int32_t dst) {
  BindInfo * b = &f->c->bind[decl];
  if (b->home == HOME_SLOT) {
    if (dst >= 0 && (uint32_t)dst != b->index) {
      emit2(f, GLECMA_OP_Mov, (uint32_t)dst, b->index);
      return dst;
    }
    return (int32_t)b->index;
  }
  uint32_t to = dst >= 0 ? (uint32_t)dst : alloc_slot(f);
  emit3(f, GLECMA_OP_LoadEnvRaw, to, bind_hops(f, b), b->index);
  return (int32_t)to;
}

static void emit_iterator_result(Fn * f, uint32_t dst, uint32_t value, bool done);
static void emit_exit(Fn * f, uint32_t kind, Target * target, uint32_t src, const GLECMA_Node * node);
static int32_t suspension_expression(Fn * f, const GLECMA_Node * n, int32_t dst);
static GLECMA_Handler * reserve_handler(Fn * f, uint32_t * index, uint32_t kind, uint32_t slot);
static void emit_async_close(Fn * f, uint32_t iter, bool suppress);
static void emit_method_call(Fn * f, uint32_t dst, uint32_t fn, uint32_t this_reg, int32_t arg);
static void emit_await(Fn * f, uint32_t dst, uint32_t value);
static void load_property(Fn * f, uint32_t dst, uint32_t object, const char * name);

/* Returns `src`; a derived constructor's result is made from it first (clause 10.2.2 step 10). */
static void emit_return(Fn * f, uint32_t src, const GLECMA_Node * node) {
  if (f->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR) {
    uint32_t d = this_binding(f);
    if (d != GLECMA_NO_DECL) {
      uint32_t mark = f->next_slot;
      int32_t raw = load_decl_raw(f, d, -1);
      uint32_t t = alloc_slot(f);
      emit3(f, GLECMA_OP_DerivedReturn, t, src, (uint32_t)raw);
      if (node != NULL) {
        set_position(f, node, GLECMA_LOCATION_RETURN);
      }
      emit1(f, GLECMA_OP_Return, t);
      f->next_slot = mark;
      return;
    }
  }
  if ((f->unit->flags & GLECMA_UNIT_GENERATOR) != 0) {
    /* An async generator's driver makes the iterator result of the value; a generator makes its own. */
    uint32_t mark = f->next_slot;
    if ((f->unit->flags & GLECMA_UNIT_ASYNC) == 0) {
      uint32_t result = alloc_slot(f);
      emit_iterator_result(f, result, src, true);
      src = result;
    }
    if (node != NULL) {
      set_position(f, node, GLECMA_LOCATION_RETURN);
    }
    emit1(f, GLECMA_OP_GeneratorReturn, src);
    f->next_slot = mark;
    return;
  }
  if (node != NULL) {
    set_position(f, node, GLECMA_LOCATION_RETURN);
  }
  if ((f->unit->flags & GLECMA_UNIT_ASYNC) != 0) {
    emit2(f, GLECMA_OP_AsyncSettle, src, 0);
    return;
  }
  emit1(f, GLECMA_OP_Return, src);
}

/* ---- Expressions ------------------------------------------------------------------------------- */

static int32_t expr(Fn * f, const GLECMA_Node * node, int32_t dst);
static int32_t tagged_template_value(Fn * f, const GLECMA_Node * n, int32_t dst);
static uint32_t compile_function_kind(Fn * f, const GLECMA_Node * node, uint32_t unit_kind);
static int32_t class_value(Fn * f, const GLECMA_Node * n, int32_t dst, int32_t name_reg);
static uint32_t function_kind_of(const GLECMA_Node * fn, uint32_t method_kind);

static bool arrow_kind(uint32_t kind) {
  return kind == GLECMA_FNKIND_ARROW || kind == GLECMA_FNKIND_ASYNC_ARROW;
}

static uint32_t temp_dst(Fn * f, int32_t dst) {
  return dst >= 0 ? (uint32_t)dst : alloc_slot(f);
}

/* Whether a slot is a temporary of the statement being compiled (a binding's slot is below the statement's mark). */
static bool is_temp(const Fn * f, uint32_t slot, uint32_t stmt_mark) {
  (void)f;
  return slot >= stmt_mark;
}

/* Evaluating `node` has no effect on any variable: what may sit in a binding's own slot across it. */
static bool simple_node(const GLECMA_Node * n) {
  switch (kind_of(n)) {
  case GLECMA_NODE_NUMBER_LITERAL:
  case GLECMA_NODE_STRING_LITERAL:
  case GLECMA_NODE_BOOLEAN_LITERAL:
  case GLECMA_NODE_NULL_LITERAL:
  case GLECMA_NODE_BIGINT_LITERAL:
  case GLECMA_NODE_IDENTIFIER:
  case GLECMA_NODE_THIS_EXPRESSION:
  case GLECMA_NODE_FUNCTION_EXPRESSION:
  case GLECMA_NODE_ARROW_FUNCTION:
    return true;
  default:
    return false;
  }
}

/* The statement mark the temp test uses: the first slot above every binding in scope. */
static uint32_t current_mark(const Fn * f) {
  return f->stmt_mark;
}

static void load_number(Fn * f, uint32_t dst, double d) {
  if (d == floor(d) && fabs(d) <= 2147483647.0 && !(d == 0.0 && __builtin_signbit(d))) {
    emit2(f, GLECMA_OP_LoadInt, dst, (int64_t)d);
  } else {
    emit2(f, GLECMA_OP_LoadConst, dst, add_number(f, d));
  }
}

static void load_string(Fn * f, uint32_t dst, const uint16_t * units, size_t length) {
  emit2(f, GLECMA_OP_LoadConst, dst, add_string_constant(f, units, length));
}

static bool node_is_name(const GLECMA_Node * n, const char * s) {
  if (kind_of(n) != GLECMA_NODE_IDENTIFIER) {
    return false;
  }
  const uint16_t * units;
  size_t length;
  if (!glecma_node_text(n, 0, &units, &length) || length != strlen(s)) {
    return false;
  }
  for (size_t i = 0; i < length; i++) {
    if (units[i] != (uint8_t)s[i]) {
      return false;
    }
  }
  return true;
}

/* The source units of a literal, as written (ASCII for a number), in memory of the allocator's: free it with free_text. */
static uint16_t * source_text(Compiler * c, size_t start, size_t end, size_t * length) {
  GLECMA_SourceCursor cursor;
  *length = 0;
  if (end < start) {
    return NULL;
  }
  uint16_t * buffer = gcu_allocator_malloc(c->allocator, (end - start + 1u) * sizeof(uint16_t));
  if (buffer == NULL) {
    fail_oom(c);
    return NULL;
  }
  glecma_source_cursor_start(&cursor, glecma_tree_source(c->tree));
  if (glecma_source_cursor_seek(&cursor, glecma_tree_source(c->tree), start) != GLECMA_OK) {
    gcu_allocator_free(c->allocator, buffer);
    fail(c, GLECMA_ERR_INTERNAL, "a literal's range is not in the source");
    return NULL;
  }
  uint32_t cp;
  while (cursor.offset < end && glecma_source_cursor_next(&cursor, &cp, NULL)) {
    if (cp > 0xFFFFu) {
      buffer[(*length)++] = (uint16_t)(0xD800u + ((cp - 0x10000u) >> 10));
      buffer[(*length)++] = (uint16_t)(0xDC00u + ((cp - 0x10000u) & 0x3FFu));
    } else {
      buffer[(*length)++] = (uint16_t)cp;
    }
  }
  return buffer;
}

static bool number_value(Compiler * c, const GLECMA_Node * n, double * out) {
  size_t length;
  uint16_t * text = source_text(c, glecma_node_start(n), glecma_node_end(n), &length);
  if (text == NULL) {
    return false;
  }
  uint32_t flags = glecma_node_flags(n);
  GLECMA_Result r = glecma_literal_number(c->allocator, text, length, (flags & GLECMA_NODEF_LEGACY_OCTAL) != 0,
      (flags & GLECMA_NODEF_NON_OCTAL_DECIMAL) != 0, out);
  gcu_allocator_free(c->allocator, text);
  if (r != GLECMA_OK) {
    fail(c, r == GLECMA_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_INTERNAL, "a numeric literal does not read");
    return false;
  }
  return true;
}

static bool int32_literal(const Compiler * c, const GLECMA_Node * n, int64_t * out) {
  if (kind_of(n) != GLECMA_NODE_NUMBER_LITERAL) {
    return false;
  }
  double d;
  if (!number_value((Compiler *)c, n, &d)) {
    return false;
  }
  if (d == floor(d) && fabs(d) <= 2147483647.0 && !(d == 0.0 && __builtin_signbit(d))) {
    *out = (int64_t)d;
    return true;
  }
  return false;
}

/* The operand of an operator by its token operator. */
static uint32_t binary_opcode(uint32_t op) {
  switch (op) {
  case GLECMA_OP_ADD: return GLECMA_OP_Add;
  case GLECMA_OP_SUB: return GLECMA_OP_Sub;
  case GLECMA_OP_MUL: return GLECMA_OP_Mul;
  case GLECMA_OP_DIV: return GLECMA_OP_Div;
  case GLECMA_OP_MOD: return GLECMA_OP_Mod;
  case GLECMA_OP_EXP: return GLECMA_OP_Exp;
  case GLECMA_OP_SHL: return GLECMA_OP_ShiftLeft;
  case GLECMA_OP_SHR: return GLECMA_OP_ShiftRight;
  case GLECMA_OP_USHR: return GLECMA_OP_ShiftRightUnsigned;
  case GLECMA_OP_BIT_AND: return GLECMA_OP_BitAnd;
  case GLECMA_OP_BIT_OR: return GLECMA_OP_BitOr;
  case GLECMA_OP_BIT_XOR: return GLECMA_OP_BitXor;
  case GLECMA_OP_EQ: return GLECMA_OP_Equal;
  case GLECMA_OP_NE: return GLECMA_OP_NotEqual;
  case GLECMA_OP_SEQ: return GLECMA_OP_StrictEqual;
  case GLECMA_OP_SNE: return GLECMA_OP_StrictNotEqual;
  case GLECMA_OP_LT: return GLECMA_OP_LessThan;
  case GLECMA_OP_GT: return GLECMA_OP_GreaterThan;
  case GLECMA_OP_LE: return GLECMA_OP_LessEqual;
  case GLECMA_OP_GE: return GLECMA_OP_GreaterEqual;
  case GLECMA_OP_IN: return GLECMA_OP_In;
  case GLECMA_OP_INSTANCEOF: return GLECMA_OP_InstanceOf;
  default: return 0;
  }
}

/* The immediate form of an operator, when its right operand is a small integer literal. */
static uint32_t immediate_opcode(uint32_t opcode) {
  switch (opcode) {
  case GLECMA_OP_Add: return GLECMA_OP_AddImm;
  case GLECMA_OP_Sub: return GLECMA_OP_SubImm;
  case GLECMA_OP_Mul: return GLECMA_OP_MulImm;
  case GLECMA_OP_BitAnd: return GLECMA_OP_BitAndImm;
  case GLECMA_OP_BitOr: return GLECMA_OP_BitOrImm;
  case GLECMA_OP_ShiftLeft: return GLECMA_OP_ShiftLeftImm;
  case GLECMA_OP_ShiftRight: return GLECMA_OP_ShiftRightImm;
  case GLECMA_OP_LessThan: return GLECMA_OP_LessThanImm;
  case GLECMA_OP_StrictEqual: return GLECMA_OP_StrictEqualImm;
  default: return 0;
  }
}

static void emit_binary(Fn * f, uint32_t opcode, uint32_t dst, uint32_t a, uint32_t b) {
  emit4(f, opcode, dst, a, b, new_site(f, opcode));
}

/* The value of `this` where it is read: the binding of a derived constructor (checked), else the frame's. */
static int32_t this_value(Fn * f, int32_t dst) {
  uint32_t bound = this_binding(f);
  if (bound != GLECMA_NO_DECL) {
    return load_decl(f, bound, dst, this_symbol(f->c));
  }
  uint32_t to = temp_dst(f, dst);
  if (this_by_name(f)) {
    static const uint16_t name[] = {'t', 'h', 'i', 's'};
    emit3(f, GLECMA_OP_LoadName, to, name_index_text(f, name, 4), new_site(f, GLECMA_OP_LoadName));
  } else {
    emit1(f, GLECMA_OP_LoadThis, to);
  }
  return (int32_t)to;
}

static void emit_unary(Fn * f, uint32_t opcode, uint32_t dst, uint32_t a) {
  emit3(f, opcode, dst, a, new_site(f, opcode));
}

/* A reference: what an assignment, an update or a compound assignment reads and writes. */
typedef struct Ref {
  uint32_t kind; /* 0 binding or global, 1 named member, 2 keyed member */
  uint32_t decl; /* GLECMA_NO_DECL for a global */
  uint32_t symbol;
  uint32_t obj;
  uint32_t key;  /* a slot (keyed) or a name index (named) */
  bool is_super; /* `super.x`: `obj` is the slot of `this` */
  uint32_t home_proto; /* of a super reference: the slot of the home object's prototype as it was when the reference was made */
  bool converted; /* the key of a keyed reference is a property key already */
} Ref;

#define REF_NAME 0u
#define REF_DYNAMIC 5u /* A name resolved at run time: `obj` is the slot of the base ResolveName found, `key` the name. */
#define REF_NAMED 1u
#define REF_KEYED 2u
#define REF_PRIVATE 3u /* `o.#x`: `key` is the slot of the private name */

static int32_t identifier_value(Fn * f, const GLECMA_Node * n, int32_t dst, bool for_typeof) {
  uint32_t symbol = symbol_of_node(f->c, n);
  if (dynamic_name(f, symbol)) {
    const uint32_t op = for_typeof ? GLECMA_OP_LoadNameForTypeof : GLECMA_OP_LoadName;
    uint32_t to = temp_dst(f, dst);
    emit3(f, op, to, name_index_node(f, n), new_site(f, op));
    return (int32_t)to;
  }
  uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
  if (d != GLECMA_NO_DECL) {
    return load_decl(f, d, dst, symbol);
  }
  uint32_t to = temp_dst(f, dst);
  if (node_is_name(n, "undefined")) {
    emit1(f, GLECMA_OP_LoadUndefined, to);
    return (int32_t)to;
  }
  uint32_t op = for_typeof ? GLECMA_OP_LoadGlobalForTypeof : GLECMA_OP_LoadGlobal;
  emit3(f, op, to, name_index_node(f, n), new_site(f, op));
  return (int32_t)to;
}

/* The symbol of a private name `#x`: the analysis binds it as the text with its `#`, which no identifier has. */
static uint32_t private_symbol(const Compiler * c, const GLECMA_Node * n) {
  const uint16_t * units = NULL;
  size_t length = 0;
  if (!glecma_node_text(n, 0, &units, &length)) {
    return GLECMA_NO_SYMBOL;
  }
  uint16_t small[128];
  uint16_t * text = small;
  if (length + 1u > sizeof(small) / sizeof(small[0])) {
    text = gcu_allocator_calloc(c->allocator, length + 1u, sizeof(uint16_t));
    if (text == NULL) {
      return GLECMA_NO_SYMBOL;
    }
  }
  text[0] = '#';
  memcpy(text + 1, units, length * sizeof(uint16_t));
  uint32_t symbol = glecma_analysis_symbol(c->an, text, length + 1u);
  if (text != small) {
    gcu_allocator_free(c->allocator, text);
  }
  return symbol;
}

/* The private name `#x` of a class, as a value: the identity its class evaluation made (clause 7.3.30). */
static int32_t private_name_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t symbol = private_symbol(f->c, n);
  uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
  if (d == GLECMA_NO_DECL) {
    if (symbol != GLECMA_NO_SYMBOL && (f->c->eval || f->c->root_dynamic)) {
      /* A private name of a class around the eval code: its binding is in the environments. */
      uint32_t to = temp_dst(f, dst);
      emit3(f, GLECMA_OP_LoadName, to, name_index_symbol(f, symbol), new_site(f, GLECMA_OP_LoadName));
      return (int32_t)to;
    }
    fail(f->c, GLECMA_ERR_INTERNAL, "a private name no class declares");
    return 0;
  }
  return load_decl(f, d, dst, symbol);
}

static bool is_private_member(const GLECMA_Node * member) {
  return (glecma_node_flags(member) & GLECMA_NODEF_COMPUTED) == 0 &&
      kind_of(glecma_node_child(member, 1)) == GLECMA_NODE_PRIVATE_NAME;
}

static bool property_name(Fn * f, const GLECMA_Node * member, uint32_t * name) {
  if ((glecma_node_flags(member) & GLECMA_NODEF_COMPUTED) != 0) {
    return false;
  }
  const GLECMA_Node * p = glecma_node_child(member, 1);
  if (kind_of(p) != GLECMA_NODE_IDENTIFIER) {
    broken(f->c, "a private name");
    return false;
  }
  *name = name_index_node(f, p);
  return true;
}

/* The base of a super reference (clause 13.3.7.3), read once: after a computed key's expression and before anything that is
 * evaluated later, the conversion of the key among it. */
static uint32_t super_base(Fn * f) {
  const uint32_t base = alloc_slot(f);
  emit1(f, GLECMA_OP_GetSuperBase, base);
  return base;
}

/* A computed key of a super reference, as a property key. A null base is a TypeError before the conversion runs script. */
static uint32_t super_key(Fn * f, uint32_t base, uint32_t value) {
  const uint32_t key = alloc_slot(f);
  emit1(f, GLECMA_OP_RequireObjectCoercible, base);
  emit_unary(f, GLECMA_OP_ToPropertyKey, key, value);
  return key;
}

/* `convert_key`: the reference is read and then written (a compound assignment or an update), so a computed key is
 * converted to a property key once, here, and the read and the write use the result (clause 13.15.2 and 13.4). */
static void ref_prepare(Fn * f, const GLECMA_Node * target, bool rhs_simple, bool convert_key, Ref * ref) {
  memset(ref, 0, sizeof(*ref));
  ref->decl = GLECMA_NO_DECL;
  switch (kind_of(target)) {
  case GLECMA_NODE_IDENTIFIER:
    ref->kind = REF_NAME;
    ref->symbol = symbol_of_node(f->c, target);
    if (dynamic_name(f, ref->symbol)) {
      ref->kind = REF_DYNAMIC;
      ref->obj = alloc_slot(f);
      ref->key = name_index_node(f, target);
      emit2(f, GLECMA_OP_ResolveName, ref->obj, ref->key);
      return;
    }
    if (ref->symbol != GLECMA_NO_SYMBOL) {
      ref->decl = resolve_decl(f, ref->symbol);
    }
    return;
  case GLECMA_NODE_MEMBER_EXPRESSION: {
    const GLECMA_Node * obj = glecma_node_child(target, 0);
    const bool super_ref = kind_of(obj) == GLECMA_NODE_SUPER;
    // `super.x` reads `this` first (clause 13.3.7.1), which is a ReferenceError before super() in a derived constructor.
    int32_t o = super_ref ? this_value(f, -1) : expr(f, obj, -1);
    ref->is_super = super_ref;
    if (!is_temp(f, (uint32_t)o, current_mark(f)) && !rhs_simple) {
      uint32_t t = alloc_slot(f);
      emit2(f, GLECMA_OP_Mov, t, o);
      o = (int32_t)t;
    }
    ref->obj = (uint32_t)o;
    uint32_t name;
    if (is_private_member(target)) {
      ref->kind = REF_PRIVATE;
      ref->key = (uint32_t)private_name_value(f, glecma_node_child(target, 1), -1);
    } else if (property_name(f, target, &name)) {
      ref->kind = REF_NAMED;
      ref->key = name;
      ref->home_proto = super_ref ? super_base(f) : 0;
    } else if ((glecma_node_flags(target) & GLECMA_NODEF_COMPUTED) != 0) {
      const GLECMA_Node * k = glecma_node_child(target, 1);
      int32_t kv = expr(f, k, -1);
      if (!is_temp(f, (uint32_t)kv, current_mark(f)) && !rhs_simple) {
        uint32_t t = alloc_slot(f);
        emit2(f, GLECMA_OP_Mov, t, kv);
        kv = (int32_t)t;
      }
      ref->home_proto = super_ref ? super_base(f) : 0;
      if (convert_key && super_ref) {
        kv = (int32_t)super_key(f, ref->home_proto, (uint32_t)kv);
        ref->converted = true;
      } else if (convert_key) {
        // The base is checked before the key is converted: a null base is a TypeError whatever the key's conversion does.
        emit1(f, GLECMA_OP_RequireObjectCoercible, ref->obj);
        uint32_t t = alloc_slot(f);
        emit_unary(f, GLECMA_OP_ToPropertyKey, t, (uint32_t)kv);
        kv = (int32_t)t;
        ref->converted = true;
      }
      ref->kind = REF_KEYED;
      ref->key = (uint32_t)kv;
    }
    return;
  }
  case GLECMA_NODE_CALL_EXPRESSION: {
    /* A call as the target of an assignment, an update or a for-in or for-of head (Annex B.3.6, web compatibility; the
     * parser refuses it in strict code): the call runs, then the reference is invalid, a ReferenceError at run time,
     * before anything on the right is evaluated and before the call's value is read. What follows is unreachable. */
    (void)expr(f, target, -1);
    emit2(f, GLECMA_OP_ThrowError, 24 /* INVALID_ASSIGNMENT_TARGET */, name_index_text(f, (const uint16_t[]){'c', 'a', 'l', 'l'}, 4));
    ref->kind = REF_KEYED;
    ref->obj = 0;
    ref->key = 0;
    return;
  }
  default:
    broken(f->c, "a destructuring assignment target");
    return;
  }
}

/* The read of a property: of `obj`, or, with `base`, of a super reference whose `this` is `obj`. */
static void emit_get(Fn * f, bool keyed, uint32_t to, uint32_t obj, const uint32_t * base, uint32_t key) {
  if (base != NULL) {
    const uint32_t op = keyed ? GLECMA_OP_GetSuperKeyed : GLECMA_OP_GetSuperNamed;
    emit5(f, op, to, obj, *base, key, new_site(f, op));
    return;
  }
  const uint32_t op = keyed ? GLECMA_OP_GetKeyed : GLECMA_OP_GetNamed;
  emit4(f, op, to, obj, key, new_site(f, op));
}

static int32_t ref_get(Fn * f, const Ref * ref, const GLECMA_Node * target, int32_t dst) {
  switch (ref->kind) {
  case REF_DYNAMIC: {
    uint32_t to = temp_dst(f, dst);
    emit3(f, GLECMA_OP_LoadResolved, to, ref->obj, ref->key);
    return (int32_t)to;
  }
  case REF_NAME: {
    if (ref->decl != GLECMA_NO_DECL) {
      return load_decl(f, ref->decl, dst, ref->symbol);
    }
    return identifier_value(f, target, dst, false);
  }
  case REF_NAMED: {
    uint32_t to = temp_dst(f, dst);
    emit_get(f, false, to, ref->obj, ref->is_super ? &ref->home_proto : NULL, ref->key);
    return (int32_t)to;
  }
  case REF_PRIVATE: {
    uint32_t to = temp_dst(f, dst);
    emit4(f, GLECMA_OP_GetPrivate, to, ref->obj, ref->key, new_site(f, GLECMA_OP_GetPrivate));
    return (int32_t)to;
  }
  default: {
    uint32_t to = temp_dst(f, dst);
    emit_get(f, true, to, ref->obj, ref->is_super ? &ref->home_proto : NULL, ref->key);
    return (int32_t)to;
  }
  }
}

static void ref_put(Fn * f, const Ref * ref, const GLECMA_Node * target, uint32_t src) {
  switch (ref->kind) {
  case REF_DYNAMIC:
    emit3(f, GLECMA_OP_StoreResolved, ref->obj, ref->key, src);
    return;
  case REF_NAME:
    if (ref->decl != GLECMA_NO_DECL) {
      store_decl(f, ref->decl, src, false, ref->symbol);
    } else {
      emit3(f, GLECMA_OP_StoreGlobal, name_index_node(f, target), src, new_site(f, GLECMA_OP_StoreGlobal));
    }
    return;
  case REF_NAMED: {
    if (ref->is_super) {
      emit5(f, GLECMA_OP_SetSuperNamed, ref->obj, ref->home_proto, ref->key, src, new_site(f, GLECMA_OP_SetSuperNamed));
    } else {
      emit4(f, GLECMA_OP_SetNamed, ref->obj, ref->key, src, new_site(f, GLECMA_OP_SetNamed));
    }
    return;
  }
  case REF_PRIVATE:
    emit4(f, GLECMA_OP_SetPrivate, ref->obj, ref->key, src, new_site(f, GLECMA_OP_SetPrivate));
    return;
  default: {
    if (ref->is_super) {
      // ToPropertyKey of `super[key]` comes after the right-hand side is evaluated (clause 13.15.2 step 1.e).
      const uint32_t key = ref->converted ? ref->key : super_key(f, ref->home_proto, ref->key);
      emit5(f, GLECMA_OP_SetSuperKeyed, ref->obj, ref->home_proto, key, src, new_site(f, GLECMA_OP_SetSuperKeyed));
      return;
    }
    emit4(f, GLECMA_OP_SetKeyed, ref->obj, ref->key, src, new_site(f, GLECMA_OP_SetKeyed));
    return;
  }
  }
}

static bool anonymous_function(const GLECMA_Node * n) {
  uint32_t k = kind_of(n);
  if (k == GLECMA_NODE_ARROW_FUNCTION) {
    return true;
  }
  if (k == GLECMA_NODE_CLASS_EXPRESSION) {
    return glecma_node_child(n, 0) == NULL;
  }
  return k == GLECMA_NODE_FUNCTION_EXPRESSION && glecma_node_child(n, 0) == NULL;
}

/* A function's closure, named when the name is known here. `name` is the node whose text names it, or NULL. */
static int32_t closure_value(Fn * f, const GLECMA_Node * fn, int32_t dst, const uint16_t * name_units, size_t name_length,
    bool named) {
  if (kind_of(fn) == GLECMA_NODE_CLASS_EXPRESSION) {
    // A class takes its name in its own definition (clause 15.7.14), so that a static member called `name` stays.
    uint32_t to = temp_dst(f, dst);
    uint32_t mark = f->next_slot;
    int32_t name_reg = -1;
    if (named) {
      name_reg = (int32_t)alloc_slot(f);
      load_string(f, (uint32_t)name_reg, name_units, name_length);
    }
    (void)class_value(f, fn, (int32_t)to, name_reg);
    f->next_slot = mark;
    return (int32_t)to;
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t constant = compile_function_kind(f, fn, function_kind_of(fn, 0));
  if (failed(f->c)) {
    return (int32_t)to;
  }
  emit3(f, GLECMA_OP_CreateClosure, to, constant, new_site(f, GLECMA_OP_CreateClosure));
  if (named) {
    uint32_t mark = f->next_slot;
    uint32_t n = alloc_slot(f);
    load_string(f, n, name_units, name_length);
    emit3(f, GLECMA_OP_SetFunctionName, to, n, 0);
    f->next_slot = mark;
  }
  return (int32_t)to;
}

/* IsIdentifierRef (clause 8.4.4) of the target of an assignment, or of an element of an assignment pattern: an
 * identifier in parentheses is a target and is no IdentifierRef, so it names no function. The tree has no node for the
 * parentheses; `whole` is the node that begins with the target as it was written, so the two then begin apart. */
static bool names_a_function(const GLECMA_Node * target, const GLECMA_Node * whole) {
  return kind_of(target) == GLECMA_NODE_IDENTIFIER && glecma_node_start(target) == glecma_node_start(whole);
}

/* An expression that is an anonymous function takes the name of what it is assigned to (clause 8.4.5). */
static int32_t named_expr(Fn * f, const GLECMA_Node * value, int32_t dst, const uint16_t * name, size_t length) {
  if (anonymous_function(value)) {
    return closure_value(f, value, dst, name, length, true);
  }
  return expr(f, value, dst);
}

/* ---- Destructuring ------------------------------------------------------------------------------ */

/* How the leaves of a pattern are written (clauses 8.6.2, 13.15.5 and 14.3.3):
 *   PAT_ASSIGN  an assignment pattern: each leaf is a reference (an identifier, a member, or a nested pattern),
 *               resolved before the value it receives is read;
 *   PAT_VAR     a var declaration's binding pattern: each leaf assigns the var binding;
 *   PAT_INIT    a lexical declaration, a parameter or a catch parameter: each leaf initializes its binding. */
#define PAT_ASSIGN 0u
#define PAT_VAR 1u
#define PAT_INIT 2u

static bool literal_key(Fn * f, const GLECMA_Node * key, uint32_t * name, int32_t * reg, bool * is_name);
static GLECMA_Handler * reserve_handler(Fn * f, uint32_t * index, uint32_t kind, uint32_t slot);
static void pattern_bind(Fn * f, const GLECMA_Node * pattern, uint32_t src, uint32_t mode);
static bool text_of(const GLECMA_Node * n, size_t index, const uint16_t ** units, size_t * length);

/* One element of a pattern, between its parts: the target (with the reference an assignment target is resolved to
 * before the value is read), the default, and whether the target is itself a pattern. */
typedef struct PatTarget {
  const GLECMA_Node * target;
  const GLECMA_Node * dflt;
  bool names; ///< The target names an anonymous function that is its default.
  bool nested;
  bool has_ref;
  Ref ref;
} PatTarget;

static bool is_pattern_node(const GLECMA_Node * n) {
  uint32_t k = kind_of(n);
  return k == GLECMA_NODE_ARRAY_PATTERN || k == GLECMA_NODE_OBJECT_PATTERN;
}

/* Starts an element: in an assignment pattern a target that is not a pattern is evaluated to a reference now (its
 * object and key, in the order of the clause), before the value is read. */
static void pat_begin(Fn * f, const GLECMA_Node * element, uint32_t mode, PatTarget * t) {
  memset(t, 0, sizeof(*t));
  t->target = element;
  if (kind_of(element) == GLECMA_NODE_ASSIGNMENT_PATTERN) {
    t->target = glecma_node_child(element, 0);
    t->dflt = glecma_node_child(element, 1);
    t->names = names_a_function(t->target, element);
  }
  t->nested = is_pattern_node(t->target);
  if (!t->nested && (mode == PAT_ASSIGN || (mode == PAT_VAR && dynamic_identifier(f, t->target)))) {
    // A var binding pattern inside `with` resolves each name as an assignment does (clause 8.6.2).
    ref_prepare(f, t->target, false, false, &t->ref);
    t->has_ref = true;
  }
}

/* A binding identifier of a pattern receives `src`. */
static void bind_identifier(Fn * f, const GLECMA_Node * id, uint32_t src, uint32_t mode) {
  Compiler * c = f->c;
  uint32_t symbol = symbol_of_node(c, id);
  uint32_t decl = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
  if (decl == GLECMA_NO_DECL) {
    fail(c, GLECMA_ERR_INTERNAL, "a declared name has no declaration");
    return;
  }
  store_decl(f, decl, src, mode == PAT_INIT, symbol);
}

/* The element receives the value in slot `v`: its default when the value is undefined, then the target. */
static void pat_value(Fn * f, PatTarget * t, uint32_t v, uint32_t mode) {
  if (t->dflt != NULL) {
    uint32_t skip = new_label(f);
    uint32_t mark = f->next_slot;
    jump_to(f, GLECMA_OP_JumpIfNotUndefined, v, skip);
    const uint16_t * units = NULL;
    size_t length = 0;
    if (t->names) {
      (void)text_of(t->target, 0, &units, &length);
      (void)named_expr(f, t->dflt, (int32_t)v, units, length);
    } else {
      (void)expr(f, t->dflt, (int32_t)v);
    }
    bind_label(f, skip);
    f->next_slot = mark;
  }
  if (t->nested) {
    pattern_bind(f, t->target, v, mode);
  } else if (t->has_ref) {
    ref_put(f, &t->ref, t->target, v);
  } else {
    bind_identifier(f, t->target, v, mode);
  }
}

/* IteratorStepValue into slot `v` for one element, as the clause makes it with the iterator record's [[Done]]: the
 * flag is set before the step, so a step that throws leaves the iterator finished (it is not closed), and cleared once
 * the step has given a value. An iterator already done, or one that finishes now, leaves `v` undefined. */
static void pattern_step(Fn * f, uint32_t v, uint32_t iter, uint32_t next, uint32_t done, bool clear_value) {
  uint32_t skip = new_label(f);
  if (clear_value) {
    emit1(f, GLECMA_OP_LoadUndefined, v);
  }
  jump_to(f, GLECMA_OP_JumpIfTrue, done, skip);
  emit1(f, GLECMA_OP_LoadTrue, done);
  int64_t lead[GLECMA_OPERANDS_MAX] = {v, iter, next};
  jump_with(f, GLECMA_OP_IteratorStep, lead, skip);
  emit1(f, GLECMA_OP_LoadFalse, done);
  bind_label(f, skip);
}

/* An array pattern (clauses 13.15.5.5 and 8.6.3): the iterator of the value, each element in turn, and the iterator
 * closed at the end unless it has finished. An abrupt completion of any element (a default, a reference, a
 * nested pattern, a setter) closes it, with the error of the closing dropped. The body is under a handler of kind
 * finally, which also catches a generator's return. */
static void array_pattern(Fn * f, const GLECMA_Node * pat, uint32_t src, uint32_t mode) {
  Compiler * c = f->c;
  uint32_t mark = f->next_slot;
  uint32_t iter = alloc_slot(f), next = alloc_slot(f), done = alloc_slot(f), hold = alloc_slot(f);
  size_t count = glecma_node_child_count(pat);
  emit3(f, GLECMA_OP_GetIterator, iter, next, src);
  emit1(f, GLECMA_OP_LoadFalse, done);
  uint32_t hi = 0;
  if (count != 0 && reserve_handler(f, &hi, GLECMA_HANDLER_FINALLY, hold) == NULL) {
    return;
  }
  uint32_t start = f->unit->code_size;
  /* A `return` reached from inside an element (a generator resumed with one at a `yield`) closes the iterator as
   * any abrupt completion does, with what `return` does then not dropped (clause 7.4.11). */
  FinCtx fin;
  memset(&fin, 0, sizeof(fin));
  fin.outer = f->fin;
  fin.serial = f->serial++;
  fin.env_depth = f->env_depth;
  fin.sel = alloc_slot(f);
  fin.val = alloc_slot(f);
  fin.entry = new_label(f);
  f->fin = &fin;
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * child = glecma_node_child(pat, i);
    uint32_t inner = f->next_slot;
    if (child == NULL) {
      pattern_step(f, alloc_slot(f), iter, next, done, false);
    } else if (kind_of(child) == GLECMA_NODE_REST_ELEMENT) {
      PatTarget t;
      pat_begin(f, glecma_node_child(child, 0), mode, &t);
      uint32_t arr = alloc_slot(f), item = alloc_slot(f);
      emit3(f, GLECMA_OP_NewArray, arr, 0, new_site(f, GLECMA_OP_NewArray));
      uint32_t head = new_label(f), end = new_label(f);
      bind_label(f, head);
      jump_to(f, GLECMA_OP_JumpIfTrue, done, end);
      emit1(f, GLECMA_OP_LoadTrue, done);
      int64_t lead[GLECMA_OPERANDS_MAX] = {item, iter, next};
      jump_with(f, GLECMA_OP_IteratorStep, lead, end);
      emit1(f, GLECMA_OP_LoadFalse, done);
      emit2(f, GLECMA_OP_ArrayPush, arr, item);
      jump_to(f, GLECMA_OP_JumpLoop, 0, head);
      bind_label(f, end);
      pat_value(f, &t, arr, mode);
    } else {
      PatTarget t;
      pat_begin(f, child, mode, &t);
      uint32_t v = alloc_slot(f);
      pattern_step(f, v, iter, next, done, true);
      pat_value(f, &t, v, mode);
    }
    f->next_slot = inner;
  }
  uint32_t end = f->unit->code_size;
  f->fin = fin.outer;
  bool protects = count != 0 && end != start;
  uint32_t after = new_label(f), rethrow = new_label(f);
  jump_to(f, GLECMA_OP_JumpIfTrue, done, after);
  emit2(f, GLECMA_OP_IteratorClose, iter, 0);
  jump_to(f, GLECMA_OP_Jump, 0, after);
  if (protects) {
    GLECMA_Handler * h = &f->unit->handlers[hi];
    h->end = end;
    h->target = f->unit->code_size;
    jump_to(f, GLECMA_OP_JumpIfTrue, done, rethrow);
    emit2(f, GLECMA_OP_IteratorClose, iter, 1);
    bind_label(f, rethrow);
    emit1(f, GLECMA_OP_Rethrow, hold);
  } else if (count != 0) {
    f->unit->handler_count--;
  }
  if (fin.exit_count != 0) {
    jump_to(f, GLECMA_OP_Jump, 0, after);
    bind_label(f, fin.entry);
    uint32_t closed = new_label(f);
    jump_to(f, GLECMA_OP_JumpIfTrue, done, closed);
    emit2(f, GLECMA_OP_IteratorClose, iter, 0);
    bind_label(f, closed);
    emit_exit(f, FIN_RETURN, NULL, fin.val, NULL);
  }
  gcu_allocator_free(c->allocator, fin.exits);
  bind_label(f, after);
  f->next_slot = mark;
}

/* An object pattern (clauses 13.15.5.4 and 14.3.3.3): the value must not be null or undefined; each property is read
 * in order, a computed key converted once, and a rest element takes the own enumerable properties left. */
static void object_pattern(Fn * f, const GLECMA_Node * pat, uint32_t src, uint32_t mode) {
  Compiler * c = f->c;
  uint32_t mark = f->next_slot;
  size_t count = glecma_node_child_count(pat);
  emit1(f, GLECMA_OP_RequireObjectCoercible, src);
  bool rest = count != 0 && kind_of(glecma_node_child(pat, count - 1u)) == GLECMA_NODE_REST_ELEMENT;
  uint32_t props = (uint32_t)(rest ? count - 1u : count);
  uint32_t excluded = rest && props != 0 ? alloc_slots(f, props) : 0;
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * child = glecma_node_child(pat, i);
    uint32_t inner = f->next_slot;
    if (kind_of(child) == GLECMA_NODE_REST_ELEMENT) {
      PatTarget t;
      pat_begin(f, glecma_node_child(child, 0), mode, &t);
      uint32_t o = alloc_slot(f);
      emit2(f, GLECMA_OP_NewObject, o, new_site(f, GLECMA_OP_NewObject));
      emit4(f, GLECMA_OP_CopyDataProperties, o, src, excluded, props);
      pat_value(f, &t, o, mode);
    } else {
      const GLECMA_Node * key = glecma_node_child(child, 0);
      const GLECMA_Node * value = glecma_node_child(child, 1);
      uint32_t name = 0, kreg = 0;
      bool is_name = false;
      if ((glecma_node_flags(child) & GLECMA_NODEF_COMPUTED) != 0) {
        int32_t kv = expr(f, key, -1);
        kreg = rest ? excluded + (uint32_t)i : alloc_slot(f);
        emit_unary(f, GLECMA_OP_ToPropertyKey, kreg, (uint32_t)kv);
      } else {
        int32_t reg = 0;
        if (!literal_key(f, key, &name, &reg, &is_name)) {
          return;
        }
        kreg = (uint32_t)reg;
      }
      PatTarget t;
      pat_begin(f, value, mode, &t);
      uint32_t v = alloc_slot(f);
      if (is_name) {
        emit4(f, GLECMA_OP_GetNamed, v, src, name, new_site(f, GLECMA_OP_GetNamed));
      } else {
        emit4(f, GLECMA_OP_GetKeyed, v, src, kreg, new_site(f, GLECMA_OP_GetKeyed));
      }
      if (rest && (glecma_node_flags(child) & GLECMA_NODEF_COMPUTED) == 0) {
        if (is_name) {
          load_string(f, excluded + (uint32_t)i, f->unit->names[name].units, f->unit->names[name].length);
        } else {
          emit_unary(f, GLECMA_OP_ToPropertyKey, excluded + (uint32_t)i, kreg);
        }
      }
      pat_value(f, &t, v, mode);
    }
    f->next_slot = inner;
  }
  f->next_slot = mark;
}

/* The pattern receives the value in slot `src`, which the caller keeps unchanged until this returns. */
static void pattern_bind(Fn * f, const GLECMA_Node * pattern, uint32_t src, uint32_t mode) {
  if (!check_stack(f->c)) {
    return;
  }
  if (kind_of(pattern) == GLECMA_NODE_ARRAY_PATTERN) {
    array_pattern(f, pattern, src, mode);
  } else {
    object_pattern(f, pattern, src, mode);
  }
}

static int32_t binary_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t opcode = binary_opcode(glecma_node_operator(n));
  const GLECMA_Node * l = glecma_node_child(n, 0);
  const GLECMA_Node * r = glecma_node_child(n, 1);
  if (kind_of(l) == GLECMA_NODE_PRIVATE_NAME) {
    // `#x in o` (clause 13.10.1): a brand check, which is the presence of the private element and no property lookup.
    int32_t b = expr(f, r, -1);
    int32_t pn = private_name_value(f, l, -1);
    uint32_t to = temp_dst(f, dst);
    emit4(f, GLECMA_OP_HasPrivate, to, (uint32_t)b, (uint32_t)pn, new_site(f, GLECMA_OP_HasPrivate));
    return (int32_t)to;
  }
  if (opcode == 0) {
    broken(f->c, "a binary operator");
    return 0;
  }
  int32_t a = expr(f, l, -1);
  if (!is_temp(f, (uint32_t)a, current_mark(f)) && !simple_node(r)) {
    uint32_t t = alloc_slot(f);
    emit2(f, GLECMA_OP_Mov, t, a);
    a = (int32_t)t;
  }
  int64_t imm;
  uint32_t imm_op = immediate_opcode(opcode);
  if (imm_op != 0 && int32_literal(f->c, r, &imm)) {
    uint32_t to = temp_dst(f, dst);
    emit4(f, imm_op, to, a, imm, new_site(f, imm_op));
    return (int32_t)to;
  }
  int32_t b = expr(f, r, -1);
  uint32_t to = temp_dst(f, dst);
  emit_binary(f, opcode, to, (uint32_t)a, (uint32_t)b);
  return (int32_t)to;
}

static int32_t logical_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t op = glecma_node_operator(n);
  uint32_t end = new_label(f);
  (void)expr(f, glecma_node_child(n, 0), (int32_t)to);
  uint32_t jump = op == GLECMA_OP_AND ? GLECMA_OP_JumpIfFalse : op == GLECMA_OP_OR ? GLECMA_OP_JumpIfTrue : GLECMA_OP_JumpIfNotNullish;
  jump_to(f, jump, to, end);
  (void)expr(f, glecma_node_child(n, 1), (int32_t)to);
  bind_label(f, end);
  return (int32_t)to;
}

static int32_t conditional_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  uint32_t other = new_label(f), end = new_label(f);
  int32_t t = expr(f, glecma_node_child(n, 0), -1);
  jump_to(f, GLECMA_OP_JumpIfFalse, (uint32_t)t, other);
  f->next_slot = mark;
  (void)expr(f, glecma_node_child(n, 1), (int32_t)to);
  jump_to(f, GLECMA_OP_Jump, 0, end);
  bind_label(f, other);
  f->next_slot = mark;
  (void)expr(f, glecma_node_child(n, 2), (int32_t)to);
  bind_label(f, end);
  return (int32_t)to;
}

static int32_t assignment_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  const GLECMA_Node * target = glecma_node_child(n, 0);
  const GLECMA_Node * value = glecma_node_child(n, 1);
  uint32_t op = glecma_node_operator(n);
  uint32_t tk = kind_of(target);
  if (is_pattern_node(target) && op == GLECMA_OP_NONE) {
    // A destructuring assignment (clause 13.15.2): the right-hand side is evaluated, then taken apart; the value of
    // the expression is the right-hand side. A binding the pattern writes must not change what it reads from.
    uint32_t to = temp_dst(f, dst);
    uint32_t mark = f->next_slot;
    int32_t v = expr(f, value, -1);
    if (!is_temp(f, (uint32_t)v, current_mark(f))) {
      uint32_t t = alloc_slot(f);
      emit2(f, GLECMA_OP_Mov, t, v);
      v = (int32_t)t;
    }
    pattern_bind(f, target, (uint32_t)v, PAT_ASSIGN);
    if (to != (uint32_t)v) {
      emit2(f, GLECMA_OP_Mov, to, v);
    }
    f->next_slot = mark;
    return (int32_t)to;
  }
  if (tk != GLECMA_NODE_IDENTIFIER && tk != GLECMA_NODE_MEMBER_EXPRESSION && tk != GLECMA_NODE_CALL_EXPRESSION) {
    broken(f->c, "a destructuring assignment");
    return 0;
  }
  Ref ref;
  ref_prepare(f, target, simple_node(value), op != GLECMA_OP_NONE, &ref);
  if (failed(f->c)) {
    return 0;
  }
  const uint16_t * name = NULL;
  size_t name_length = 0;
  const bool names = names_a_function(target, n);
  if (names) {
    (void)glecma_node_text(target, 0, &name, &name_length);
  }
  if (op == GLECMA_OP_NONE) {
    bool resolved_slot = false;
    uint32_t resolved = 0;
    if (ref.kind == REF_NAME && ref.decl == GLECMA_NO_DECL && f->strict && !simple_node(value)) {
      // The reference is resolved before the right-hand side runs (clause 13.15.2): in strict code an unresolvable one
      // stays unresolvable for PutValue, even if the right-hand side creates the global, and the ReferenceError comes
      // after the right-hand side has run.
      resolved = alloc_slot(f);
      resolved_slot = true;
      emit2(f, GLECMA_OP_CheckGlobalBinding, resolved, name_index_node(f, target));
    }
    int32_t v = names ? named_expr(f, value, -1, name, name_length) : expr(f, value, -1);
    if (resolved_slot) {
      uint32_t found = new_label(f);
      jump_to(f, GLECMA_OP_JumpIfTrue, resolved, found);
      emit2(f, GLECMA_OP_ThrowError, 0 /* NOT_DEFINED */, name_index_node(f, target));
      bind_label(f, found);
    }
    ref_put(f, &ref, target, (uint32_t)v);
    if (dst >= 0 && (uint32_t)dst != (uint32_t)v) {
      emit2(f, GLECMA_OP_Mov, dst, v);
      return dst;
    }
    return v;
  }
  if (op == GLECMA_OP_AND || op == GLECMA_OP_OR || op == GLECMA_OP_NULLISH) {
    uint32_t to = temp_dst(f, dst);
    uint32_t end = new_label(f);
    (void)ref_get(f, &ref, target, (int32_t)to);
    uint32_t jump = op == GLECMA_OP_AND ? GLECMA_OP_JumpIfFalse : op == GLECMA_OP_OR ? GLECMA_OP_JumpIfTrue : GLECMA_OP_JumpIfNotNullish;
    jump_to(f, jump, to, end);
    int32_t v = names ? named_expr(f, value, (int32_t)to, name, name_length) : expr(f, value, (int32_t)to);
    (void)v;
    ref_put(f, &ref, target, to);
    bind_label(f, end);
    return (int32_t)to;
  }
  uint32_t opcode = binary_opcode(op);
  if (opcode == 0) {
    broken(f->c, "a compound assignment operator");
    return 0;
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t cur = alloc_slot(f);
  (void)ref_get(f, &ref, target, (int32_t)cur);
  int64_t imm;
  uint32_t imm_op = immediate_opcode(opcode);
  if (imm_op != 0 && int32_literal(f->c, value, &imm)) {
    emit4(f, imm_op, to, cur, imm, new_site(f, imm_op));
  } else {
    int32_t b = expr(f, value, -1);
    emit_binary(f, opcode, to, cur, (uint32_t)b);
  }
  ref_put(f, &ref, target, to);
  return (int32_t)to;
}

static int32_t update_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  const GLECMA_Node * target = glecma_node_child(n, 0);
  uint32_t tk = kind_of(target);
  if (tk != GLECMA_NODE_IDENTIFIER && tk != GLECMA_NODE_MEMBER_EXPRESSION && tk != GLECMA_NODE_CALL_EXPRESSION) {
    broken(f->c, "an update of a pattern");
    return 0;
  }
  bool prefix = (glecma_node_flags(n) & GLECMA_NODEF_PREFIX) != 0;
  uint32_t op = glecma_node_operator(n) == GLECMA_OP_INC ? GLECMA_OP_Increment : GLECMA_OP_Decrement;
  Ref ref;
  ref_prepare(f, target, true, true, &ref);
  if (failed(f->c)) {
    return 0;
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t cur = alloc_slot(f);
  (void)ref_get(f, &ref, target, (int32_t)cur);
  if (prefix) {
    emit_unary(f, op, to, cur);
    ref_put(f, &ref, target, to);
    return (int32_t)to;
  }
  /* Postfix: the old value, as a number, is the result. */
  emit_unary(f, GLECMA_OP_ToNumeric, to, cur);
  uint32_t next = alloc_slot(f);
  emit_unary(f, op, next, to);
  ref_put(f, &ref, target, next);
  return (int32_t)to;
}

static int32_t unary_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  const GLECMA_Node * a = glecma_node_child(n, 0);
  uint32_t op = glecma_node_operator(n);
  switch (op) {
  case GLECMA_OP_NEG: {
    int64_t imm;
    if (kind_of(a) == GLECMA_NODE_NUMBER_LITERAL) {
      double d;
      if (number_value(f->c, a, &d)) {
        uint32_t to = temp_dst(f, dst);
        load_number(f, to, -d);
        return (int32_t)to;
      }
    }
    (void)imm;
    int32_t v = expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    emit_unary(f, GLECMA_OP_Negate, to, (uint32_t)v);
    return (int32_t)to;
  }
  case GLECMA_OP_PLUS: {
    int32_t v = expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    emit_unary(f, GLECMA_OP_ToNumber, to, (uint32_t)v);
    return (int32_t)to;
  }
  case GLECMA_OP_NOT: {
    int32_t v = expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    emit_unary(f, GLECMA_OP_LogicalNot, to, (uint32_t)v);
    return (int32_t)to;
  }
  case GLECMA_OP_BIT_NOT: {
    int32_t v = expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    emit_unary(f, GLECMA_OP_BitNot, to, (uint32_t)v);
    return (int32_t)to;
  }
  case GLECMA_OP_VOID: {
    (void)expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    emit1(f, GLECMA_OP_LoadUndefined, to);
    return (int32_t)to;
  }
  case GLECMA_OP_TYPEOF: {
    int32_t v = kind_of(a) == GLECMA_NODE_IDENTIFIER ? identifier_value(f, a, -1, true) : expr(f, a, -1);
    uint32_t to = temp_dst(f, dst);
    if (f->c->builtin) {
      // The dialect's `typeof` is the edition's Type(v): Annex B.3.6 changes the operator for programs only.
      emit2(f, GLECMA_OP_IntrinsicTypeOf, to, (uint32_t)v);
      return (int32_t)to;
    }
    emit_unary(f, GLECMA_OP_TypeOf, to, (uint32_t)v);
    return (int32_t)to;
  }
  case GLECMA_OP_DELETE: {
    uint32_t to = temp_dst(f, dst);
    uint32_t k = kind_of(a);
    if (k == GLECMA_NODE_IDENTIFIER) {
      uint32_t symbol = symbol_of_node(f->c, a);
      uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
      if (dynamic_name(f, symbol)) {
        emit2(f, GLECMA_OP_DeleteName, to, name_index_node(f, a));
      } else if (d != GLECMA_NO_DECL) {
        emit1(f, GLECMA_OP_LoadFalse, to);
      } else {
        emit2(f, GLECMA_OP_DeleteGlobal, to, name_index_node(f, a));
      }
      return (int32_t)to;
    }
    if (k == GLECMA_NODE_MEMBER_EXPRESSION) {
      const GLECMA_Node * obj = glecma_node_child(a, 0);
      if (kind_of(obj) == GLECMA_NODE_SUPER) {
        // `delete super.x` reads `this` (a ReferenceError in a derived constructor before super()), evaluates a computed
        // key, and is a ReferenceError in any case (clause 13.5.1.2).
        (void)this_value(f, -1);
        if ((glecma_node_flags(a) & GLECMA_NODEF_COMPUTED) != 0) {
          (void)expr(f, glecma_node_child(a, 1), -1);
        }
        emit2(f, GLECMA_OP_ThrowError, 25 /* DELETE_SUPER_PROPERTY */, name_index_text(f, (const uint16_t[]){'s', 'u', 'p', 'e', 'r'}, 5));
        return (int32_t)temp_dst(f, dst);
      }
      int32_t o = expr(f, obj, -1);
      uint32_t name;
      if (property_name(f, a, &name)) {
        emit3(f, GLECMA_OP_DeleteNamed, to, o, name);
      } else {
        int32_t key = expr(f, glecma_node_child(a, 1), -1);
        emit3(f, GLECMA_OP_DeleteKeyed, to, o, key);
      }
      return (int32_t)to;
    }
    (void)expr(f, a, -1);
    emit1(f, GLECMA_OP_LoadTrue, to);
    return (int32_t)to;
  }
  default:
    broken(f->c, "a unary operator");
    return 0;
  }
}

static bool text_of(const GLECMA_Node * n, size_t index, const uint16_t ** units, size_t * length) {
  *units = NULL;
  *length = 0;
  return n != NULL && glecma_node_text(n, index, units, length);
}

/* The BigInt constant of a literal. */
static uint32_t add_bigint(Fn * f, const GLECMA_Node * n) {
  Compiler * c = f->c;
  size_t length;
  uint16_t * text = source_text(c, glecma_node_start(n), glecma_node_end(n), &length);
  if (text == NULL) {
    return 0;
  }
  uint32_t * words = NULL;
  uint32_t count = 0;
  GLECMA_Result r = glecma_literal_bigint(c->allocator, text, length, &words, &count);
  gcu_allocator_free(c->allocator, text);
  if (r != GLECMA_OK) {
    fail(c, r == GLECMA_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_INTERNAL, "a BigInt literal does not read");
    return 0;
  }
  uint32_t index = f->unit->constant_count;
  GLECMA_Constant * k = glecma_unit_add_constant(f->unit);
  if (k == NULL) {
    gcu_allocator_free(c->allocator, words);
    fail_oom(c);
    return 0;
  }
  k->type = GLECMA_CONSTANT_BIGINT;
  k->u.bigint.negative = 0;
  k->u.bigint.count = count;
  k->u.bigint.words = words;
  return index;
}

static int32_t member_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  const GLECMA_Node * obj = glecma_node_child(n, 0);
  if (kind_of(obj) == GLECMA_NODE_SUPER) {
    uint32_t to = temp_dst(f, dst);
    uint32_t mark = f->next_slot;
    int32_t th = this_value(f, -1);
    uint32_t name;
    if ((glecma_node_flags(n) & GLECMA_NODEF_COMPUTED) == 0) {
      if (!property_name(f, n, &name)) {
        return 0;
      }
      const uint32_t base = super_base(f);
      emit_get(f, false, to, (uint32_t)th, &base, name);
    } else {
      int32_t k = expr(f, glecma_node_child(n, 1), -1);
      const uint32_t base = super_base(f);
      emit_get(f, true, to, (uint32_t)th, &base, super_key(f, base, (uint32_t)k));
    }
    f->next_slot = mark;
    return (int32_t)to;
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  int32_t o = expr(f, obj, -1);
  if ((glecma_node_flags(n) & GLECMA_NODEF_OPTIONAL) != 0) {
    if (f->chain_nullish == NO_LABEL) {
      fail(f->c, GLECMA_ERR_INTERNAL, "an optional member outside a chain");
      return 0;
    }
    jump_to(f, GLECMA_OP_JumpIfNullish, o, f->chain_nullish);
  }
  uint32_t name;
  if ((glecma_node_flags(n) & GLECMA_NODEF_COMPUTED) == 0) {
    if (kind_of(glecma_node_child(n, 1)) == GLECMA_NODE_PRIVATE_NAME) {
      int32_t pn = private_name_value(f, glecma_node_child(n, 1), -1);
      emit4(f, GLECMA_OP_GetPrivate, to, o, (uint32_t)pn, new_site(f, GLECMA_OP_GetPrivate));
    } else {
      (void)property_name(f, n, &name);
      emit4(f, GLECMA_OP_GetNamed, to, o, name, new_site(f, GLECMA_OP_GetNamed));
    }
  } else {
    int32_t k = expr(f, glecma_node_child(n, 1), -1);
    emit4(f, GLECMA_OP_GetKeyed, to, o, k, new_site(f, GLECMA_OP_GetKeyed));
  }
  f->next_slot = mark;
  return (int32_t)to;
}

static int32_t intrinsic_call(Fn * f, const GLECMA_Node * n, int32_t dst);

/* The arguments of a call as one array, when one of them is a spread (clause 13.3.8.1 ArgumentListEvaluation): each is
 * evaluated in turn, a spread element's iterable is iterated into the array as it is reached, and the call then takes
 * its arguments from the array. `from` is the index of the first argument among the children of `n`. */
static void spread_array(Fn * f, const GLECMA_Node * n, size_t from, uint32_t arr) {
  size_t total = glecma_node_child_count(n);
  emit3(f, GLECMA_OP_NewArray, arr, total - from, new_site(f, GLECMA_OP_NewArray));
  for (size_t i = from; i < total && !failed(f->c); i++) {
    const GLECMA_Node * e = glecma_node_child(n, i);
    uint32_t inner = f->next_slot;
    if (kind_of(e) == GLECMA_NODE_SPREAD_ELEMENT) {
      int32_t v = expr(f, glecma_node_child(e, 0), -1);
      emit2(f, GLECMA_OP_ArraySpread, arr, v);
    } else {
      int32_t v = expr(f, e, -1);
      emit2(f, GLECMA_OP_ArrayPush, arr, v);
    }
    f->next_slot = inner;
  }
}

/* A call of `count` values from `first` (with a `this` first when `with_this`), in `to` or as the unit's result. */
static void emit_call(Fn * f, bool tail, bool with_this, uint32_t to, uint32_t fn_reg, uint32_t first, uint32_t count) {
  if (tail) {
    const uint32_t op = with_this ? GLECMA_OP_TailCallWithThis : GLECMA_OP_TailCall;
    emit4(f, op, fn_reg, first, count, new_site(f, op));
  } else {
    const uint32_t op = with_this ? GLECMA_OP_CallWithThis : GLECMA_OP_Call;
    emit5(f, op, to, fn_reg, first, count, new_site(f, op));
  }
}

/* A list of names, each its code units, sorted and without duplicates: what a direct eval can see. */
typedef struct NameList {
  GLECMA_PrivateName * names; ///< Without their `#`.
  uint32_t count, capacity;
} NameList;

static int name_compare(const GLECMA_PrivateName * a, const uint16_t * units, uint32_t length) {
  const uint32_t n = a->length < length ? a->length : length;
  for (uint32_t i = 0; i < n; i++) {
    if (a->units[i] != units[i]) {
      return a->units[i] < units[i] ? -1 : 1;
    }
  }
  return a->length < length ? -1 : a->length > length ? 1 : 0;
}

static void name_list_add(Compiler * c, NameList * list, const uint16_t * units, uint32_t length) {
  uint32_t at = 0;
  while (at < list->count && name_compare(&list->names[at], units, length) < 0) {
    at++;
  }
  if (at < list->count && name_compare(&list->names[at], units, length) == 0) {
    return;
  }
  if (list->count == list->capacity) {
    const uint32_t capacity = list->capacity != 0 ? list->capacity * 2u : 8u;
    GLECMA_PrivateName * names = gcu_allocator_realloc(c->allocator, list->names, capacity * sizeof(*names));
    if (names == NULL) {
      fail_oom(c);
      return;
    }
    list->names = names;
    list->capacity = capacity;
  }
  memmove(&list->names[at + 1u], &list->names[at], (list->count - at) * sizeof(*list->names));
  list->names[at] = (GLECMA_PrivateName){units, length, 0};
  list->count++;
}

/* The private names visible from the analysis scope `scope` outward, and those of the code around the compile. */
static void visible_private_names(Compiler * c, uint32_t scope, NameList * list) {
  const GLECMA_Analysis * an = c->an;
  for (uint32_t s = scope; s != GLECMA_NO_SCOPE && !failed(c); s = an->scopes[s].parent) {
    const GLECMA_ScopeInfo * sc = &an->scopes[s];
    for (uint32_t i = 0; i < sc->decl_count && !failed(c); i++) {
      const uint32_t symbol = an->decls[an->decl_order[sc->decl_first + i]].symbol;
      if (an->symbol_lengths[symbol] > 1u && an->symbol_units[symbol][0] == '#') {
        name_list_add(c, list, an->symbol_units[symbol] + 1, an->symbol_lengths[symbol] - 1u);
      }
    }
  }
  for (uint32_t i = 0; i < c->outer_private_count && !failed(c); i++) {
    name_list_add(c, list, c->outer_private[i].units, c->outer_private[i].length);
  }
}

/* The string constant a DirectEval names: the context flags the eval code inherits (clause 19.2.1.1 steps 5 to 11),
 * then each private name it may write, each followed by U+0000, which no name holds. */
static uint32_t eval_site_constant(Fn * f) {
  Compiler * c = f->c;
  NameList list = {NULL, 0, 0};
  visible_private_names(c, f->top->scope, &list);
  size_t length = 1u;
  for (uint32_t i = 0; i < list.count; i++) {
    length += (size_t)list.names[i].length + 1u;
  }
  uint16_t * units = gcu_allocator_malloc(c->allocator, length * sizeof(*units));
  uint32_t index = 0;
  if (units == NULL) {
    fail_oom(c);
  } else {
    units[0] = (uint16_t)((f->ctx & (GLECMA_CONTEXT_NEW_TARGET | GLECMA_CONTEXT_SUPER_PROPERTY |
        GLECMA_CONTEXT_SUPER_CALL | GLECMA_CONTEXT_FIELD_INITIALIZER)) | (f->strict ? GLECMA_CONTEXT_STRICT : 0u));
    size_t at = 1u;
    for (uint32_t i = 0; i < list.count; i++) {
      memcpy(units + at, list.names[i].units, list.names[i].length * sizeof(*units));
      at += list.names[i].length;
      units[at++] = 0;
    }
    index = add_string_constant(f, units, length);
  }
  gcu_allocator_free(c->allocator, units);
  gcu_allocator_free(c->allocator, list.names);
  return index;
}

/* A call written `eval(...)` (clause 13.3.6.1 step 6): it is a direct eval when what the name holds is %eval%, which is
 * known only when it runs. The callee and the arguments are evaluated once; %eval% takes the first of them, and anything
 * else is called as any callee is. */
static int32_t direct_eval_call(Fn * f, const GLECMA_Node * n, int32_t dst, bool tail, bool spread) {
  Compiler * c = f->c;
  const GLECMA_Node * callee = glecma_node_child(n, 0);
  const uint32_t argc = (uint32_t)(glecma_node_child_count(n) - 1u);
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  const bool with_this = dynamic_identifier(f, callee);
  uint32_t first = alloc_slots(f, (spread ? 0u : argc) + (with_this ? 1u : 0u));
  uint32_t fn_reg = alloc_slot(f);
  if (with_this) {
    emit4(f, GLECMA_OP_LoadNameForCall, fn_reg, first, name_index_node(f, callee), new_site(f, GLECMA_OP_LoadNameForCall));
  } else {
    (void)expr(f, callee, (int32_t)fn_reg);
  }
  uint32_t args = 0;
  const uint32_t values = first + (with_this ? 1u : 0u);
  if (spread) {
    args = alloc_slot(f);
    spread_array(f, n, 1u, args);
  } else {
    for (uint32_t i = 0; i < argc; i++) {
      (void)expr(f, glecma_node_child(n, i + 1u), (int32_t)(values + i));
    }
  }
  uint32_t not_eval = new_label(f), end = new_label(f);
  jump_to(f, GLECMA_OP_JumpIfNotEval, fn_reg, not_eval);
  uint32_t arg = spread ? args : values;
  if (!spread && argc == 0u) {
    arg = alloc_slot(f);
    emit1(f, GLECMA_OP_LoadUndefined, arg);
  }
  const uint32_t site = eval_site_constant(f);
  set_position(f, n, GLECMA_LOCATION_CALL);
  emit4(f, GLECMA_OP_DirectEval, to, arg, site, spread ? 1u : 0u);
  if (tail) {
    emit1(f, GLECMA_OP_Return, to); /* %eval% is no tail call: its value is the unit's (clause 15.10.3) */
  } else {
    jump_to(f, GLECMA_OP_Jump, 0, end);
  }
  bind_label(f, not_eval);
  if (failed(c)) {
    return (int32_t)to;
  }
  if (spread) {
    uint32_t this_reg = first;
    if (!with_this) {
      this_reg = alloc_slot(f);
      emit1(f, GLECMA_OP_LoadUndefined, this_reg);
    }
    set_position(f, n, GLECMA_LOCATION_CALL);
    if (tail) {
      emit4(f, GLECMA_OP_TailCallSpread, fn_reg, this_reg, args, new_site(f, GLECMA_OP_TailCallSpread));
    } else {
      emit5(f, GLECMA_OP_CallSpread, to, fn_reg, this_reg, args, new_site(f, GLECMA_OP_CallSpread));
    }
  } else {
    set_position(f, n, GLECMA_LOCATION_CALL);
    emit_call(f, tail, with_this, to, fn_reg, first, argc + (with_this ? 1u : 0u));
  }
  bind_label(f, end);
  f->next_slot = mark;
  return (int32_t)to;
}

static int32_t call_value(Fn * f, const GLECMA_Node * n, int32_t dst, bool is_new) {
  Compiler * c = f->c;
  const bool tail = f->tail_call;
  f->tail_call = false;
  const GLECMA_Node * callee = glecma_node_child(n, 0);
  size_t total = glecma_node_child_count(n);
  uint32_t argc = (uint32_t)(total - 1u);
  uint32_t ck = kind_of(callee);
  if (ck == GLECMA_NODE_INTRINSIC_NAME || (is_new && kind_of(callee) == GLECMA_NODE_INTRINSIC_NAME)) {
    if (!c->builtin || is_new) {
      fail(c, GLECMA_ERR_INVALID, is_new ? "an intrinsic is called, not constructed" : "an intrinsic name outside the built-in mode");
      return 0;
    }
    return intrinsic_call(f, n, dst);
  }
  bool spread = false;
  for (size_t i = 1; i < total; i++) {
    if (kind_of(glecma_node_child(n, i)) == GLECMA_NODE_SPREAD_ELEMENT) {
      spread = true;
    }
  }
  if (ck == GLECMA_NODE_SUPER) {
    // super(...) (clause 13.3.7.1): construct the parent constructor with the new target, then bind the result as
    // `this`, which a second call finds bound.
    uint32_t bound = this_binding(f);
    if (bound == GLECMA_NO_DECL && !this_by_name(f)) {
      fail(c, GLECMA_ERR_INTERNAL, "super() outside a derived constructor");
      return 0;
    }
    uint32_t to = temp_dst(f, dst);
    uint32_t mark = f->next_slot;
    uint32_t result = alloc_slot(f);
    if (spread) {
      uint32_t array = alloc_slot(f);
      spread_array(f, n, 1u, array);
      set_position(f, n, GLECMA_LOCATION_CALL);
      emit3(f, GLECMA_OP_SuperCallSpread, result, array, new_site(f, GLECMA_OP_SuperCallSpread));
    } else {
      uint32_t first = alloc_slots(f, argc);
      for (uint32_t i = 0; i < argc; i++) {
        (void)expr(f, glecma_node_child(n, i + 1u), (int32_t)(first + i));
      }
      set_position(f, n, GLECMA_LOCATION_CALL);
      emit4(f, GLECMA_OP_SuperCall, result, first, argc, new_site(f, GLECMA_OP_SuperCall));
    }
    if (bound == GLECMA_NO_DECL) {
      emit1(f, GLECMA_OP_BindThisByName, result);
    } else {
      int32_t raw = load_decl_raw(f, bound, -1);
      emit1(f, GLECMA_OP_BindThis, (uint32_t)raw);
      store_decl(f, bound, result, true, this_symbol(c));
    }
    // The fields and private methods of the class are added to the object super() made (clause 13.3.7.1 step 10).
    emit1(f, GLECMA_OP_InitializeInstanceElements, result);
    if (to != result) {
      emit2(f, GLECMA_OP_Mov, to, result);
    }
    f->next_slot = mark;
    return (int32_t)to;
  }
  if (!is_new && !c->builtin && ck == GLECMA_NODE_IDENTIFIER && node_is_name(callee, "eval") &&
      (glecma_node_flags(n) & GLECMA_NODEF_OPTIONAL) == 0) {
    return direct_eval_call(f, n, dst, tail, spread);
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  bool simple_args = true;
  for (size_t i = 1; i < total; i++) {
    if (!simple_node(glecma_node_child(n, i))) {
      simple_args = false;
    }
  }
  uint32_t fn_reg, first, count;
  uint32_t spread_args = 0;
  bool with_this = false;
  // A callee that is a member expression keeps its object as the `this` of the call; so does a parenthesized optional
  // chain that ends in one ((a?.b)(), clause 13.3.6.1), whose short circuit gives an undefined function to call.
  const GLECMA_Node * member = ck == GLECMA_NODE_MEMBER_EXPRESSION ? callee : NULL;
  bool wrapped = false;
  if (!is_new && ck == GLECMA_NODE_OPTIONAL_CHAIN && glecma_node_child_count(callee) == 1 &&
      kind_of(glecma_node_child(callee, 0)) == GLECMA_NODE_MEMBER_EXPRESSION) {
    member = glecma_node_child(callee, 0);
    wrapped = true;
  }
  if (!is_new && member != NULL) {
    with_this = true;
    first = alloc_slots(f, (spread ? 0u : argc) + 1u);
    fn_reg = alloc_slot(f);
    uint32_t saved_nullish = f->chain_nullish, nullish = NO_LABEL, end = NO_LABEL;
    if (wrapped) {
      nullish = new_label(f);
      end = new_label(f);
      f->chain_nullish = nullish;
    }
    const bool super_member = kind_of(glecma_node_child(member, 0)) == GLECMA_NODE_SUPER;
    // super.m(...) calls the method with `this` as the receiver (clause 13.3.7.1).
    (void)(super_member ? this_value(f, (int32_t)first) : expr(f, glecma_node_child(member, 0), (int32_t)first));
    if ((glecma_node_flags(member) & GLECMA_NODEF_OPTIONAL) != 0) {
      if (f->chain_nullish == NO_LABEL) {
        fail(c, GLECMA_ERR_INTERNAL, "an optional member outside a chain");
        return 0;
      }
      jump_to(f, GLECMA_OP_JumpIfNullish, first, f->chain_nullish);
    }
    uint32_t name;
    if ((glecma_node_flags(member) & GLECMA_NODEF_COMPUTED) == 0) {
      if (kind_of(glecma_node_child(member, 1)) == GLECMA_NODE_PRIVATE_NAME) {
        int32_t pn = private_name_value(f, glecma_node_child(member, 1), -1);
        emit4(f, GLECMA_OP_GetPrivate, fn_reg, first, (uint32_t)pn, new_site(f, GLECMA_OP_GetPrivate));
      } else {
        (void)property_name(f, member, &name);
        const uint32_t base = super_member ? super_base(f) : 0;
        emit_get(f, false, fn_reg, first, super_member ? &base : NULL, name);
      }
    } else {
      int32_t k = expr(f, glecma_node_child(member, 1), -1);
      const uint32_t base = super_member ? super_base(f) : 0;
      emit_get(f, true, fn_reg, first, super_member ? &base : NULL, super_member ? super_key(f, base, (uint32_t)k) : (uint32_t)k);
    }
    if (wrapped) {
      f->chain_nullish = saved_nullish;
      jump_to(f, GLECMA_OP_Jump, 0, end);
      bind_label(f, nullish);
      emit1(f, GLECMA_OP_LoadUndefined, first);
      emit1(f, GLECMA_OP_LoadUndefined, fn_reg);
      bind_label(f, end);
    }
    if ((glecma_node_flags(n) & GLECMA_NODEF_OPTIONAL) != 0) {
      if (f->chain_nullish == NO_LABEL) {
        fail(c, GLECMA_ERR_INTERNAL, "an optional call outside a chain");
        return 0;
      }
      jump_to(f, GLECMA_OP_JumpIfNullish, fn_reg, f->chain_nullish); // a?.b?.(): an absent method is not called
    }
    count = argc + 1u;
    if (spread) {
      spread_args = alloc_slot(f);
      spread_array(f, n, 1u, spread_args);
    } else {
      for (uint32_t i = 0; i < argc; i++) {
        (void)expr(f, glecma_node_child(n, i + 1u), (int32_t)(first + 1u + i));
      }
    }
  } else if (!is_new && dynamic_identifier(f, callee)) {
    // The call's `this` is the object of the `with` the name was found in (clause 13.3.6.2).
    with_this = true;
    first = alloc_slots(f, (spread ? 0u : argc) + 1u);
    fn_reg = alloc_slot(f);
    const uint32_t name = name_index_node(f, callee);
    emit4(f, GLECMA_OP_LoadNameForCall, fn_reg, first, name, new_site(f, GLECMA_OP_LoadNameForCall));
    if ((glecma_node_flags(n) & GLECMA_NODEF_OPTIONAL) != 0) {
      if (f->chain_nullish == NO_LABEL) {
        fail(c, GLECMA_ERR_INTERNAL, "an optional call outside a chain");
        return 0;
      }
      jump_to(f, GLECMA_OP_JumpIfNullish, fn_reg, f->chain_nullish);
    }
    count = argc + 1u;
    if (spread) {
      spread_args = alloc_slot(f);
      spread_array(f, n, 1u, spread_args);
    } else {
      for (uint32_t i = 0; i < argc; i++) {
        (void)expr(f, glecma_node_child(n, i + 1u), (int32_t)(first + 1u + i));
      }
    }
  } else {
    int32_t fv = expr(f, callee, -1);
    if (!is_temp(f, (uint32_t)fv, current_mark(f)) && !simple_args) {
      uint32_t t = alloc_slot(f);
      emit2(f, GLECMA_OP_Mov, t, fv);
      fv = (int32_t)t;
    }
    if (!is_new && (glecma_node_flags(n) & GLECMA_NODEF_OPTIONAL) != 0) {
      if (f->chain_nullish == NO_LABEL) {
        fail(c, GLECMA_ERR_INTERNAL, "an optional call outside a chain");
        return 0;
      }
      jump_to(f, GLECMA_OP_JumpIfNullish, fv, f->chain_nullish);
    }
    fn_reg = (uint32_t)fv;
    first = alloc_slots(f, spread ? 0u : argc);
    count = argc;
    if (spread) {
      spread_args = alloc_slot(f);
      spread_array(f, n, 1u, spread_args);
    } else {
      for (uint32_t i = 0; i < argc; i++) {
        (void)expr(f, glecma_node_child(n, i + 1u), (int32_t)(first + i));
      }
    }
  }
  if (spread) {
    if (is_new) {
      set_position(f, n, GLECMA_LOCATION_CALL);
      emit4(f, GLECMA_OP_ConstructSpread, to, fn_reg, spread_args, new_site(f, GLECMA_OP_ConstructSpread));
    } else {
      /* A call with no member object has an undefined `this`. */
      uint32_t this_reg = first;
      if (!with_this) {
        this_reg = alloc_slot(f);
        emit1(f, GLECMA_OP_LoadUndefined, this_reg);
      }
      set_position(f, n, GLECMA_LOCATION_CALL);
      if (tail) {
        emit4(f, GLECMA_OP_TailCallSpread, fn_reg, this_reg, spread_args, new_site(f, GLECMA_OP_TailCallSpread));
      } else {
        emit5(f, GLECMA_OP_CallSpread, to, fn_reg, this_reg, spread_args, new_site(f, GLECMA_OP_CallSpread));
      }
    }
    f->next_slot = mark;
    return (int32_t)to;
  }
  if (is_new) {
    set_position(f, n, GLECMA_LOCATION_CALL);
    emit5(f, GLECMA_OP_Construct, to, fn_reg, first, count, new_site(f, GLECMA_OP_Construct));
  } else {
    set_position(f, n, GLECMA_LOCATION_CALL);
    emit_call(f, tail, with_this, to, fn_reg, first, count);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

/* ---- The built-in dialect's intrinsics ------------------------------------------------------- */

/* `%Name(arguments)` in the built-in mode is one privileged instruction. The pattern says how the arguments map to
 * the instruction's operands:
 *   the first character is `W` when the instruction writes a value (its result is the expression's) and `-`
 *   when it writes none (the expression is undefined);
 *   then one character per operand written as an argument: `v` a value, `i` an id (a number literal, or a string
 *   literal naming one: an intrinsic of the realm's list, an error of errors.def, a kernel), `f` the flags of
 *   DefinePropertyOrThrow (a number literal);
 *   a trailing `*` takes every remaining argument into the instruction's range. */
typedef struct IntrinsicForm {
  const char * name;
  uint32_t opcode;
  const char * pattern;
} IntrinsicForm;

static const IntrinsicForm intrinsic_forms[] = {
  {"ToObject", GLECMA_OP_IntrinsicToObject, "Wv"},
  {"TypeOf", GLECMA_OP_IntrinsicTypeOf, "Wv"},
  {"IsArray", GLECMA_OP_IntrinsicIsArray, "Wv"},
  {"ToLength", GLECMA_OP_IntrinsicToLength, "Wv"},
  {"ToPropertyKey", GLECMA_OP_IntrinsicToPropertyKey, "Wv"},
  {"ToPrimitive", GLECMA_OP_IntrinsicToPrimitive, "Wvi"},
  {"GetMethod", GLECMA_OP_IntrinsicGetMethod, "Wvv"},
  {"CreateDataPropertyOrThrow", GLECMA_OP_IntrinsicCreateDataPropertyOrThrow, "-vvv"},
  {"DefinePropertyOrThrow", GLECMA_OP_IntrinsicDefinePropertyOrThrow, "-vvvf"},
  {"DeletePropertyOrThrow", GLECMA_OP_IntrinsicDeletePropertyOrThrow, "-vv"},
  {"HasProperty", GLECMA_OP_IntrinsicHasProperty, "Wvv"},
  {"OwnKeys", GLECMA_OP_IntrinsicOwnKeys, "Wv"},
  {"HasBrand", GLECMA_OP_IntrinsicHasBrand, "Wvi"},
  {"GetSlot", GLECMA_OP_IntrinsicGetSlot, "Wvii"},
  {"SetSlot", GLECMA_OP_IntrinsicSetSlot, "-viiv"},
  {"Call", GLECMA_OP_IntrinsicCall, "Wv*"},
  {"CallList", GLECMA_OP_CallSpread, "Wvvv"},
  {"Construct", GLECMA_OP_IntrinsicConstruct, "Wvvv"},
  {"ConstructWithPrototype", GLECMA_OP_IntrinsicConstructWithPrototype, "Wvvvv"},
  {"TailCall", GLECMA_OP_IntrinsicTailCall, "-v*"},
  {"Get", GLECMA_OP_IntrinsicGet, "Wi"},
  {"WellKnown", GLECMA_OP_IntrinsicWellKnown, "Wi"},
  {"InternalMethod", GLECMA_OP_IntrinsicInternalMethod, "Wi*"},
  {"Ordinary", GLECMA_OP_IntrinsicOrdinary, "Wi*"},
  {"Routine", GLECMA_OP_IntrinsicRoutine, "Wi*"},
  {"CurrentRealm", GLECMA_OP_IntrinsicCurrentRealm, "W"},
  {"FunctionRealm", GLECMA_OP_IntrinsicFunctionRealm, "Wv"},
  {"ResumeGenerator", GLECMA_OP_IntrinsicResumeGenerator, "Wviv"},
  {"EnqueueJob", GLECMA_OP_IntrinsicEnqueueJob, "-v*"},
  {"CallHook", GLECMA_OP_IntrinsicCallHook, "Wi*"},
  {"Throw", GLECMA_OP_IntrinsicThrow, "-i*"},
  {"CallHostOperation", GLECMA_OP_CallHostOperation, "Wiv*"},
  {"AddPrivateField", GLECMA_OP_IntrinsicAddPrivateField, "-vvv"},
  {"AddPrivateMethod", GLECMA_OP_IntrinsicAddPrivateMethod, "-vvv"},
  {"AddPrivateAccessor", GLECMA_OP_IntrinsicAddPrivateAccessor, "-vvvv"},
};

/* The id a string literal names, in the list the instruction's operand draws on. */
static bool named_id(Compiler * c, uint32_t opcode, uint32_t which, const GLECMA_Node * n, int64_t * out) {
  const uint16_t * units;
  size_t length;
  if (kind_of(n) != GLECMA_NODE_STRING_LITERAL || !text_of(n, 0, &units, &length) || length > 63) {
    return false;
  }
  char name[64];
  for (size_t i = 0; i < length; i++) {
    if (units[i] > 126) {
      return false;
    }
    name[i] = (char)units[i];
  }
  name[length] = 0;
  if (opcode == GLECMA_OP_IntrinsicGet) {
    for (int i = 0; i < GLECMA_INTRINSIC_COUNT; i++) {
      if (strcmp(glecma_intrinsic_name((GLECMA_Intrinsic)i), name) == 0) {
        *out = i;
        return true;
      }
    }
    return false;
  }
  if (opcode == GLECMA_OP_IntrinsicInternalMethod || opcode == GLECMA_OP_IntrinsicOrdinary ||
      opcode == GLECMA_OP_IntrinsicRoutine) {
    static const char * const methods[] = {
#define GLECMA_IMETHOD(id, name, arity) name,
#include "interp/internal-ops.def"
#undef GLECMA_IMETHOD
    };
    static const char * const ordinary[] = {
#define GLECMA_IORDINARY(id, name, arity) name,
#include "interp/internal-ops.def"
#undef GLECMA_IORDINARY
    };
    static const char * const routines[] = {
#define GLECMA_DELEGATE(id, name, arity, producers) name,
#include "object/delegates.def"
#undef GLECMA_DELEGATE
    };
    const char * const * list = opcode == GLECMA_OP_IntrinsicInternalMethod ? methods
                                : opcode == GLECMA_OP_IntrinsicOrdinary     ? ordinary
                                                                            : routines;
    size_t n = opcode == GLECMA_OP_IntrinsicInternalMethod ? sizeof(methods) / sizeof(methods[0])
               : opcode == GLECMA_OP_IntrinsicOrdinary     ? sizeof(ordinary) / sizeof(ordinary[0])
                                                           : sizeof(routines) / sizeof(routines[0]);
    for (size_t i = 0; i < n; i++) {
      if (strcmp(list[i], name) == 0) {
        *out = (int64_t)i + (opcode == GLECMA_OP_IntrinsicRoutine ? 1 : 0); /* routine ids start after NONE */
        return true;
      }
    }
    return false;
  }
  if (opcode == GLECMA_OP_IntrinsicWellKnown) {
    static const char * const symbols[] = {
#define GLECMA_WELL_KNOWN(id, name) name,
#include "key/wellknown.def"
#undef GLECMA_WELL_KNOWN
    };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
      if (strcmp(symbols[i], name) == 0) {
        *out = (int64_t)i;
        return true;
      }
    }
    return false;
  }
  if (opcode == GLECMA_OP_IntrinsicThrow) {
    static const char * const errors[] = {
#define GLECMA_ERROR(id, ctor, msg) #id,
#include "unit/errors.def"
#undef GLECMA_ERROR
    };
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
      if (strcmp(errors[i], name) == 0) {
        *out = (int64_t)i;
        return true;
      }
    }
    return false;
  }
  (void)c;
  (void)which;
  return false;
}

/* The call of an incremental kernel: it is called again, with the progress it answered as its last operand, for as long
 * as its status is MORE. The loop's back edge is where the operation can pause. */
static void kernel_loop(Fn * f, const int64_t * ops, uint32_t progress) {
  GLECMA_Unit * u = f->unit;
  const uint32_t head = new_label(f), index = u->constant_count;
  GLECMA_Constant * k = glecma_unit_add_constant(u);
  uint32_t * targets = glecma_unit_alloc(u, GLECMA_KSTATUS_COUNT, sizeof(*targets));
  if (failed(f->c) || k == NULL || targets == NULL) {
    if (k != NULL) {
      k->type = GLECMA_CONSTANT_TABLE; /* an empty one, which the unit's end releases */
      k->u.table.targets = targets;
      k->u.table.count = 0;
    }
    fail_oom(f->c);
    return;
  }
  k->type = GLECMA_CONSTANT_TABLE;
  k->u.table.targets = targets;
  k->u.table.count = GLECMA_KSTATUS_COUNT;
  bind_label(f, head);
  (void)emit_at(f, GLECMA_OP_KernelCall, ops, 0);
  emit2(f, GLECMA_OP_Switch, (uint32_t)ops[0], index);
  targets[GLECMA_KSTATUS_MORE] = u->code_size;
  emit2(f, GLECMA_OP_Mov, progress, (uint32_t)ops[1]);
  jump_to(f, GLECMA_OP_JumpLoop, 0, head);
  for (uint32_t i = 0; i < GLECMA_KSTATUS_COUNT; i++) {
    if (i != GLECMA_KSTATUS_MORE) {
      targets[i] = u->code_size; /* DONE; the others never reach the Switch, or are the dialect's error */
    }
  }
}

static int32_t intrinsic_call(Fn * f, const GLECMA_Node * n, int32_t dst) {
  Compiler * c = f->c;
  const GLECMA_Node * callee = glecma_node_child(n, 0);
  const uint16_t * units;
  size_t length;
  char name[48];
  if (!text_of(callee, 0, &units, &length) || length > sizeof(name) - 1u) {
    fail(c, GLECMA_ERR_INVALID, "an intrinsic name that is not one");
    return 0;
  }
  size_t k = 0;
  for (size_t i = (length > 0 && units[0] == '%') ? 1u : 0u; i < length; i++) {
    name[k++] = units[i] < 127 ? (char)units[i] : '?';
  }
  name[k] = 0;
  const IntrinsicForm * form = NULL;
  for (size_t i = 0; i < sizeof(intrinsic_forms) / sizeof(intrinsic_forms[0]); i++) {
    if (strcmp(intrinsic_forms[i].name, name) == 0) {
      form = &intrinsic_forms[i];
      break;
    }
  }
  uint32_t opcode = 0;
  int64_t kernel_id = -1;
  const char * pattern = NULL;
  if (form != NULL) {
    opcode = form->opcode;
    pattern = form->pattern;
  } else {
    uint32_t kernel = glecma_kernel_find(name);
    if (kernel == UINT32_MAX) {
      fail(c, GLECMA_ERR_INVALID, "an intrinsic name that names no instruction and no kernel");
      return 0;
    }
    opcode = GLECMA_OP_KernelCall;
    kernel_id = (int64_t)kernel;
    pattern = "Wi*";
  }
  size_t total = glecma_node_child_count(n);
  uint32_t argc = (uint32_t)(total - 1u);
  bool has_dst = pattern[0] == 'W';
  size_t fixed = strlen(pattern) - 1u;
  bool rest = fixed > 0 && pattern[fixed] == '*';
  if (rest) {
    fixed--;
  }
  if (kernel_id >= 0) {
    fixed = 0; /* the kernel's id is the name; every argument is the kernel's */
  }
  if (argc < fixed || (!rest && kernel_id < 0 && argc != fixed)) {
    fail(c, GLECMA_ERR_INVALID, "an intrinsic called with the wrong number of arguments");
    return 0;
  }
  for (size_t i = 1; i < total; i++) {
    if (kind_of(glecma_node_child(n, i)) == GLECMA_NODE_SPREAD_ELEMENT) {
      fail(c, GLECMA_ERR_INVALID, "an intrinsic called with a spread argument");
      return 0;
    }
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  int64_t ops[8];
  uint32_t count = 0;
  uint32_t value_slot[8];
  uint32_t value_arg[8];
  uint32_t values = 0;
  if (kernel_id >= 0) {
    ops[count++] = 0; /* the status slot, below */
    ops[count++] = to;
    ops[count++] = kernel_id;
  } else if (has_dst) {
    ops[count++] = to;
  }
  for (size_t i = 0; i < fixed; i++) {
    const GLECMA_Node * a = glecma_node_child(n, i + 1u);
    char ch = pattern[i + 1u];
    if (ch == 'v') {
      uint32_t slot = alloc_slot(f);
      value_slot[values] = slot;
      value_arg[values++] = (uint32_t)i + 1u;
      ops[count++] = slot;
    } else {
      int64_t id;
      if (!int32_literal(c, a, &id) && !named_id(c, opcode, (uint32_t)i, a, &id)) {
        fail(c, GLECMA_ERR_INVALID, "an intrinsic's id is not a number or a name it knows");
        return 0;
      }
      const uint8_t operand = glecma_op_info(opcode)->operands[count];
      if ((operand == GLECMA_OPERAND_FLAGS || operand == GLECMA_OPERAND_ID) &&
          (id < 0 || id > glecma_unit_small_limit(opcode, count))) {
        fail(c, GLECMA_ERR_INVALID, "an intrinsic's id is out of its range");
        return 0;
      }
      ops[count++] = id;
    }
  }
  uint32_t first = 0, range_count = 0;
  uint32_t first_arg = (uint32_t)fixed + 1u;
  if (rest || kernel_id >= 0) {
    range_count = argc - (uint32_t)fixed;
    first = alloc_slots(f, range_count);
  }
  if (kernel_id >= 0) {
    if (f->raw_slot == 0) {
      fail(c, GLECMA_ERR_INVALID, "a kernel call outside a routine");
      return 0;
    }
    ops[0] = f->raw_slot;
  }
  const bool incremental = kernel_id >= 0 && glecma_kernel_info((uint32_t)kernel_id)->kind == GLECMA_KCLASS_INCREMENTAL;
  if (incremental && range_count == 0) {
    fail(c, GLECMA_ERR_INVALID, "an incremental kernel called without the operand for its progress");
    return 0;
  }
  for (uint32_t i = 0; i < values && !failed(c); i++) {
    (void)expr(f, glecma_node_child(n, value_arg[i]), (int32_t)value_slot[i]);
  }
  for (uint32_t i = 0; i < range_count && !failed(c); i++) {
    (void)expr(f, glecma_node_child(n, first_arg + i), (int32_t)(first + i));
  }
  if (rest || kernel_id >= 0) {
    ops[count++] = first;
    ops[count++] = range_count;
  }
  if (opcode == GLECMA_OP_CallSpread && !failed(c)) {
    ops[count++] = new_site(f, opcode); // %CallList is the program's spread call, which records feedback
  }
  if (!failed(c)) {
    if (incremental) {
      kernel_loop(f, ops, first + range_count - 1u);
    } else {
      (void)emit_at(f, opcode, ops, 0);
    }
    if (!has_dst && kernel_id < 0) {
      emit1(f, GLECMA_OP_LoadUndefined, to);
    }
  }
  f->next_slot = mark;
  return (int32_t)to;
}

/* ---- Template literals and object literals --------------------------------------------------- */

static int32_t template_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  size_t count = glecma_node_child_count(n);
  uint32_t acc = alloc_slot(f);
  bool have = false;
  for (size_t i = 0; i < count && !failed(f->c); i++) {
    const GLECMA_Node * part = glecma_node_child(n, i);
    uint32_t inner = f->next_slot;
    if (kind_of(part) == GLECMA_NODE_TEMPLATE_ELEMENT) {
      const uint16_t * units;
      size_t length;
      (void)text_of(part, 0, &units, &length);
      if (length == 0 && have) {
        continue;
      }
      if (!have) {
        load_string(f, acc, units, length);
        have = true;
      } else {
        uint32_t t = alloc_slot(f);
        load_string(f, t, units, length);
        emit_binary(f, GLECMA_OP_Add, acc, acc, t);
      }
    } else {
      int32_t v = expr(f, part, -1);
      uint32_t s = alloc_slot(f);
      emit_unary(f, GLECMA_OP_ToString, s, (uint32_t)v);
      if (!have) {
        uint32_t t = alloc_slot(f);
        load_string(f, t, NULL, 0);
        emit_binary(f, GLECMA_OP_Add, acc, t, s);
        have = true;
      } else {
        emit_binary(f, GLECMA_OP_Add, acc, acc, s);
      }
    }
    f->next_slot = inner;
  }
  if (!have) {
    load_string(f, acc, NULL, 0);
  }
  if (acc != to) {
    emit2(f, GLECMA_OP_Mov, to, acc);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

static int32_t tagged_template_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  Compiler * c = f->c;
  const bool tail = f->tail_call;
  f->tail_call = false;
  const GLECMA_Node * tag = glecma_node_child(n, 0);
  const GLECMA_Node * tpl = glecma_node_child(n, 1);
  size_t parts = glecma_node_child_count(tpl);
  uint32_t strings = 0, subs = 0;
  for (size_t i = 0; i < parts; i++) {
    if (kind_of(glecma_node_child(tpl, i)) == GLECMA_NODE_TEMPLATE_ELEMENT) {
      strings++;
    } else {
      subs++;
    }
  }
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  uint32_t first = alloc_slots(f, subs + 2u);
  uint32_t fn_reg;
  bool with_this = false;
  if (kind_of(tag) == GLECMA_NODE_MEMBER_EXPRESSION && kind_of(glecma_node_child(tag, 0)) != GLECMA_NODE_SUPER &&
      (glecma_node_flags(tag) & GLECMA_NODEF_COMPUTED) == 0) {
    with_this = true;
    (void)expr(f, glecma_node_child(tag, 0), (int32_t)first);
    fn_reg = alloc_slot(f);
    uint32_t name;
    if (property_name(f, tag, &name)) {
      emit4(f, GLECMA_OP_GetNamed, fn_reg, first, name, new_site(f, GLECMA_OP_GetNamed));
    }
  } else if (dynamic_identifier(f, tag)) {
    with_this = true;
    fn_reg = alloc_slot(f);
    emit4(f, GLECMA_OP_LoadNameForCall, fn_reg, first, name_index_node(f, tag), new_site(f, GLECMA_OP_LoadNameForCall));
  } else {
    fn_reg = alloc_slot(f);
    (void)expr(f, tag, (int32_t)fn_reg);
  }
  /* The site: the cooked and raw strings of every element. */
  GLECMA_TemplateSite * site = glecma_unit_add_site(f->unit);
  uint32_t site_index = f->unit->site_count - 1u;
  if (site == NULL) {
    fail_oom(c);
    return 0;
  }
  f->template_sites++;
  site->count = strings;
  site->raw = glecma_unit_alloc(f->unit, strings, sizeof(GLECMA_UString));
  site->cooked = glecma_unit_alloc(f->unit, strings, sizeof(GLECMA_UString));
  site->cooked_present = glecma_unit_alloc(f->unit, strings, sizeof(uint8_t));
  if (strings != 0 && (site->raw == NULL || site->cooked == NULL || site->cooked_present == NULL)) {
    fail_oom(c);
    return 0;
  }
  uint32_t si = 0;
  for (size_t i = 0; i < parts && !failed(c); i++) {
    const GLECMA_Node * part = glecma_node_child(tpl, i);
    if (kind_of(part) != GLECMA_NODE_TEMPLATE_ELEMENT) {
      continue;
    }
    const uint16_t * units;
    size_t length;
    (void)text_of(part, 1, &units, &length);
    if (glecma_unit_string(f->unit, &site->raw[si], units, length) != GLECMA_OK) {
      fail_oom(c);
      return 0;
    }
    bool cooked = (glecma_node_flags(part) & GLECMA_NODEF_COOKED_UNDEFINED) == 0;
    site->cooked_present[si] = cooked ? 1u : 0u;
    if (cooked) {
      (void)text_of(part, 0, &units, &length);
    } else {
      units = NULL;
      length = 0;
    }
    if (glecma_unit_string(f->unit, &site->cooked[si], units, length) != GLECMA_OK) {
      fail_oom(c);
      return 0;
    }
    si++;
  }
  /* The arguments: the template object, then each substitution. */
  uint32_t args = with_this ? first + 1u : first;
  emit2(f, GLECMA_OP_GetTemplateObject, args, site_index);
  uint32_t k = 0;
  for (size_t i = 0; i < parts; i++) {
    const GLECMA_Node * part = glecma_node_child(tpl, i);
    if (kind_of(part) != GLECMA_NODE_TEMPLATE_ELEMENT) {
      (void)expr(f, part, (int32_t)(args + 1u + k));
      k++;
    }
  }
  set_position(f, n, GLECMA_LOCATION_CALL);
  if (with_this) {
    emit_call(f, tail, true, to, fn_reg, first, subs + 2u);
  } else {
    emit_call(f, tail, false, to, fn_reg, args, subs + 1u);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

static int32_t array_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  size_t count = glecma_node_child_count(n);
  uint32_t arr = alloc_slot(f);
  emit3(f, GLECMA_OP_NewArray, arr, count, new_site(f, GLECMA_OP_NewArray));
  for (size_t i = 0; i < count && !failed(f->c); i++) {
    const GLECMA_Node * e = glecma_node_child(n, i);
    uint32_t inner = f->next_slot;
    if (e == NULL) {
      emit1(f, GLECMA_OP_ArrayHole, arr);
    } else if (kind_of(e) == GLECMA_NODE_SPREAD_ELEMENT) {
      int32_t v = expr(f, glecma_node_child(e, 0), -1);
      emit2(f, GLECMA_OP_ArraySpread, arr, v);
    } else {
      int32_t v = expr(f, e, -1);
      emit2(f, GLECMA_OP_ArrayPush, arr, v);
    }
    f->next_slot = inner;
  }
  if (arr != to) {
    emit2(f, GLECMA_OP_Mov, to, arr);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

/* The key of a non-computed property: a name, or a register holding the key (a number). */
/* Whether code units spell an integer index (clause 6.1.7): a decimal integer at most 2^53 - 1 with no leading zero.
 * Such a key is an index key whatever its spelling in the source (key/key.c), so an object literal's "6" and 6 name the
 * one property, and its "4294967295" is found by the same lookups as the Number. */
static bool is_integer_index_text(const uint16_t * units, size_t length, double * value) {
  if (length == 0 || length > 16 || (units[0] == u'0' && length > 1)) {
    return false;
  }
  uint64_t v = 0;
  for (size_t i = 0; i < length; i++) {
    if (units[i] < u'0' || units[i] > u'9') {
      return false;
    }
    v = v * 10u + (uint64_t)(units[i] - u'0');
  }
  if (v > (UINT64_C(1) << 53) - 1u) {
    return false;
  }
  *value = (double)v;
  return true;
}

static bool literal_key(Fn * f, const GLECMA_Node * key, uint32_t * name, int32_t * reg, bool * is_name) {
  const uint16_t * units;
  size_t length;
  switch (kind_of(key)) {
  case GLECMA_NODE_IDENTIFIER:
  case GLECMA_NODE_STRING_LITERAL:
    (void)text_of(key, 0, &units, &length);
    {
      double index;
      if (kind_of(key) == GLECMA_NODE_STRING_LITERAL && is_integer_index_text(units, length, &index)) {
        uint32_t r = alloc_slot(f);
        load_number(f, r, index);
        *reg = (int32_t)r;
        *is_name = false;
        return true;
      }
    }
    *name = name_index_text(f, units, length);
    *is_name = true;
    return true;
  case GLECMA_NODE_NUMBER_LITERAL: {
    double d;
    if (!number_value(f->c, key, &d)) {
      return false;
    }
    uint32_t r = alloc_slot(f);
    load_number(f, r, d);
    *reg = (int32_t)r;
    *is_name = false;
    return true;
  }
  case GLECMA_NODE_BIGINT_LITERAL: {
    // The name is the text of the value, so it is made a key here: what defines a method or names a function takes no other.
    const uint32_t value = alloc_slot(f), r = alloc_slot(f);
    emit2(f, GLECMA_OP_LoadConst, value, add_bigint(f, key));
    emit_unary(f, GLECMA_OP_ToPropertyKey, r, value);
    *reg = (int32_t)r;
    *is_name = false;
    return true;
  }
  default:
    broken(f->c, "a property key");
    return false;
  }
}

/* The kind of unit a function node makes. A method, an accessor or a constructor keeps its own kind and says
 * generator or async by the unit's flags; every other function takes the kind its text spells (clause 15.5 to 15.9),
 * which is what a lazily compiled function is read again as. */
static uint32_t function_kind_of(const GLECMA_Node * fn, uint32_t method_kind) {
  uint32_t flags = glecma_node_flags(fn);
  bool async = (flags & GLECMA_NODEF_ASYNC) != 0;
  bool generator = (flags & GLECMA_NODEF_GENERATOR) != 0;
  if (kind_of(fn) == GLECMA_NODE_ARROW_FUNCTION) {
    return async ? GLECMA_FNKIND_ASYNC_ARROW : GLECMA_FNKIND_ARROW;
  }
  if (method_kind != 0) {
    return method_kind;
  }
  return async ? (generator ? GLECMA_FNKIND_ASYNC_GENERATOR : GLECMA_FNKIND_ASYNC_FUNCTION)
               : (generator ? GLECMA_FNKIND_GENERATOR : GLECMA_FNKIND_FUNCTION);
}

static int32_t object_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  Compiler * c = f->c;
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  uint32_t obj = alloc_slot(f);
  emit2(f, GLECMA_OP_NewObject, obj, new_site(f, GLECMA_OP_NewObject));
  size_t count = glecma_node_child_count(n);
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * p = glecma_node_child(n, i);
    uint32_t inner = f->next_slot;
    if (kind_of(p) == GLECMA_NODE_SPREAD_ELEMENT) {
      int32_t v = expr(f, glecma_node_child(p, 0), -1);
      emit4(f, GLECMA_OP_CopyDataProperties, obj, v, 0, 0);
      f->next_slot = inner;
      continue;
    }
    const GLECMA_Node * key = glecma_node_child(p, 0);
    const GLECMA_Node * value = glecma_node_child(p, 1);
    uint32_t flags = glecma_node_flags(p);
    bool computed = (flags & GLECMA_NODEF_COMPUTED) != 0;
    uint32_t method_kind = 0;
    if ((flags & GLECMA_NODEF_GETTER) != 0) {
      method_kind = 1;
    } else if ((flags & GLECMA_NODEF_SETTER) != 0) {
      method_kind = 2;
    }
    bool is_method = (flags & (GLECMA_NODEF_METHOD | GLECMA_NODEF_GETTER | GLECMA_NODEF_SETTER)) != 0;
    uint32_t name = 0;
    int32_t key_reg = -1;
    bool is_name = false;
    const uint16_t * key_units = NULL;
    size_t key_length = 0;
    if (computed) {
      key_reg = expr(f, key, -1);
      uint32_t k = alloc_slot(f);
      emit_unary(f, GLECMA_OP_ToPropertyKey, k, (uint32_t)key_reg);
      key_reg = (int32_t)k;
    } else {
      if (!literal_key(f, key, &name, &key_reg, &is_name)) {
        return 0;
      }
      if (is_name) {
        (void)text_of(key, 0, &key_units, &key_length);
      }
    }
    if (is_method) {
      uint32_t unit_kind = method_kind == 1 ? GLECMA_FNKIND_GETTER : method_kind == 2 ? GLECMA_FNKIND_SETTER : GLECMA_FNKIND_METHOD;
      uint32_t fr = alloc_slot(f);
      uint32_t constant = compile_function_kind(f, value, unit_kind);
      if (failed(c)) {
        return 0;
      }
      emit3(f, GLECMA_OP_CreateClosure, fr, constant, new_site(f, GLECMA_OP_CreateClosure));
      if (key_reg < 0) {
        uint32_t k = alloc_slot(f);
        emit2(f, GLECMA_OP_LoadConst, k, add_string_constant(f, key_units, key_length));
        key_reg = (int32_t)k;
      }
      emit4(f, GLECMA_OP_DefineMethod, obj, key_reg, fr, method_kind | 4u);
      f->next_slot = inner;
      continue;
    }
    if (!computed && is_name && (flags & GLECMA_NODEF_SHORTHAND) == 0 && key_length == 9u) {
      static const char proto[] = "__proto__";
      bool match = true;
      for (size_t j = 0; match && j < 9u; j++) {
        match = key_units[j] == (uint8_t)proto[j];
      }
      if (match) {
        int32_t v = expr(f, value, -1);
        emit2(f, GLECMA_OP_SetPrototype, obj, v);
        f->next_slot = inner;
        continue;
      }
    }
    int32_t v;
    if (anonymous_function(value)) {
      if (is_name) {
        v = closure_value(f, value, -1, key_units, key_length, true);
      } else {
        if (kind_of(value) == GLECMA_NODE_CLASS_EXPRESSION) {
          v = class_value(f, value, -1, key_reg);
        } else {
          v = closure_value(f, value, -1, NULL, 0, false);
          emit3(f, GLECMA_OP_SetFunctionName, v, key_reg, 0);
        }
      }
    } else {
      v = expr(f, value, -1);
    }
    if (is_name) {
      emit4(f, GLECMA_OP_DefineNamed, obj, name, v, new_site(f, GLECMA_OP_DefineNamed));
    } else {
      emit4(f, GLECMA_OP_DefineKeyed, obj, key_reg, v, new_site(f, GLECMA_OP_DefineKeyed));
    }
    f->next_slot = inner;
  }
  if (obj != to) {
    emit2(f, GLECMA_OP_Mov, to, obj);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

static int32_t chain_value(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t saved = f->chain_nullish;
  uint32_t nullish = new_label(f), end = new_label(f);
  f->chain_nullish = nullish;
  (void)expr(f, glecma_node_child(n, 0), (int32_t)to);
  f->chain_nullish = saved;
  jump_to(f, GLECMA_OP_Jump, 0, end);
  bind_label(f, nullish);
  emit1(f, GLECMA_OP_LoadUndefined, to);
  bind_label(f, end);
  return (int32_t)to;
}

static int32_t expr(Fn * f, const GLECMA_Node * n, int32_t dst) {
  if (!check_stack(f->c)) {
    return 0;
  }
  int32_t r = 0;
  switch (kind_of(n)) {
  case GLECMA_NODE_NUMBER_LITERAL: {
    double d;
    uint32_t to = temp_dst(f, dst);
    if (number_value(f->c, n, &d)) {
      load_number(f, to, d);
    }
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_BIGINT_LITERAL: {
    uint32_t to = temp_dst(f, dst);
    emit2(f, GLECMA_OP_LoadConst, to, add_bigint(f, n));
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_STRING_LITERAL: {
    uint32_t to = temp_dst(f, dst);
    const uint16_t * units;
    size_t length;
    (void)text_of(n, 0, &units, &length);
    load_string(f, to, units, length);
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_BOOLEAN_LITERAL: {
    uint32_t to = temp_dst(f, dst);
    emit1(f, (glecma_node_flags(n) & GLECMA_NODEF_TRUE) != 0 ? GLECMA_OP_LoadTrue : GLECMA_OP_LoadFalse, to);
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_NULL_LITERAL: {
    uint32_t to = temp_dst(f, dst);
    emit1(f, GLECMA_OP_LoadNull, to);
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_REGEXP_LITERAL: {
    uint32_t to = temp_dst(f, dst);
    const uint16_t * units;
    size_t length;
    (void)text_of(n, 0, &units, &length);
    uint32_t pattern = add_string_constant(f, units, length);
    (void)text_of(n, 1, &units, &length);
    uint32_t flags = add_string_constant(f, units, length);
    emit4(f, GLECMA_OP_RegExpLiteral, to, pattern, flags, new_site(f, GLECMA_OP_RegExpLiteral));
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_IDENTIFIER:
    r = identifier_value(f, n, dst, false);
    break;
  case GLECMA_NODE_THIS_EXPRESSION: {
    r = this_value(f, dst);
    break;
  }
  case GLECMA_NODE_META_PROPERTY: {
    if (glecma_node_operator(n) != GLECMA_OP_NEW_TARGET) {
      unbuilt(f->c, "import.meta");
      return 0;
    }
    uint32_t to = temp_dst(f, dst);
    emit1(f, GLECMA_OP_LoadNewTarget, to);
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_TEMPLATE_LITERAL:
    r = template_value(f, n, dst);
    break;
  case GLECMA_NODE_TAGGED_TEMPLATE:
    r = tagged_template_value(f, n, dst);
    break;
  case GLECMA_NODE_ARRAY_LITERAL:
    r = array_value(f, n, dst);
    break;
  case GLECMA_NODE_OBJECT_LITERAL:
    r = object_value(f, n, dst);
    break;
  case GLECMA_NODE_FUNCTION_EXPRESSION:
  case GLECMA_NODE_ARROW_FUNCTION: {
    const GLECMA_Node * id = glecma_node_child(n, 0);
    const uint16_t * units = NULL;
    size_t length = 0;
    bool named = id != NULL && text_of(id, 0, &units, &length);
    r = closure_value(f, n, dst, units, length, named);
    break;
  }
  case GLECMA_NODE_CLASS_EXPRESSION: {
    // The class's own name (a class expression's binding) is also the name its function takes.
    r = class_value(f, n, dst, -1);
    break;
  }
  case GLECMA_NODE_UNARY_EXPRESSION:
    r = unary_value(f, n, dst);
    break;
  case GLECMA_NODE_UPDATE_EXPRESSION:
    r = update_value(f, n, dst);
    break;
  case GLECMA_NODE_BINARY_EXPRESSION:
    r = binary_value(f, n, dst);
    break;
  case GLECMA_NODE_LOGICAL_EXPRESSION:
    r = logical_value(f, n, dst);
    break;
  case GLECMA_NODE_ASSIGNMENT_EXPRESSION:
    r = assignment_value(f, n, dst);
    break;
  case GLECMA_NODE_CONDITIONAL_EXPRESSION:
    r = conditional_value(f, n, dst);
    break;
  case GLECMA_NODE_CALL_EXPRESSION:
    r = call_value(f, n, dst, false);
    break;
  case GLECMA_NODE_NEW_EXPRESSION:
    r = call_value(f, n, dst, true);
    break;
  case GLECMA_NODE_MEMBER_EXPRESSION:
    r = member_value(f, n, dst);
    break;
  case GLECMA_NODE_OPTIONAL_CHAIN:
    r = chain_value(f, n, dst);
    break;
  case GLECMA_NODE_SEQUENCE_EXPRESSION: {
    size_t count = glecma_node_child_count(n);
    uint32_t to = temp_dst(f, dst);
    uint32_t mark = f->next_slot;
    for (size_t i = 0; i < count; i++) {
      uint32_t inner = f->next_slot;
      if (i + 1u == count) {
        (void)expr(f, glecma_node_child(n, i), (int32_t)to);
      } else {
        (void)expr(f, glecma_node_child(n, i), -1);
      }
      f->next_slot = inner;
    }
    f->next_slot = mark;
    r = (int32_t)to;
    break;
  }
  case GLECMA_NODE_YIELD_EXPRESSION:
  case GLECMA_NODE_AWAIT_EXPRESSION:
    r = suspension_expression(f, n, dst);
    break;
  case GLECMA_NODE_IMPORT_CALL:
    unbuilt(f->c, "import()");
    return 0;
  case GLECMA_NODE_SUPER:
    broken(f->c, "super");
    return 0;
  case GLECMA_NODE_INTRINSIC_NAME:
    // Only the built-in dialect's parse makes one; a call of it is compiled by its caller.
    fail(f->c, GLECMA_ERR_INVALID, "an intrinsic name is written only as a call");
    return 0;
  default:
    broken(f->c, "an expression form");
    return 0;
  }
  if (dst >= 0 && r != dst && !failed(f->c)) {
    emit2(f, GLECMA_OP_Mov, dst, r);
    r = dst;
  }
  return r;
}

/* ---- Tail position (clause 15.10) ------------------------------------------------------------- */

/* Whether a call whose value this code returns is in tail position: strict code of a function that is no generator,
 * async function or derived constructor, with no finalizer, iterator or catch clause of its own still to run. The
 * built-in dialect writes its tail calls itself (%TailCall). */
static bool tail_allowed(const Fn * f) {
  return !f->c->builtin && f->strict && f->fin == NULL && f->catch_depth == 0 &&
      f->kind != GLECMA_FNKIND_DERIVED_CONSTRUCTOR &&
      (f->unit->flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) == 0;
}

/* Returns the value of `n` from a tail position: every path ends in a tail call or a return (the static rules of
 * HasCallInTailPosition; a parenthesized expression has no node of its own). */
static void tail_return(Fn * f, const GLECMA_Node * n) {
  if (!check_stack(f->c) || failed(f->c)) {
    return;
  }
  const uint32_t mark = f->next_slot;
  switch (kind_of(n)) {
  case GLECMA_NODE_CALL_EXPRESSION: {
    const uint32_t callee = kind_of(glecma_node_child(n, 0));
    if (callee != GLECMA_NODE_SUPER && callee != GLECMA_NODE_INTRINSIC_NAME) {
      f->tail_call = true;
      (void)call_value(f, n, -1, false);
      f->next_slot = mark;
      return;
    }
    break;
  }
  case GLECMA_NODE_TAGGED_TEMPLATE:
    f->tail_call = true;
    (void)tagged_template_value(f, n, -1);
    f->next_slot = mark;
    return;
  case GLECMA_NODE_CONDITIONAL_EXPRESSION: {
    const uint32_t other = new_label(f);
    int32_t t = expr(f, glecma_node_child(n, 0), -1);
    jump_to(f, GLECMA_OP_JumpIfFalse, (uint32_t)t, other);
    f->next_slot = mark;
    tail_return(f, glecma_node_child(n, 1));
    bind_label(f, other);
    tail_return(f, glecma_node_child(n, 2));
    return;
  }
  case GLECMA_NODE_LOGICAL_EXPRESSION: {
    const uint32_t op = glecma_node_operator(n);
    const uint32_t keep = new_label(f);
    const uint32_t value = alloc_slot(f);
    (void)expr(f, glecma_node_child(n, 0), (int32_t)value);
    const uint32_t jump = op == GLECMA_OP_AND ? GLECMA_OP_JumpIfFalse
        : op == GLECMA_OP_OR ? GLECMA_OP_JumpIfTrue
                             : GLECMA_OP_JumpIfNotNullish;
    jump_to(f, jump, value, keep);
    tail_return(f, glecma_node_child(n, 1));
    bind_label(f, keep);
    emit_return(f, value, n);
    f->next_slot = mark;
    return;
  }
  case GLECMA_NODE_SEQUENCE_EXPRESSION: {
    const size_t count = glecma_node_child_count(n);
    for (size_t i = 0; i + 1u < count; i++) {
      (void)expr(f, glecma_node_child(n, i), -1);
      f->next_slot = mark;
    }
    tail_return(f, glecma_node_child(n, count - 1u));
    return;
  }
  case GLECMA_NODE_OPTIONAL_CHAIN: {
    const uint32_t saved = f->chain_nullish;
    const uint32_t nullish = new_label(f);
    f->chain_nullish = nullish;
    tail_return(f, glecma_node_child(n, 0));
    f->chain_nullish = saved;
    bind_label(f, nullish);
    const uint32_t value = alloc_slot(f);
    emit1(f, GLECMA_OP_LoadUndefined, value);
    emit_return(f, value, n);
    f->next_slot = mark;
    return;
  }
  default:
    break;
  }
  emit_return(f, (uint32_t)expr(f, n, -1), n);
  f->next_slot = mark;
}

/* ---- Statements -------------------------------------------------------------------------------- */

static void stmt_list(Fn * f, const GLECMA_Node * parent, size_t first);
static void stmt_with_labels(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count);

static void begin_region(Fn * f) {
  f->stmt_mark = f->next_slot;
}

static void completion_undefined(Fn * f) {
  if (f->script) {
    emit1(f, GLECMA_OP_LoadUndefined, f->completion);
  }
}

static const uint16_t default_units[] = {'d', 'e', 'f', 'a', 'u', 'l', 't'};

/* The function declarations a statement list holds directly (through labels) get their closures at scope entry. */
static void hoist_functions(Fn * f, const GLECMA_Node * parent, size_t first, uint32_t scope) {
  Compiler * c = f->c;
  size_t count = glecma_node_child_count(parent);
  for (size_t i = first; i < count && !failed(c); i++) {
    const GLECMA_Node * s = glecma_node_child(parent, i);
    while (kind_of(s) == GLECMA_NODE_LABELLED_STATEMENT) {
      s = glecma_node_child(s, 1);
    }
    if (kind_of(s) == GLECMA_NODE_EXPORT_DECLARATION || kind_of(s) == GLECMA_NODE_EXPORT_DEFAULT) {
      s = glecma_node_child(s, 0);
    }
    if (kind_of(s) != GLECMA_NODE_FUNCTION_DECLARATION) {
      continue;
    }
    const GLECMA_Node * id = glecma_node_child(s, 0);
    if (id == NULL) {
      /* `export default function () {}`: the function is made with the module's other functions. */
      uint32_t mark = f->next_slot;
      int32_t v = closure_value(f, s, -1, default_units, 7u, true);
      if (failed(c)) {
        return;
      }
      emit3(f, GLECMA_OP_InitEnv, 0, c->default_index, (uint32_t)v);
      f->next_slot = mark;
      continue;
    }
    uint32_t symbol = symbol_of_node(c, id);
    uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : glecma_analysis_find(c->an, scope, symbol);
    if (d == GLECMA_NO_DECL) {
      continue;
    }
    uint32_t mark = f->next_slot;
    const uint16_t * units;
    size_t length;
    (void)text_of(id, 0, &units, &length);
    int32_t v = closure_value(f, s, -1, units, length, true);
    if (failed(c)) {
      return;
    }
    store_decl(f, d, (uint32_t)v, true, symbol);
    f->next_slot = mark;
  }
}

static void block_body(Fn * f, const GLECMA_Node * parent, size_t first, uint32_t scope, bool tdz_elision_ok) {
  Frame fr;
  uint32_t slots = f->next_slot;
  if (scope == GLECMA_NO_SCOPE) {
    stmt_list(f, parent, first);
    return;
  }
  frame_begin(f, &fr, scope, tdz_elision_ok);
  frame_initialize_slots(f, &fr);
  begin_region(f);
  hoist_functions(f, parent, first, scope);
  stmt_list(f, parent, first);
  frame_end(f, &fr, !failed(f->c));
  f->next_slot = slots;
}

static void stmt_list(Fn * f, const GLECMA_Node * parent, size_t first) {
  size_t count = glecma_node_child_count(parent);
  for (size_t i = first; i < count && !failed(f->c); i++) {
    stmt_with_labels(f, glecma_node_child(parent, i), NULL, 0);
  }
}

static Target * find_target(Fn * f, const GLECMA_Node * label, bool want_continue) {
  for (Target * t = f->targets; t != NULL; t = t->outer) {
    if (label == NULL) {
      if (want_continue ? t->kind == TARGET_LOOP : (t->kind == TARGET_LOOP || t->kind == TARGET_SWITCH)) {
        return t;
      }
      continue;
    }
    const uint16_t * lu;
    size_t ll;
    (void)text_of(label, 0, &lu, &ll);
    for (uint32_t i = 0; i < t->label_count; i++) {
      const uint16_t * tu;
      size_t tl;
      (void)text_of(t->labels[i], 0, &tu, &tl);
      if (tl == ll && (ll == 0 || memcmp(tu, lu, ll * sizeof(uint16_t)) == 0)) {
        if (want_continue && t->kind != TARGET_LOOP) {
          return NULL;
        }
        return t;
      }
    }
  }
  return NULL;
}

static void jump_out(Fn * f, uint32_t depth, uint32_t label) {
  for (uint32_t d = f->env_depth; d > depth; d--) {
    emit0(f, GLECMA_OP_PopScope);
  }
  jump_to(f, GLECMA_OP_Jump, 0, label);
}

/* Leaves by a break, a continue (`target`) or a return (the value in slot `src`), through the finally blocks between
 * here and where the exit lands: each is entered with the exit recorded, and runs its finalizer, which then carries the
 * exit on to the next (emit_dispatch). With none between, the exit is the plain jump or return. */
static void emit_exit(Fn * f, uint32_t kind, Target * target, uint32_t src, const GLECMA_Node * node) {
  FinCtx * ctx = f->fin;
  if (ctx != NULL && kind == FIN_CONTINUE && ctx == target->close_fin) {
    ctx = ctx->outer; /* a continue goes on with the iterator: only the loop's own closing is skipped */
  }
  if (ctx != NULL && kind != FIN_RETURN && ctx->serial <= target->serial) {
    ctx = NULL; /* the target is inside the innermost finally block, or it is not between */
  }
  if (ctx == NULL) {
    if (kind == FIN_RETURN) {
      emit_return(f, src, node);
    } else if (kind == FIN_CONTINUE) {
      jump_out(f, target->cont_depth, target->cont);
    } else {
      jump_out(f, target->env_depth, target->brk);
    }
    return;
  }
  uint32_t index = 0;
  while (index < ctx->exit_count && !(ctx->exits[index].kind == kind && ctx->exits[index].target == target)) {
    index++;
  }
  if (index == ctx->exit_count) {
    if (!glecma_vec_reserve(f->c->allocator, &ctx->exits, &ctx->exit_capacity, ctx->exit_count, 1u,
            sizeof(FinExit))) {
      fail_oom(f->c);
      return;
    }
    ctx->exits[ctx->exit_count].kind = kind;
    ctx->exits[ctx->exit_count].target = target;
    ctx->exits[ctx->exit_count].node = node;
    ctx->exit_count++;
  }
  if (kind == FIN_RETURN) {
    emit2(f, GLECMA_OP_Mov, ctx->val, src);
  }
  emit2(f, GLECMA_OP_LoadInt, ctx->sel, (int64_t)(2u + index));
  jump_out(f, ctx->env_depth, ctx->entry);
}

/* ---- Suspension (clauses 14.4 and 15.8) ----------------------------------------------------------- */

static bool in_async(const Fn * f) {
  return (f->unit->flags & GLECMA_UNIT_ASYNC) != 0;
}

static bool in_generator(const Fn * f) {
  return (f->unit->flags & GLECMA_UNIT_GENERATOR) != 0;
}

static uint32_t name_index_ascii(Fn * f, const char * name) {
  uint16_t units[8];
  size_t length = 0;
  while (name[length] != '\0' && length < 8u) {
    units[length] = (uint8_t)name[length];
    length++;
  }
  return name_index_text(f, units, length);
}

static void load_property(Fn * f, uint32_t dst, uint32_t object, const char * name) {
  emit4(f, GLECMA_OP_GetNamed, dst, object, name_index_ascii(f, name), new_site(f, GLECMA_OP_GetNamed));
}

/* CreateIteratorResultObject (clause 7.4.14). */
static void emit_iterator_result(Fn * f, uint32_t dst, uint32_t value, bool done) {
  uint32_t mark = f->next_slot;
  uint32_t flag = alloc_slot(f);
  emit2(f, GLECMA_OP_NewObject, dst, new_site(f, GLECMA_OP_NewObject));
  emit4(f, GLECMA_OP_DefineNamed, dst, name_index_ascii(f, "value"), value, new_site(f, GLECMA_OP_DefineNamed));
  emit1(f, done ? GLECMA_OP_LoadTrue : GLECMA_OP_LoadFalse, flag);
  emit4(f, GLECMA_OP_DefineNamed, dst, name_index_ascii(f, "done"), flag, new_site(f, GLECMA_OP_DefineNamed));
  f->next_slot = mark;
}

/* Await (clause 27.7.5.3): `dst` gets the resolution, and a rejection is thrown where the await is. */
static void emit_await(Fn * f, uint32_t dst, uint32_t value) {
  uint32_t mark = f->next_slot;
  uint32_t rejected = alloc_slot(f);
  emit3(f, GLECMA_OP_Await, dst, rejected, value);
  uint32_t ok = new_label(f);
  jump_to(f, GLECMA_OP_JumpIfFalse, rejected, ok);
  emit1(f, GLECMA_OP_Throw, dst);
  bind_label(f, ok);
  f->next_slot = mark;
}

/* Jumps to `otherwise` unless slot `kind` holds the resumption kind `which`. */
static void unless_kind(Fn * f, uint32_t kind, int64_t which, uint32_t otherwise) {
  uint32_t mark = f->next_slot;
  uint32_t test = alloc_slot(f);
  emit4(f, GLECMA_OP_StrictEqualImm, test, kind, which, new_site(f, GLECMA_OP_StrictEqualImm));
  jump_to(f, GLECMA_OP_JumpIfFalse, test, otherwise);
  f->next_slot = mark;
}

/* `this_reg.fn(arg)` into `dst`; no argument when `arg` is negative. */
static void emit_method_call(Fn * f, uint32_t dst, uint32_t fn, uint32_t this_reg, int32_t arg) {
  uint32_t mark = f->next_slot;
  uint32_t first = alloc_slot(f);
  emit2(f, GLECMA_OP_Mov, first, this_reg);
  uint32_t count = 1u;
  if (arg >= 0) {
    uint32_t second = alloc_slot(f);
    emit2(f, GLECMA_OP_Mov, second, (uint32_t)arg);
    count = 2u;
  }
  emit5(f, GLECMA_OP_CallWithThis, dst, fn, first, count, new_site(f, GLECMA_OP_CallWithThis));
  f->next_slot = mark;
}

/* AsyncIteratorClose (clause 7.4.13): `return` is called and its result awaited. With a throw completion in hand
 * (`suppress`) whatever that does is dropped; otherwise the awaited result must be an object. */
static void emit_async_close(Fn * f, uint32_t iter, bool suppress) {
  uint32_t mark = f->next_slot;
  uint32_t exception = alloc_slot(f);
  uint32_t hi = 0;
  if (suppress && reserve_handler(f, &hi, GLECMA_HANDLER_CATCH, exception) == NULL) {
    return;
  }
  uint32_t method = alloc_slot(f), result = alloc_slot(f), skip = new_label(f);
  load_property(f, method, iter, "return");
  jump_to(f, GLECMA_OP_JumpIfNullish, method, skip);
  emit_method_call(f, result, method, iter, -1);
  emit_await(f, result, result);
  if (!suppress) {
    emit3(f, GLECMA_OP_IteratorDone, result, result, 1);
  }
  bind_label(f, skip);
  if (suppress) {
    uint32_t end = f->unit->code_size, after = new_label(f);
    jump_to(f, GLECMA_OP_Jump, 0, after);
    GLECMA_Handler * h = &f->unit->handlers[hi];
    h->end = end;
    h->target = f->unit->code_size;
    bind_label(f, after);
  }
  f->next_slot = mark;
}

/* What a resumed `yield` does with its completion (clauses 27.5.3.7 and 27.6.3.8): a throw is thrown there, a return
 * returns from there through every finally block, and otherwise the value is the yield's. */
static void emit_resumption(Fn * f, uint32_t value, uint32_t kind) {
  uint32_t not_throw = new_label(f), not_return = new_label(f);
  unless_kind(f, kind, 2, not_throw);
  emit1(f, GLECMA_OP_Throw, value);
  bind_label(f, not_throw);
  unless_kind(f, kind, 1, not_return);
  if (in_async(f)) {
    emit_await(f, value, value);
  }
  emit_exit(f, FIN_RETURN, NULL, value, NULL);
  bind_label(f, not_return);
}

/* yield* (clause 15.5.5): the delegation loop over the operations every call and property read uses. */
static void emit_delegation(Fn * f, uint32_t dst, uint32_t iterable) {
  const bool async = in_async(f);
  uint32_t mark = f->next_slot;
  uint32_t iter = alloc_slot(f), next = alloc_slot(f), received = alloc_slot(f), kind = alloc_slot(f);
  uint32_t inner = alloc_slot(f), method = alloc_slot(f), done = alloc_slot(f), value = alloc_slot(f);
  emit3(f, async ? GLECMA_OP_GetAsyncIterator : GLECMA_OP_GetIterator, iter, next, iterable);
  emit1(f, GLECMA_OP_LoadUndefined, received);
  emit2(f, GLECMA_OP_LoadInt, kind, 0);
  uint32_t loop = new_label(f), not_next = new_label(f), returned = new_label(f), called = new_label(f);
  uint32_t yields = new_label(f), end = new_label(f);
  bind_label(f, loop);
  unless_kind(f, kind, 0, not_next);
  emit_method_call(f, inner, next, iter, (int32_t)received);
  jump_to(f, GLECMA_OP_Jump, 0, called);
  bind_label(f, not_next);
  unless_kind(f, kind, 2, returned);
  uint32_t has_throw = new_label(f);
  load_property(f, method, iter, "throw");
  jump_to(f, GLECMA_OP_JumpIfNotNullish, method, has_throw);
  /* No `throw` method: the delegate is closed, and the protocol violation is a TypeError. */
  if (async) {
    emit_async_close(f, iter, false);
  } else {
    emit2(f, GLECMA_OP_IteratorClose, iter, 0);
  }
  emit2(f, GLECMA_OP_ThrowError, 26 /* ITERATOR_NO_THROW */, name_index_ascii(f, "throw"));
  bind_label(f, has_throw);
  emit_method_call(f, inner, method, iter, (int32_t)received);
  jump_to(f, GLECMA_OP_Jump, 0, called);
  bind_label(f, returned);
  uint32_t has_return = new_label(f);
  load_property(f, method, iter, "return");
  jump_to(f, GLECMA_OP_JumpIfNotNullish, method, has_return);
  if (async) {
    emit_await(f, received, received);
  }
  emit_exit(f, FIN_RETURN, NULL, received, NULL);
  bind_label(f, has_return);
  emit_method_call(f, inner, method, iter, (int32_t)received);
  bind_label(f, called);
  if (async) {
    emit_await(f, inner, inner);
  }
  emit3(f, GLECMA_OP_IteratorDone, done, inner, 0);
  jump_to(f, GLECMA_OP_JumpIfFalse, done, yields);
  load_property(f, value, inner, "value");
  uint32_t finished = new_label(f);
  unless_kind(f, kind, 1, finished);
  emit_exit(f, FIN_RETURN, NULL, value, NULL);
  bind_label(f, finished);
  jump_to(f, GLECMA_OP_Jump, 0, end);
  bind_label(f, yields);
  if (async) {
    /* AsyncGeneratorYield of the inner value; a return resumption awaits its value, and a rejection of that is a
     * throw the delegate receives. */
    load_property(f, value, inner, "value");
    emit3(f, GLECMA_OP_Yield, received, kind, value);
    uint32_t resumed = new_label(f);
    unless_kind(f, kind, 1, resumed);
    emit3(f, GLECMA_OP_Await, received, done, received);
    jump_to(f, GLECMA_OP_JumpIfFalse, done, resumed);
    emit2(f, GLECMA_OP_LoadInt, kind, 2);
    bind_label(f, resumed);
  } else {
    /* The inner result object is yielded as it is: only its `done` has been read. */
    emit3(f, GLECMA_OP_Yield, received, kind, inner);
  }
  jump_to(f, GLECMA_OP_JumpLoop, 0, loop);
  bind_label(f, end);
  emit2(f, GLECMA_OP_Mov, dst, value);
  f->next_slot = mark;
}

static int32_t suspension_expression(Fn * f, const GLECMA_Node * n, int32_t dst) {
  uint32_t to = temp_dst(f, dst);
  uint32_t mark = f->next_slot;
  const GLECMA_Node * argument = glecma_node_child(n, 0);
  uint32_t value;
  if (argument == NULL) {
    value = alloc_slot(f);
    emit1(f, GLECMA_OP_LoadUndefined, value);
  } else {
    value = (uint32_t)expr(f, argument, -1);
  }
  if (kind_of(n) == GLECMA_NODE_AWAIT_EXPRESSION) {
    emit_await(f, to, value);
  } else if ((glecma_node_flags(n) & GLECMA_NODEF_DELEGATE) != 0) {
    emit_delegation(f, to, value);
  } else {
    uint32_t yielded = alloc_slot(f), received = alloc_slot(f), kind = alloc_slot(f);
    if (in_async(f)) {
      emit_await(f, yielded, value);
    } else {
      emit_iterator_result(f, yielded, value, false);
    }
    emit3(f, GLECMA_OP_Yield, received, kind, yielded);
    emit_resumption(f, received, kind);
    emit2(f, GLECMA_OP_Mov, to, received);
  }
  f->next_slot = mark;
  return (int32_t)to;
}

static void push_target(Fn * f, Target * t, uint32_t kind, const GLECMA_Node ** labels, uint32_t label_count) {
  t->outer = f->targets;
  t->serial = f->serial++;
  t->kind = kind;
  t->brk = new_label(f);
  t->cont = kind == TARGET_LOOP ? new_label(f) : NO_LABEL;
  t->env_depth = f->env_depth;
  t->cont_depth = f->env_depth;
  t->label_count = 0;
  t->close_fin = NULL;
  for (uint32_t i = 0; i < label_count && i < 8u; i++) {
    t->labels[t->label_count++] = labels[i];
  }
  f->targets = t;
}

static void pop_target(Fn * f, Target * t) {
  f->targets = t->outer;
}

static void variable_declaration(Fn * f, const GLECMA_Node * n) {
  Compiler * c = f->c;
  uint32_t flags = glecma_node_flags(n);
  bool is_var = (flags & GLECMA_NODEF_VAR) != 0;
  size_t count = glecma_node_child_count(n);
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * d = glecma_node_child(n, i);
    const GLECMA_Node * target = glecma_node_child(d, 0);
    const GLECMA_Node * init = glecma_node_child(d, 1);
    if (is_pattern_node(target)) {
      // A binding pattern always has an initializer outside a for-in or for-of head.
      uint32_t mark = f->next_slot;
      begin_region(f);
      int32_t v = init == NULL ? 0 : expr(f, init, -1);
      if (init != NULL) {
        if (!is_temp(f, (uint32_t)v, current_mark(f))) {
          uint32_t t = alloc_slot(f);
          emit2(f, GLECMA_OP_Mov, t, v);
          v = (int32_t)t;
        }
        pattern_bind(f, target, (uint32_t)v, is_var ? PAT_VAR : PAT_INIT);
      } else {
        fail(c, GLECMA_ERR_INTERNAL, "a binding pattern has no initializer");
      }
      f->next_slot = mark;
      continue;
    }
    uint32_t symbol = symbol_of_node(c, target);
    uint32_t decl = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
    if (decl == GLECMA_NO_DECL) {
      fail(c, GLECMA_ERR_INTERNAL, "a declared name has no declaration");
      return;
    }
    uint32_t mark = f->next_slot;
    begin_region(f);
    if (init == NULL) {
      if (is_var) {
        continue;
      }
      uint32_t t = alloc_slot(f);
      emit1(f, GLECMA_OP_LoadUndefined, t);
      store_decl(f, decl, t, true, symbol);
    } else {
      const uint16_t * units;
      size_t length;
      (void)text_of(target, 0, &units, &length);
      if (is_var && dynamic_name(f, symbol)) {
        // `var x = v` inside `with` resolves x, which the object may have, before it evaluates v (clause 14.3.2.1).
        Ref ref;
        ref_prepare(f, target, false, false, &ref);
        int32_t v = named_expr(f, init, -1, units, length);
        ref_put(f, &ref, target, (uint32_t)v);
      } else {
        int32_t v = named_expr(f, init, -1, units, length);
        store_decl(f, decl, (uint32_t)v, !is_var, symbol);
      }
    }
    f->next_slot = mark;
  }
}

/* `with` (clause 14.11): the body runs in an object environment of the value. */
static void with_statement(Fn * f, const GLECMA_Node * n) {
  Compiler * c = f->c;
  completion_undefined(f);
  const uint32_t mark = f->next_slot;
  int32_t object = expr(f, glecma_node_child(n, 0), -1);
  const uint32_t scope = find_scope(c, GLECMA_BSCOPE_WITH, glecma_node_start(n));
  if (scope == GLECMA_NO_SCOPE) {
    fail(c, GLECMA_ERR_INTERNAL, "a with statement has no scope");
    return;
  }
  Frame fr;
  memset(&fr, 0, sizeof(fr));
  fr.parent = f->top;
  fr.fn = f;
  fr.scope = scope;
  fr.has_env = true;
  const uint32_t index = f->unit->scope_count;
  GLECMA_UnitScope * us = glecma_unit_add_scope(f->unit);
  if (us == NULL) {
    fail_oom(c);
    return;
  }
  us->kind = GLECMA_SCOPE_WITH;
  us->parent = GLECMA_NO_INDEX;
  for (const Frame * p = fr.parent; p != NULL && p->fn == f; p = p->parent) {
    if (p->unit_scope != GLECMA_NO_INDEX) {
      us->parent = p->unit_scope;
      break;
    }
  }
  fr.unit_scope = index;
  emit2(f, GLECMA_OP_EnterWith, index, object);
  f->next_slot = mark;
  f->top = &fr;
  f->env_depth++;
  f->unit->scopes[index].start = f->unit->code_size;
  f->unit->scopes[index].end = 0;
  stmt_with_labels(f, glecma_node_child(n, 1), NULL, 0);
  frame_end(f, &fr, !failed(c));
}

static void if_statement(Fn * f, const GLECMA_Node * n) {
  completion_undefined(f);
  uint32_t mark = f->next_slot;
  begin_region(f);
  uint32_t other = new_label(f), end = new_label(f);
  const GLECMA_Node * alt = glecma_node_child(n, 2);
  int32_t t = expr(f, glecma_node_child(n, 0), -1);
  jump_to(f, GLECMA_OP_JumpIfFalse, t, other);
  f->next_slot = mark;
  stmt_with_labels(f, glecma_node_child(n, 1), NULL, 0);
  if (alt != NULL) {
    jump_to(f, GLECMA_OP_Jump, 0, end);
  }
  bind_label(f, other);
  if (alt != NULL) {
    stmt_with_labels(f, alt, NULL, 0);
    bind_label(f, end);
  }
}

static void while_statement(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  completion_undefined(f);
  Target t;
  push_target(f, &t, TARGET_LOOP, labels, label_count);
  uint32_t head = new_label(f);
  bind_label(f, head);
  uint32_t mark = f->next_slot;
  begin_region(f);
  set_position(f, glecma_node_child(n, 0), GLECMA_LOCATION_LOOP_TEST);
  int32_t v = expr(f, glecma_node_child(n, 0), -1);
  jump_to(f, GLECMA_OP_JumpIfFalse, v, t.brk);
  f->next_slot = mark;
  stmt_with_labels(f, glecma_node_child(n, 1), NULL, 0);
  bind_label(f, t.cont);
  jump_to(f, GLECMA_OP_JumpLoop, 0, head);
  bind_label(f, t.brk);
  pop_target(f, &t);
}

static void do_while_statement(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  completion_undefined(f);
  Target t;
  push_target(f, &t, TARGET_LOOP, labels, label_count);
  uint32_t head = new_label(f);
  bind_label(f, head);
  stmt_with_labels(f, glecma_node_child(n, 0), NULL, 0);
  bind_label(f, t.cont);
  uint32_t mark = f->next_slot;
  begin_region(f);
  set_position(f, glecma_node_child(n, 1), GLECMA_LOCATION_LOOP_TEST);
  int32_t v = expr(f, glecma_node_child(n, 1), -1);
  jump_to(f, GLECMA_OP_JumpIfFalse, v, t.brk);
  f->next_slot = mark;
  jump_to(f, GLECMA_OP_JumpLoop, 0, head);
  bind_label(f, t.brk);
  pop_target(f, &t);
}

static void for_statement(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  Compiler * c = f->c;
  completion_undefined(f);
  const GLECMA_Node * init = glecma_node_child(n, 0);
  const GLECMA_Node * test = glecma_node_child(n, 1);
  const GLECMA_Node * update = glecma_node_child(n, 2);
  const GLECMA_Node * body = glecma_node_child(n, 3);
  uint32_t slots = f->next_slot;
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_FOR, glecma_node_start(n));
  Frame fr;
  bool framed = scope != GLECMA_NO_SCOPE;
  uint32_t outer_depth = f->env_depth;
  if (framed) {
    frame_begin(f, &fr, scope, true);
    frame_initialize_slots(f, &fr);
  }
  begin_region(f);
  if (init != NULL) {
    uint32_t k = kind_of(init);
    if (k == GLECMA_NODE_VARIABLE_DECLARATION) {
      variable_declaration(f, init);
    } else {
      (void)expr(f, init, -1);
    }
  }
  begin_region(f);
  bool per_iteration = framed && fr.has_env && init != NULL && kind_of(init) == GLECMA_NODE_VARIABLE_DECLARATION &&
      (glecma_node_flags(init) & GLECMA_NODEF_VAR) == 0;
  if (per_iteration) {
    /* CreatePerIterationEnvironment runs once before the first test too (14.7.4.2 step 4): a closure made in the
     * head's initialization keeps the environment the initialization wrote, not the first iteration's copy. */
    emit0(f, GLECMA_OP_CopyScope);
  }
  Target t;
  push_target(f, &t, TARGET_LOOP, labels, label_count);
  t.env_depth = outer_depth;
  uint32_t head = new_label(f);
  bind_label(f, head);
  uint32_t mark = f->next_slot;
  uint32_t exit_in = new_label(f);
  if (test != NULL) {
    set_position(f, test, GLECMA_LOCATION_LOOP_TEST);
    int32_t v = expr(f, test, -1);
    jump_to(f, GLECMA_OP_JumpIfFalse, v, exit_in);
    f->next_slot = mark;
  }
  stmt_with_labels(f, body, NULL, 0);
  bind_label(f, t.cont);
  if (per_iteration) {
    emit0(f, GLECMA_OP_CopyScope);
  }
  if (update != NULL) {
    set_position(f, update, GLECMA_LOCATION_LOOP_UPDATE);
    begin_region(f);
    (void)expr(f, update, -1);
    f->next_slot = mark;
  }
  jump_to(f, GLECMA_OP_JumpLoop, 0, head);
  pop_target(f, &t);
  /* The test's false branch arrives with the loop's scope still entered and pops it; a break has popped its own
   * scopes down to the outer depth already and lands after the pop. */
  bind_label(f, exit_in);
  if (framed) {
    frame_end(f, &fr, fr.has_env);
  }
  bind_label(f, t.brk);
  f->next_slot = slots;
}

/* A handler of the unit reserved at the start of the range it protects, so that the table stays sorted by start with an
 * outer range before the ranges it holds (the verifier's rule); `end` and `target` are written when they are known. */
static GLECMA_Handler * reserve_handler(Fn * f, uint32_t * index, uint32_t kind, uint32_t slot) {
  GLECMA_Handler * h = glecma_unit_add_handler(f->unit);
  if (h == NULL) {
    fail_oom(f->c);
    return NULL;
  }
  *index = f->unit->handler_count - 1u;
  h->start = f->unit->code_size;
  h->end = h->target = 0;
  h->slot = slot;
  h->kind = (uint8_t)kind;
  h->flags = 0;
  return h;
}

/* The protected block and the catch clause of a try statement (the finally block, when there is one, wraps this). */
static void try_catch_part(Fn * f, const GLECMA_Node * block, const GLECMA_Node * handler) {
  Compiler * c = f->c;
  uint32_t slots = f->next_slot;
  uint32_t exception = alloc_slot(f);
  uint32_t hi = 0;
  if (reserve_handler(f, &hi, GLECMA_HANDLER_CATCH, exception) == NULL) {
    return;
  }
  uint32_t start = f->unit->code_size;
  f->catch_depth++;
  stmt_with_labels(f, block, NULL, 0);
  f->catch_depth--;
  uint32_t end = f->unit->code_size;
  uint32_t after = new_label(f);
  jump_to(f, GLECMA_OP_Jump, 0, after);
  uint32_t target = f->unit->code_size;
  if (end == start) {
    /* Nothing in the block can throw: the handler is never entered. */
    f->unit->handler_count--;
    f->next_slot = slots;
    bind_label(f, after);
    return;
  }
  GLECMA_Handler * h = &f->unit->handlers[hi];
  h->end = end;
  h->target = target;
  const GLECMA_Node * param = glecma_node_child(handler, 0);
  const GLECMA_Node * body = glecma_node_child(handler, 1);
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_CATCH, glecma_node_start(handler));
  Frame fr;
  bool framed = scope != GLECMA_NO_SCOPE;
  if (framed) {
    frame_begin(f, &fr, scope, true);
  }
  begin_region(f);
  completion_undefined(f); /* The block's value is dropped with its throw (clause 14.15.3). */
  if (param != NULL) {
    if (is_pattern_node(param)) {
      pattern_bind(f, param, exception, PAT_INIT);
    } else {
      uint32_t symbol = symbol_of_node(c, param);
      uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
      if (d == GLECMA_NO_DECL) {
        fail(c, GLECMA_ERR_INTERNAL, "a catch parameter has no declaration");
        return;
      }
      store_decl(f, d, exception, true, symbol);
    }
  }
  stmt_with_labels(f, body, NULL, 0);
  if (framed) {
    frame_end(f, &fr, !failed(c));
  }
  bind_label(f, after);
  f->next_slot = slots;
}

/* for-in and for-of (clauses 14.7.5.5 to 14.7.5.9). The head's scope holds the let and const names of the head: it is
 * entered once, with the names uninitialized, to evaluate the right-hand side (a read of one is a ReferenceError), and
 * entered again, fresh, for each iteration (a closure made in an iteration keeps that iteration's binding).
 *
 *   for-of   GetIterator; head: IteratorStep (done -> exit); per-iteration scope; bind; body; cont: JumpLoop head.
 *            The bind and the body are under a handler of kind finally, whose finalizer closes the iterator: with
 *            the thrown value pending when the handler caught one (a failure of return() is dropped), else for a
 *            break, a return, or an outer continue (a failure of return() propagates). The step itself is outside
 *            it (a throw from next() does not close), and so is the loop's own continue.
 *   for-in   ForInPrepare (the keys, listed once); head: ForInNext (done -> exit); the same bind and body.
 *
 * Destructuring in the head, and what story 7 reuses for a generator's yield* and for-await, is pattern_bind. */
static void for_in_of_statement(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  Compiler * c = f->c;
  completion_undefined(f);
  const GLECMA_Node * left = glecma_node_child(n, 0);
  const GLECMA_Node * right = glecma_node_child(n, 1);
  const GLECMA_Node * body = glecma_node_child(n, 2);
  const bool is_of = kind_of(n) == GLECMA_NODE_FOR_OF_STATEMENT;
  const bool is_await = (glecma_node_flags(n) & GLECMA_NODEF_AWAIT) != 0;
  uint32_t slots = f->next_slot;
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_FOR, glecma_node_start(n));
  bool framed = scope != GLECMA_NO_SCOPE;
  uint32_t outer_depth = f->env_depth;
  const GLECMA_Node * declarator = NULL;
  bool is_var = false;
  if (kind_of(left) == GLECMA_NODE_VARIABLE_DECLARATION) {
    declarator = glecma_node_child(left, 0);
    is_var = (glecma_node_flags(left) & GLECMA_NODEF_VAR) != 0;
  }
  begin_region(f);
  /* Annex B.3.5: `for (var x = e in o)` evaluates and assigns the initializer first. */
  if (declarator != NULL && glecma_node_child(declarator, 1) != NULL) {
    const GLECMA_Node * target = glecma_node_child(declarator, 0);
    uint32_t symbol = symbol_of_node(c, target);
    uint32_t decl = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
    if (decl == GLECMA_NO_DECL) {
      fail(c, GLECMA_ERR_INTERNAL, "a declared name has no declaration");
      return;
    }
    const uint16_t * units;
    size_t length;
    (void)text_of(target, 0, &units, &length);
    if (dynamic_name(f, symbol)) {
      Ref ref;
      ref_prepare(f, target, false, false, &ref);
      int32_t v = named_expr(f, glecma_node_child(declarator, 1), -1, units, length);
      ref_put(f, &ref, target, (uint32_t)v);
    } else {
      int32_t v = named_expr(f, glecma_node_child(declarator, 1), -1, units, length);
      store_decl(f, decl, (uint32_t)v, false, symbol);
    }
    f->next_slot = slots;
  }
  uint32_t state = alloc_slot(f), next = alloc_slot(f);
  Frame fr;
  if (framed) {
    frame_begin(f, &fr, scope, true);
    frame_initialize_slots(f, &fr);
  }
  begin_region(f);
  int32_t rv = expr(f, right, -1);
  if (is_of) {
    emit3(f, is_await ? GLECMA_OP_GetAsyncIterator : GLECMA_OP_GetIterator, state, next, rv);
  } else {
    emit2(f, GLECMA_OP_ForInPrepare, state, rv);
  }
  if (framed) {
    frame_end(f, &fr, !failed(c));
  }
  f->next_slot = next + 1u;
  uint32_t value = alloc_slot(f);

  Target t;
  push_target(f, &t, TARGET_LOOP, labels, label_count);
  t.env_depth = outer_depth;
  t.cont_depth = outer_depth;
  FinCtx fin;
  memset(&fin, 0, sizeof(fin));
  uint32_t hi = 0;
  bool handler = false;
  if (is_of) {
    fin.outer = f->fin;
    fin.serial = f->serial++;
    fin.env_depth = outer_depth;
    fin.sel = alloc_slot(f);
    fin.val = alloc_slot(f);
    fin.entry = new_label(f);
    fin.closes = true;
    fin.iter = state;
    t.close_fin = &fin;
  }
  uint32_t head = new_label(f), exit_label = new_label(f);
  bind_label(f, head);
  if (is_await) {
    /* The step awaits what `next` answers (clause 14.7.5.6): none of it is under the closing handler. */
    uint32_t mark = f->next_slot;
    uint32_t result = alloc_slot(f), done = alloc_slot(f);
    emit_method_call(f, result, next, state, -1);
    emit_await(f, result, result);
    emit3(f, GLECMA_OP_IteratorDone, done, result, 0);
    jump_to(f, GLECMA_OP_JumpIfTrue, done, exit_label);
    load_property(f, value, result, "value");
    f->next_slot = mark;
  } else if (is_of) {
    int64_t lead[GLECMA_OPERANDS_MAX] = {value, state, next};
    jump_with(f, GLECMA_OP_IteratorStep, lead, exit_label);
  } else {
    int64_t lead[GLECMA_OPERANDS_MAX] = {value, state};
    jump_with(f, GLECMA_OP_ForInNext, lead, exit_label);
  }
  uint32_t start = 0;
  if (is_of) {
    handler = reserve_handler(f, &hi, GLECMA_HANDLER_FINALLY, fin.val) != NULL;
    if (!handler) {
      return;
    }
    start = f->unit->code_size;
    f->fin = &fin;
  }
  Frame it;
  if (framed) {
    frame_begin(f, &it, scope, true);
    frame_initialize_slots(f, &it);
  }
  begin_region(f);
  if (declarator != NULL) {
    const GLECMA_Node * target = glecma_node_child(declarator, 0);
    if (is_pattern_node(target)) {
      pattern_bind(f, target, value, is_var ? PAT_VAR : PAT_INIT);
    } else {
      uint32_t symbol = symbol_of_node(c, target);
      uint32_t decl = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
      if (decl == GLECMA_NO_DECL) {
        fail(c, GLECMA_ERR_INTERNAL, "a declared name has no declaration");
        return;
      }
      if (is_var && dynamic_name(f, symbol)) {
        Ref ref;
        ref_prepare(f, target, false, false, &ref);
        ref_put(f, &ref, target, value);
      } else {
        store_decl(f, decl, value, !is_var, symbol);
      }
    }
  } else if (is_pattern_node(left)) {
    pattern_bind(f, left, value, PAT_ASSIGN);
  } else {
    Ref ref;
    ref_prepare(f, left, false, false, &ref);
    ref_put(f, &ref, left, value);
  }
  begin_region(f);
  stmt_with_labels(f, body, NULL, 0);
  if (framed) {
    frame_end(f, &it, !failed(c));
  }
  uint32_t end = f->unit->code_size;
  if (is_of) {
    f->fin = fin.outer;
  }
  bind_label(f, t.cont);
  jump_to(f, GLECMA_OP_JumpLoop, 0, head);
  pop_target(f, &t);
  if (is_of) {
    if (end != start) {
      GLECMA_Handler * h = &f->unit->handlers[hi];
      h->end = end;
      h->target = f->unit->code_size;
      emit2(f, GLECMA_OP_LoadInt, fin.sel, 1);
      bind_label(f, fin.entry);
      uint32_t test = alloc_slot(f), plain = new_label(f);
      emit4(f, GLECMA_OP_StrictEqualImm, test, fin.sel, 1, new_site(f, GLECMA_OP_StrictEqualImm));
      jump_to(f, GLECMA_OP_JumpIfFalse, test, plain);
      if (is_await) {
        emit_async_close(f, state, true);
      } else {
        emit2(f, GLECMA_OP_IteratorClose, state, 1);
      }
      emit1(f, GLECMA_OP_Rethrow, fin.val);
      bind_label(f, plain);
      if (is_await) {
        emit_async_close(f, state, false);
      } else {
        emit2(f, GLECMA_OP_IteratorClose, state, 0);
      }
      for (uint32_t i = 0; i < fin.exit_count && !failed(c); i++) {
        uint32_t skip = new_label(f);
        emit4(f, GLECMA_OP_StrictEqualImm, test, fin.sel, (int64_t)(2u + i), new_site(f, GLECMA_OP_StrictEqualImm));
        jump_to(f, GLECMA_OP_JumpIfFalse, test, skip);
        emit_exit(f, fin.exits[i].kind, fin.exits[i].target, fin.val, fin.exits[i].node);
        bind_label(f, skip);
      }
    } else {
      f->unit->handler_count--;
    }
    gcu_allocator_free(c->allocator, fin.exits);
  }
  bind_label(f, exit_label);
  bind_label(f, t.brk);
  f->next_slot = slots;
}

static void try_statement(Fn * f, const GLECMA_Node * n) {
  Compiler * c = f->c;
  const GLECMA_Node * block = glecma_node_child(n, 0);
  const GLECMA_Node * handler = glecma_node_child(n, 1);
  const GLECMA_Node * finalizer = glecma_node_child(n, 2);
  completion_undefined(f);
  if (finalizer == NULL) {
    try_catch_part(f, block, handler);
    return;
  }
  /* try B [catch C] finally F (clause 14.15.3): B and C run under a handler of kind finally that stores the exception
   * and sets the completion to 1; every other way out of them (falling off the end, a break, a continue, a return)
   * sets the completion and goes to F; F runs; then the completion says where to go on. An abrupt completion of F
   * itself replaces the pending one, which is what leaving F by a jump does. */
  uint32_t slots = f->next_slot;
  FinCtx fin;
  memset(&fin, 0, sizeof(fin));
  fin.outer = f->fin;
  fin.serial = f->serial++;
  fin.env_depth = f->env_depth;
  fin.sel = alloc_slot(f);
  fin.val = alloc_slot(f);
  fin.entry = new_label(f);
  uint32_t hi = 0;
  if (reserve_handler(f, &hi, GLECMA_HANDLER_FINALLY, fin.val) == NULL) {
    return;
  }
  uint32_t start = f->unit->code_size;
  f->fin = &fin;
  if (handler != NULL) {
    try_catch_part(f, block, handler);
  } else {
    stmt_with_labels(f, block, NULL, 0);
  }
  f->fin = fin.outer;
  uint32_t end = f->unit->code_size;
  bool protects = end != start;
  emit2(f, GLECMA_OP_LoadInt, fin.sel, 0);
  jump_to(f, GLECMA_OP_Jump, 0, fin.entry);
  if (protects) {
    GLECMA_Handler * h = &f->unit->handlers[hi];
    h->end = end;
    h->target = f->unit->code_size;
    emit2(f, GLECMA_OP_LoadInt, fin.sel, 1);
  } else {
    f->unit->handler_count--;
  }
  bind_label(f, fin.entry);
  uint32_t saved = 0;
  if (f->script) {
    /* The finalizer's own completion value is dropped when it completes normally. */
    saved = alloc_slot(f);
    emit2(f, GLECMA_OP_Mov, saved, f->completion);
  }
  completion_undefined(f); /* What an abrupt finalizer with no value of its own completes with. */
  begin_region(f);
  stmt_with_labels(f, finalizer, NULL, 0);
  if (f->script) {
    emit2(f, GLECMA_OP_Mov, f->completion, saved);
  }
  if (!failed(c)) {
    uint32_t test = alloc_slot(f);
    uint32_t skip = new_label(f);
    if (protects) {
      emit4(f, GLECMA_OP_StrictEqualImm, test, fin.sel, 1, new_site(f, GLECMA_OP_StrictEqualImm));
      jump_to(f, GLECMA_OP_JumpIfFalse, test, skip);
      emit1(f, GLECMA_OP_Rethrow, fin.val);
      bind_label(f, skip);
    }
    for (uint32_t i = 0; i < fin.exit_count && !failed(c); i++) {
      uint32_t next = new_label(f);
      emit4(f, GLECMA_OP_StrictEqualImm, test, fin.sel, (int64_t)(2u + i), new_site(f, GLECMA_OP_StrictEqualImm));
      jump_to(f, GLECMA_OP_JumpIfFalse, test, next);
      emit_exit(f, fin.exits[i].kind, fin.exits[i].target, fin.val, fin.exits[i].node);
      bind_label(f, next);
    }
  }
  gcu_allocator_free(c->allocator, fin.exits);
  f->next_slot = slots;
}

static void switch_statement(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  Compiler * c = f->c;
  completion_undefined(f);
  uint32_t slots = f->next_slot;
  uint32_t outer_depth = f->env_depth;
  begin_region(f);
  uint32_t disc = alloc_slot(f);
  (void)expr(f, glecma_node_child(n, 0), (int32_t)disc);
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_BLOCK, glecma_node_start(n));
  Frame fr;
  bool framed = scope != GLECMA_NO_SCOPE;
  if (framed) {
    frame_begin(f, &fr, scope, false);
    frame_initialize_slots(f, &fr);
  }
  begin_region(f);
  size_t count = glecma_node_child_count(n);
  /* Function declarations in any case clause belong to the case block. */
  if (framed) {
    for (size_t i = 1; i < count; i++) {
      hoist_functions(f, glecma_node_child(n, i), 1, scope);
    }
  }
  Target t;
  push_target(f, &t, TARGET_SWITCH, labels, label_count);
  t.env_depth = outer_depth;
  uint32_t case_labels_first = f->label_count;
  for (size_t i = 1; i < count; i++) {
    (void)new_label(f);
  }
  uint32_t default_label = NO_LABEL;
  for (size_t i = 1; i < count && !failed(c); i++) {
    const GLECMA_Node * cs = glecma_node_child(n, i);
    const GLECMA_Node * test = glecma_node_child(cs, 0);
    if (test == NULL) {
      default_label = case_labels_first + (uint32_t)(i - 1u);
      continue;
    }
    uint32_t mark = f->next_slot;
    int32_t v = expr(f, test, -1);
    uint32_t eq = alloc_slot(f);
    emit_binary(f, GLECMA_OP_StrictEqual, eq, disc, (uint32_t)v);
    jump_to(f, GLECMA_OP_JumpIfTrue, eq, case_labels_first + (uint32_t)(i - 1u));
    f->next_slot = mark;
  }
  uint32_t exit_in = new_label(f);
  jump_to(f, GLECMA_OP_Jump, 0, default_label != NO_LABEL ? default_label : exit_in);
  for (size_t i = 1; i < count && !failed(c); i++) {
    bind_label(f, case_labels_first + (uint32_t)(i - 1u));
    stmt_list(f, glecma_node_child(n, i), 1);
  }
  pop_target(f, &t);
  bind_label(f, exit_in);
  if (framed) {
    frame_end(f, &fr, fr.has_env);
  }
  bind_label(f, t.brk);
  f->next_slot = slots;
}

static void annex_b_copy(Fn * f, const GLECMA_Node * n) {
  Compiler * c = f->c;
  const GLECMA_Node * id = glecma_node_child(n, 0);
  if (id == NULL || f->strict) {
    return;
  }
  uint32_t symbol = symbol_of_node(c, id);
  if (symbol == GLECMA_NO_SYMBOL) {
    return;
  }
  uint32_t block_decl = resolve_decl(f, symbol);
  if (block_decl == GLECMA_NO_DECL || (c->an->decls[block_decl].flags & GLECMA_DF_ANNEX_B) == 0) {
    return;
  }
  uint32_t var_decl = glecma_analysis_find(c->an, f->var_scope, symbol);
  if (var_decl == GLECMA_NO_DECL) {
    return;
  }
  uint32_t mark = f->next_slot;
  if (c->eval && f->script && c->annex_slot[symbol] != 0) {
    /* EvalDeclarationInstantiation step 12: whether the block function's value reaches the VariableEnvironment was
     * decided there, and it is stored there, not where the name resolves from here. */
    const uint32_t skip = new_label(f);
    jump_to(f, GLECMA_OP_JumpIfFalse, c->annex_slot[symbol] - 1u, skip);
    int32_t v = load_decl(f, block_decl, -1, symbol);
    const uint32_t base = alloc_slot(f);
    emit1(f, GLECMA_OP_VarEnv, base);
    emit3(f, GLECMA_OP_StoreResolved, base, name_index_symbol(f, symbol), (uint32_t)v);
    bind_label(f, skip);
  } else {
    int32_t v = load_decl(f, block_decl, -1, symbol);
    store_decl(f, var_decl, (uint32_t)v, false, symbol);
  }
  f->next_slot = mark;
}

static void stmt_with_labels(Fn * f, const GLECMA_Node * n, const GLECMA_Node ** labels, uint32_t label_count) {
  Compiler * c = f->c;
  if (n == NULL || !check_stack(c)) {
    return;
  }
  uint32_t kind = kind_of(n);
  uint32_t mark = f->next_slot;
  uint32_t saved_mark = f->stmt_mark;
  begin_region(f);
  switch (kind) {
  case GLECMA_NODE_BLOCK:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    block_body(f, n, 0, find_scope(c, GLECMA_BSCOPE_BLOCK, glecma_node_start(n)), true);
    break;
  case GLECMA_NODE_EMPTY_STATEMENT:
    break;
  case GLECMA_NODE_EXPRESSION_STATEMENT: {
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    (void)expr(f, glecma_node_child(n, 0), f->script ? (int32_t)f->completion : -1);
    break;
  }
  case GLECMA_NODE_VARIABLE_DECLARATION:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    variable_declaration(f, n);
    break;
  case GLECMA_NODE_FUNCTION_DECLARATION:
    annex_b_copy(f, n);
    break;
  case GLECMA_NODE_IF_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    if_statement(f, n);
    break;
  case GLECMA_NODE_WHILE_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    while_statement(f, n, labels, label_count);
    break;
  case GLECMA_NODE_DO_WHILE_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    do_while_statement(f, n, labels, label_count);
    break;
  case GLECMA_NODE_FOR_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    for_statement(f, n, labels, label_count);
    break;
  case GLECMA_NODE_SWITCH_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    switch_statement(f, n, labels, label_count);
    break;
  case GLECMA_NODE_TRY_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    try_statement(f, n);
    break;
  case GLECMA_NODE_RETURN_STATEMENT: {
    const GLECMA_Node * a = glecma_node_child(n, 0);
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    uint32_t r;
    if (a != NULL && tail_allowed(f)) {
      tail_return(f, a);
      break;
    }
    if (a == NULL) {
      r = alloc_slot(f);
      emit1(f, GLECMA_OP_LoadUndefined, r);
    } else {
      r = (uint32_t)expr(f, a, -1);
      if (in_async(f) && in_generator(f)) {
        /* `return v` in an async generator awaits v (clause 14.10.1). */
        uint32_t awaited = alloc_slot(f);
        emit_await(f, awaited, r);
        r = awaited;
      }
    }
    emit_exit(f, FIN_RETURN, NULL, r, n);
    break;
  }
  case GLECMA_NODE_THROW_STATEMENT: {
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    int32_t v = expr(f, glecma_node_child(n, 0), -1);
    emit1(f, GLECMA_OP_Throw, v);
    break;
  }
  case GLECMA_NODE_BREAK_STATEMENT:
  case GLECMA_NODE_CONTINUE_STATEMENT: {
    bool cont = kind == GLECMA_NODE_CONTINUE_STATEMENT;
    const GLECMA_Node * label = glecma_node_child(n, 0);
    Target * t = find_target(f, label, cont);
    if (t == NULL) {
      fail(c, GLECMA_ERR_INTERNAL, "a break or continue has no target");
      break;
    }
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    emit_exit(f, cont ? FIN_CONTINUE : FIN_BREAK, t, 0, NULL);
    break;
  }
  case GLECMA_NODE_LABELLED_STATEMENT: {
    const GLECMA_Node * ls[8];
    uint32_t lc = 0;
    for (uint32_t i = 0; i < label_count && lc < 8u; i++) {
      ls[lc++] = labels[i];
    }
    const GLECMA_Node * body = n;
    while (kind_of(body) == GLECMA_NODE_LABELLED_STATEMENT && lc < 8u) {
      ls[lc++] = glecma_node_child(body, 0);
      body = glecma_node_child(body, 1);
    }
    uint32_t bk = kind_of(body);
    if (bk == GLECMA_NODE_WHILE_STATEMENT || bk == GLECMA_NODE_DO_WHILE_STATEMENT || bk == GLECMA_NODE_FOR_STATEMENT ||
        bk == GLECMA_NODE_FOR_IN_STATEMENT || bk == GLECMA_NODE_FOR_OF_STATEMENT || bk == GLECMA_NODE_SWITCH_STATEMENT) {
      stmt_with_labels(f, body, ls, lc);
    } else {
      Target t;
      push_target(f, &t, TARGET_BLOCK, ls, lc);
      stmt_with_labels(f, body, NULL, 0);
      pop_target(f, &t);
      bind_label(f, t.brk);
    }
    break;
  }
  case GLECMA_NODE_DEBUGGER_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_DEBUGGER);
    emit0(f, GLECMA_OP_Debugger);
    break;
  case GLECMA_NODE_WITH_STATEMENT:
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    with_statement(f, n);
    break;
  case GLECMA_NODE_FOR_IN_STATEMENT:
  case GLECMA_NODE_FOR_OF_STATEMENT:
    for_in_of_statement(f, n, labels, label_count);
    break;
  case GLECMA_NODE_CLASS_DECLARATION: {
    const GLECMA_Node * id = glecma_node_child(n, 0);
    uint32_t symbol = id == NULL ? GLECMA_NO_SYMBOL : symbol_of_node(c, id);
    uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : resolve_decl(f, symbol);
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    int32_t v = class_value(f, n, -1, -1);
    if (d == GLECMA_NO_DECL) {
      if (!failed(c)) {
        fail(c, GLECMA_ERR_INTERNAL, "a class declaration has no binding");
      }
      break;
    }
    store_decl(f, d, (uint32_t)v, true, symbol);
    break;
  }
  case GLECMA_NODE_IMPORT_DECLARATION:
  case GLECMA_NODE_EXPORT_NAMED:
  case GLECMA_NODE_EXPORT_ALL:
    break; /* in the unit's module record; nothing runs */
  case GLECMA_NODE_EXPORT_DECLARATION:
    stmt_with_labels(f, glecma_node_child(n, 0), NULL, 0);
    break;
  case GLECMA_NODE_EXPORT_DEFAULT: {
    const GLECMA_Node * value = glecma_node_child(n, 0);
    const uint32_t vk = kind_of(value);
    if (vk == GLECMA_NODE_FUNCTION_DECLARATION) {
      break; /* made at instantiation */
    }
    if (vk == GLECMA_NODE_CLASS_DECLARATION && glecma_node_child(value, 0) != NULL) {
      stmt_with_labels(f, value, NULL, 0);
      break;
    }
    set_position(f, n, GLECMA_LOCATION_STATEMENT);
    int32_t v;
    if (vk == GLECMA_NODE_CLASS_DECLARATION || ((vk == GLECMA_NODE_FUNCTION_EXPRESSION ||
            vk == GLECMA_NODE_CLASS_EXPRESSION) && glecma_node_child(value, 0) == NULL) ||
        vk == GLECMA_NODE_ARROW_FUNCTION) {
      /* An anonymous definition takes the name `default` (clause 16.2.3.7). */
      if (vk == GLECMA_NODE_CLASS_DECLARATION) {
        const uint32_t name_reg = alloc_slot(f);
        load_string(f, name_reg, default_units, 7u);
        v = class_value(f, value, -1, (int32_t)name_reg);
      } else {
        v = closure_value(f, value, -1, default_units, 7u, true);
      }
    } else {
      v = expr(f, value, -1);
    }
    emit3(f, GLECMA_OP_InitEnv, f->env_depth - 1u, c->default_index, (uint32_t)v);
    break;
  }
  default:
    broken(c, "a statement form");
    break;
  }
  f->next_slot = mark;
  f->stmt_mark = saved_mark;
}

/* ---- Functions and the script ------------------------------------------------------------------- */

typedef struct Attempt {
  GLECMA_Unit * unit;
  bool overflow;
} Attempt;

static void fn_release(Compiler * c, Fn * f) {
  gcu_allocator_free(c->allocator, f->labels);
  gcu_allocator_free(c->allocator, f->fixups);
  gcu_allocator_free(c->allocator, f->name_of_symbol);
}

/* The unit's header, from what the analysis knows of the scope. */
static void unit_header(Fn * f, uint32_t kind, size_t start, size_t end, uint32_t summary_flags) {
  Compiler * c = f->c;
  GLECMA_Unit * u = f->unit;
  u->kind = kind;
  u->flags = 0;
  if (f->strict) {
    u->flags |= GLECMA_UNIT_STRICT;
  }
  if (f->function_node != NULL && !f->script) {
    uint32_t node_flags = glecma_node_flags(f->function_node);
    if ((node_flags & GLECMA_NODEF_GENERATOR) != 0) {
      u->flags |= GLECMA_UNIT_GENERATOR;
    }
    if ((node_flags & GLECMA_NODEF_ASYNC) != 0) {
      u->flags |= GLECMA_UNIT_ASYNC;
    }
  }
  if (((summary_flags & GLECMA_SF_ARGUMENTS) != 0 && !f->arrow) || f->has_rest) {
    u->flags |= GLECMA_UNIT_USES_ARGUMENTS;
  }
  if ((summary_flags & (GLECMA_SF_THIS | GLECMA_SF_EVAL)) != 0) {
    u->flags |= GLECMA_UNIT_NEEDS_THIS;
  }
  if ((summary_flags & (GLECMA_SF_NEW_TARGET | GLECMA_SF_EVAL)) != 0) {
    u->flags |= GLECMA_UNIT_NEEDS_NEW_TARGET;
  }
  u->ordinal = c->ordinal_of[f->scope];
  u->level = f->level;
  u->script = glecma_script_retain(c->script);
  u->source_start = start;
  u->source_end = end;
  memcpy(u->identity, c->identity, sizeof(u->identity));
  if (c->builtin) {
    /* A built-in unit is privileged and has a visibility and no feature set. A function whose name begins with an
     * underscore is a private helper, which no frame shows; the others are public built-ins. */
    u->privileged = 1;
    u->visibility = GLECMA_VISIBILITY_PRIVATE_HELPER;
    const GLECMA_Node * id = f->script || f->function_node == NULL ? NULL : glecma_node_child(f->function_node, 0);
    const uint16_t * units;
    size_t length;
    if (id != NULL && text_of(id, 0, &units, &length) && length > 0 && units[0] != '_') {
      u->visibility = GLECMA_VISIBILITY_PUBLIC_BUILTIN;
    }
    if (glecma_unit_add_set(u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION) != GLECMA_OK) {
      fail_oom(c);
    }
  } else if (c->features != NULL) {
    u->features = *c->features;
    u->features.size = (uint32_t)sizeof(u->features);
  }
  if (!c->builtin && kind == GLECMA_FNKIND_FUNCTION &&
      (u->flags & (GLECMA_UNIT_STRICT | GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) == 0) {
    u->flags |= GLECMA_UNIT_KEEPS_ARGUMENTS;
  }
}

/* The restart description: the parameters the body may write. A parameter is written when an instruction names
 * its slot as a destination; a function that reads its arguments through an arguments object, or can run text
 * that names them (direct eval, `with`), may write any of them, so all are listed. The list is ascending. */
static bool record_written_params(Compiler * c, GLECMA_Unit * u) {
  if (u->param_count == 0 || u->written_param_count != 0) {
    return true;
  }
  const bool all = (u->flags & (GLECMA_UNIT_USES_ARGUMENTS | GLECMA_UNIT_DIRECT_EVAL | GLECMA_UNIT_HAS_WITH)) != 0;
  uint8_t * written = glecma_unit_alloc(u, u->param_count, 1u);
  if (written == NULL) {
    fail_oom(c);
    return false;
  }
  uint32_t total = 0;
  for (uint32_t i = 0; i < u->param_count && all; i++) {
    written[i] = 1;
    total++;
  }
  for (uint32_t pc = 0; !all && pc < u->code_size;) {
    GLECMA_Instruction in;
    if (!glecma_decode(u->bytes, u->code_size, pc, &in)) {
      break;
    }
    for (uint32_t i = 0; i < in.info->operand_count; i++) {
      uint8_t kind = in.info->operands[i];
      if ((kind == GLECMA_OPERAND_W || kind == GLECMA_OPERAND_RW) && in.operands[i] >= 0 &&
          (uint64_t)in.operands[i] < u->param_count && written[in.operands[i]] == 0) {
        written[in.operands[i]] = 1;
        total++;
      }
    }
    pc += in.length;
  }
  uint32_t * list = total == 0 ? NULL : glecma_unit_alloc(u, total, sizeof(uint32_t));
  if (total != 0 && list == NULL) {
    u->allocator->free_fn(u->allocator->ctx, written);
    fail_oom(c);
    return false;
  }
  uint32_t n = 0;
  for (uint32_t i = 0; i < u->param_count; i++) {
    if (written[i] != 0) {
      list[n++] = i;
    }
  }
  u->allocator->free_fn(u->allocator->ctx, written);
  u->written_params = list;
  u->written_param_count = total;
  return true;
}

static bool finish_unit(Fn * f) {
  Compiler * c = f->c;
  GLECMA_Unit * u = f->unit;
  resolve_fixups(f);
  if (failed(c) || f->overflow) {
    return false;
  }
  uint32_t slots = f->max_slot;
  if (slots < u->param_count) {
    slots = u->param_count;
  }
  if (glecma_unit_set_slots(u, slots) != GLECMA_OK) {
    fail_oom(c);
    return false;
  }
  if (f->raw_slot != 0) {
    u->slot_types[f->raw_slot] = GLECMA_SLOT_RAW;
  }
  if (!record_written_params(c, u)) {
    return false;
  }
  GLECMA_VerifyError ve = {GLECMA_VERIFY_OK, 0};
  GLECMA_SealOptions options = {c->builtin ? GLECMA_ORIGIN_IMAGE : GLECMA_ORIGIN_COMPILER, &c->limits, &ve};
  GLECMA_Failure failure = {0};
  failure.size = (uint32_t)sizeof(failure);
  GLECMA_Result r = glecma_unit_seal(u, &options, &failure);
  if (r != GLECMA_OK) {
    c->verify_rule = ve.rule;
    c->verify_offset = ve.offset;
    if (r == GLECMA_ERR_OOM) {
      fail_oom(c);
    } else if (r == GLECMA_ERR_LIMIT) {
      c->result = r;
      c->message = failure.message != NULL ? failure.message : "a limit";
      c->limit_name = failure.limit;
    } else {
      fail(c, GLECMA_ERR_INTERNAL, ve.rule != GLECMA_VERIFY_OK ? glecma_verify_rule_name(ve.rule)
                                                              : "the compiler made a unit that does not seal");
    }
    return false;
  }
  return true;
}

static uint32_t inner_context(uint32_t unit_kind, uint32_t enclosing, bool strict);

static bool simple_param(const GLECMA_Node * p, bool * has_default) {
  uint32_t k = kind_of(p);
  if (k == GLECMA_NODE_IDENTIFIER) {
    return true;
  }
  if (k == GLECMA_NODE_ASSIGNMENT_PATTERN && kind_of(glecma_node_child(p, 0)) == GLECMA_NODE_IDENTIFIER) {
    *has_default = true;
    return true;
  }
  return false;
}

/* Whether a parameter holds an expression (a default or a computed key): ContainsExpression (clause 15.1.3). */
static bool holds_expression(Compiler * c, const GLECMA_Node * p) {
  if (p == NULL || !check_stack(c)) {
    return false;
  }
  const uint32_t kind = kind_of(p);
  if (kind == GLECMA_NODE_ASSIGNMENT_PATTERN ||
      (kind == GLECMA_NODE_PROPERTY && (glecma_node_flags(p) & GLECMA_NODEF_COMPUTED) != 0)) {
    return true;
  }
  for (size_t i = 0; i < glecma_node_child_count(p); i++) {
    if (holds_expression(c, glecma_node_child(p, i))) {
      return true;
    }
  }
  return false;
}

/* One try at a function. Fills `*att`; on `overflow` the caller tries again with wide jumps. */
static void function_attempt(Compiler * c, Fn * outer, const GLECMA_Node * node, uint32_t unit_kind, uint32_t scope,
    bool wide, Attempt * att) {
  Fn f;
  memset(&f, 0, sizeof(f));
  att->unit = NULL;
  att->overflow = false;
  f.c = c;
  f.outer = outer;
  f.scope = scope;
  f.var_scope = scope;
  f.kind = unit_kind;
  f.wide_jumps = wide;
  f.arrow = arrow_kind(unit_kind);
  f.chain_nullish = NO_LABEL;
  f.top = outer != NULL ? outer->top : (c->function_mode ? &c->outer_frame : NULL);
  f.level = outer != NULL ? outer->level + 1u : c->root_level;
  f.function_node = node;
  const GLECMA_ScopeInfo * sc = &c->an->scopes[scope];
  const GLECMA_Node * params = glecma_node_child(node, 1);
  const GLECMA_Node * body = glecma_node_child(node, 2);
  bool expression_body = (glecma_node_flags(node) & GLECMA_NODEF_EXPRESSION_BODY) != 0;
  f.strict = (outer != NULL ? outer->strict : c->root_strict) || (!expression_body && body != NULL &&
      (glecma_node_flags(body) & GLECMA_NODEF_STRICT) != 0) || (glecma_node_flags(node) & GLECMA_NODEF_STRICT) != 0;
  f.ctx = inner_context(unit_kind, outer != NULL ? outer->ctx : c->root_ctx, f.strict);
  f.params = params;
  f.param_total = params == NULL ? 0u : (uint32_t)glecma_node_child_count(params);
  bool simple = true;
  uint32_t formal = 0;
  bool counting = true;
  for (uint32_t i = 0; i < f.param_total; i++) {
    const GLECMA_Node * p = glecma_node_child(params, i);
    bool d = false;
    if (!simple_param(p, &d)) {
      /* A pattern or a rest element: the list is not simple (clause 15.1.5), and a rest parameter is not counted. */
      simple = false;
      f.has_rest = f.has_rest || kind_of(p) == GLECMA_NODE_REST_ELEMENT;
    } else if (d) {
      simple = false;
    }
    /* ExpectedArgumentCount (clause 15.1.5): a pattern with no initializer counts, as a child's record counts it. */
    counting = counting && kind_of(p) != GLECMA_NODE_ASSIGNMENT_PATTERN && kind_of(p) != GLECMA_NODE_REST_ELEMENT;
    if (counting) {
      formal++;
    }
  }
  f.param_tdz = !simple;
  /* A sloppy function with a simple parameter list that names `arguments` gets a mapped arguments object. */
  uint32_t arguments_decl = f.arrow ? GLECMA_NO_DECL : glecma_analysis_find(c->an, scope, glecma_analysis_symbol(c->an, (const uint16_t[]){'a','r','g','u','m','e','n','t','s'}, 9));
  if (arguments_decl != GLECMA_NO_DECL && c->an->decls[arguments_decl].kind != GLECMA_ADECL_ARGUMENTS &&
      !(c->an->decls[arguments_decl].kind == GLECMA_BDECL_VAR && (c->an->decls[arguments_decl].flags & GLECMA_DF_PARAM) == 0)) {
    /* A parameter, a function or a lexical declaration named arguments replaces it (a plain var does not: it takes
     * the object as its first value, clause 10.2.11 step 22 and 28). */
    arguments_decl = GLECMA_NO_DECL;
  }
  uint32_t body_scope = expression_body || body == NULL ? GLECMA_NO_SCOPE : find_scope(c, GLECMA_BSCOPE_BODY, glecma_node_start(body));
  if (body_scope != GLECMA_NO_SCOPE) {
    f.var_scope = body_scope;
  }
  f.has_arguments_object = arguments_decl != GLECMA_NO_DECL;
  f.mapped_arguments = f.has_arguments_object && !f.strict && simple;
  /* Sloppy direct evals (clause 10.2.11): which environments their variables go to. With an expression in the parameter
   * list the parameters' own environment is not one: an eval in the list declares outside it, and one in the body in
   * the body's. */
  const bool eval_here = !f.strict && c->an->scopes[scope].direct_eval;
  const bool eval_body = !f.strict && body_scope != GLECMA_NO_SCOPE && c->an->scopes[body_scope].direct_eval;
  bool has_expression = body_scope != GLECMA_NO_SCOPE;
  for (uint32_t i = 0; expression_body && !has_expression && i < f.param_total; i++) {
    has_expression = holds_expression(c, glecma_node_child(params, i));
  }
  const bool eval_outside = eval_here && has_expression;
  const bool eval_concise = eval_outside && expression_body;
  uint32_t name_decl = GLECMA_NO_DECL;
  if (eval_here || eval_body) {
    for (uint32_t i = 0; i < sc->decl_count; i++) {
      uint32_t id = c->an->decl_order[sc->decl_first + i];
      if (c->an->decls[id].kind == GLECMA_BDECL_FUNCTION_NAME) {
        name_decl = id;
      }
    }
  }
  c->marks[scope] = (uint8_t)((eval_here ? MARK_LEAKY : 0u) | (eval_here && !eval_outside ? MARK_ENV : 0u) |
      (eval_outside ? MARK_NOT_VAR : 0u) | (name_decl != GLECMA_NO_DECL ? MARK_NAME_OUT : 0u));
  if (body_scope != GLECMA_NO_SCOPE) {
    c->marks[body_scope] = (uint8_t)(eval_body ? MARK_LEAKY | MARK_ENV | MARK_VAR : 0u);
  }
  GLECMA_Unit * u;
  GLECMA_Failure failure = {0};
  failure.size = (uint32_t)sizeof(failure);
  if (glecma_unit_new(c->allocator, &u, &failure) != GLECMA_OK) {
    fail_oom(c);
    return;
  }
  f.unit = u;
  f.name_of_symbol_count = c->an->symbol_count;
  f.name_of_symbol = gcu_allocator_calloc(c->allocator, c->an->symbol_count + 1u, sizeof(uint32_t));
  if (f.name_of_symbol == NULL) {
    fail_oom(c);
    glecma_unit_release(u);
    return;
  }
  unit_header(&f, unit_kind, glecma_node_start(node), glecma_node_end(node), sc->flags);
  u->param_count = f.param_total;
  u->formal_length = formal;
  /* A function that can see an arguments object keeps every argument it was called with in the slot after the
   * parameters: the interpreter stores the argument list there at the call, because the parameter slots hold
   * only as many arguments as there are parameters. A sloppy plain function keeps the slot too, for a read of its
   * `arguments` property from outside. */
  f.next_slot = f.param_total + (((u->flags & (GLECMA_UNIT_USES_ARGUMENTS | GLECMA_UNIT_KEEPS_ARGUMENTS)) != 0) ? 1u : 0u);
  f.max_slot = f.next_slot;
  if (c->builtin) {
    f.raw_slot = alloc_slot(&f); /* above the parameters and below every local, so no value shares it */
  }
  set_position(&f, node, GLECMA_LOCATION_STATEMENT);
  emit0(&f, GLECMA_OP_Entry);
  /* An async function's body, from its parameters on, is under a handler that rejects its promise (clause 27.7.5.1):
   * whatever leaves it by a throw is the rejection. */
  const bool settles = (u->flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) == GLECMA_UNIT_ASYNC;
  uint32_t rejection = 0, rejection_handler = 0;
  if (settles) {
    rejection = alloc_slot(&f);
    if (reserve_handler(&f, &rejection_handler, GLECMA_HANDLER_CATCH, rejection) == NULL) {
      glecma_unit_release(u);
      fn_release(c, &f);
      return;
    }
  }
  if (unit_kind == GLECMA_FNKIND_CONSTRUCTOR) {
    // A base class's object gets the class's fields and private methods before the body runs (clause 10.2.2 step 6.b).
    uint32_t t = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadThis, t);
    emit1(&f, GLECMA_OP_InitializeInstanceElements, t);
    f.next_slot = t;
  }
  Frame name_frame, eval_frame, fr;
  if (name_decl != GLECMA_NO_DECL) {
    synthetic_frame(&f, &name_frame, scope, GLECMA_SCOPE_BLOCK, name_decl);
  }
  if (eval_outside && !failed(c)) {
    synthetic_frame(&f, &eval_frame, scope, GLECMA_SCOPE_FUNCTION, GLECMA_NO_DECL);
  }
  frame_begin(&f, &fr, scope, true);
  frame_initialize_slots(&f, &fr);
  begin_region(&f);
  /* The function's own name binding, a function expression's. */
  for (uint32_t i = 0; i < sc->decl_count && !failed(c); i++) {
    uint32_t id = c->an->decl_order[sc->decl_first + i];
    const GLECMA_Decl * d = &c->an->decls[id];
    if (d->kind == GLECMA_BDECL_FUNCTION_NAME) {
      uint32_t t = alloc_slot(&f);
      emit1(&f, GLECMA_OP_LoadCallee, t);
      store_decl(&f, id, t, true, d->symbol);
      f.next_slot = t;
    }
  }
  if (!simple) {
    /* A list with a default, a pattern or a rest (clause 10.2.11): the arguments object comes first, then each
     * parameter is initialized in order, from the argument in its slot, and the names are in their temporal dead
     * zone until their turn, so a default reads an earlier parameter and a later one is a ReferenceError. */
    if (arguments_decl != GLECMA_NO_DECL && !failed(c)) {
      uint32_t t = alloc_slot(&f);
      emit2(&f, GLECMA_OP_CreateUnmappedArguments, t, new_site(&f, GLECMA_OP_CreateUnmappedArguments));
      store_decl(&f, arguments_decl, t, true, c->an->decls[arguments_decl].symbol);
      f.next_slot = t;
    }
    for (uint32_t i = 0; i < f.param_total && !failed(c); i++) {
      const GLECMA_Node * p = glecma_node_child(params, i);
      uint32_t mark = f.next_slot;
      begin_region(&f);
      if (kind_of(p) == GLECMA_NODE_REST_ELEMENT) {
        const GLECMA_Node * target = glecma_node_child(p, 0);
        uint32_t arr = alloc_slot(&f);
        emit3(&f, GLECMA_OP_CreateRestArray, arr, i, new_site(&f, GLECMA_OP_CreateRestArray));
        if (is_pattern_node(target)) {
          pattern_bind(&f, target, arr, PAT_INIT);
        } else {
          bind_identifier(&f, target, arr, PAT_INIT);
        }
      } else {
        PatTarget pt;
        pat_begin(&f, p, PAT_INIT, &pt);
        pat_value(&f, &pt, i, PAT_INIT);
      }
      f.next_slot = mark;
    }
  } else {
  /* Parameters: the move into the environment. */
  for (uint32_t i = 0; i < f.param_total && !failed(c); i++) {
    const GLECMA_Node * id = glecma_node_child(params, i);
    if (f.mapped_arguments) {
      emit3(&f, GLECMA_OP_InitEnv, 0, i, i);
      continue;
    }
    uint32_t symbol = symbol_of_node(c, id);
    uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : glecma_analysis_find(c->an, scope, symbol);
    if (d != GLECMA_NO_DECL && c->bind[d].home == HOME_ENV && param_position(&f, symbol) == i) {
      emit3(&f, GLECMA_OP_InitEnv, 0, c->bind[d].index, i);
      c->bind[d].initialized = 1;
    }
  }
  if (arguments_decl != GLECMA_NO_DECL && !failed(c)) {
    uint32_t t = alloc_slot(&f);
    uint32_t op = f.mapped_arguments ? GLECMA_OP_CreateMappedArguments : GLECMA_OP_CreateUnmappedArguments;
    emit2(&f, op, t, new_site(&f, op));
    store_decl(&f, arguments_decl, t, true, c->an->decls[arguments_decl].symbol);
    f.next_slot = t;
  }
  }
  if (expression_body) {
    /* A concise body's own eval declares in an environment of the body's, over the parameters. */
    Frame concise_frame;
    if (eval_concise && !failed(c)) {
      synthetic_frame(&f, &concise_frame, scope, GLECMA_SCOPE_FUNCTION, GLECMA_NO_DECL);
      c->marks[scope] |= MARK_SHADOW;
    }
    if (tail_allowed(&f)) {
      tail_return(&f, body);
    } else {
      int32_t v = expr(&f, body, -1);
      emit_return(&f, (uint32_t)v, body);
    }
    if (eval_concise && !failed(c)) {
      c->marks[scope] &= (uint8_t)~MARK_SHADOW;
      frame_end(&f, &concise_frame, false);
    }
  } else {
    Frame body_frame;
    if (body_scope != GLECMA_NO_SCOPE && !failed(c)) {
      /* The parameter list holds an expression: the body's vars, functions and lexical declarations are in an
       * environment of their own, made once the parameters are all initialized (clause 10.2.11 steps 27 to 30). A var
       * that is also a parameter's name (or `arguments`) starts from that binding's value; a function overrides it. */
      frame_begin(&f, &body_frame, body_scope, true);
      frame_initialize_slots(&f, &body_frame);
      begin_region(&f);
      const GLECMA_ScopeInfo * bs = &c->an->scopes[body_scope];
      for (uint32_t i = 0; i < bs->decl_count && !failed(c); i++) {
        uint32_t id = c->an->decl_order[bs->decl_first + i];
        const GLECMA_Decl * d = &c->an->decls[id];
        if (d->kind != GLECMA_BDECL_VAR || (d->flags & GLECMA_DF_FUNCTION_VALUE) != 0) {
          continue;
        }
        uint32_t outer_decl = glecma_analysis_find(c->an, scope, d->symbol);
        if (outer_decl == GLECMA_NO_DECL || (c->an->decls[outer_decl].kind != GLECMA_BDECL_PARAM &&
                c->an->decls[outer_decl].kind != GLECMA_ADECL_ARGUMENTS)) {
          continue;
        }
        uint32_t mark = f.next_slot;
        int32_t v = load_decl(&f, outer_decl, -1, d->symbol);
        store_decl(&f, id, (uint32_t)v, true, d->symbol);
        f.next_slot = mark;
      }
    }
    hoist_functions(&f, body, 0, f.var_scope);
    if ((u->flags & GLECMA_UNIT_GENERATOR) != 0) {
      /* The generator object is made once the declarations are instantiated (clause 27.5.3.1). */
      emit0(&f, GLECMA_OP_InitialYield);
    }
    stmt_list(&f, body, 0);
    uint32_t t = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadUndefined, t);
    emit_return(&f, t, NULL);
    if (body_scope != GLECMA_NO_SCOPE && !failed(c)) {
      frame_end(&f, &body_frame, false);
    }
  }
  frame_end(&f, &fr, false);
  if (eval_outside && !failed(c)) {
    frame_end(&f, &eval_frame, false);
  }
  if (name_decl != GLECMA_NO_DECL && !failed(c)) {
    frame_end(&f, &name_frame, false);
  }
  if (settles && !failed(c)) {
    GLECMA_Handler * h = &f.unit->handlers[rejection_handler];
    h->end = f.unit->code_size;
    h->target = f.unit->code_size;
    emit2(&f, GLECMA_OP_AsyncSettle, rejection, 1);
  }
  bool ok = finish_unit(&f);
  bool overflow = f.overflow;
  fn_release(c, &f);
  if (!ok) {
    glecma_unit_release(u);
    att->overflow = overflow && !failed(c);
    return;
  }
  att->unit = u;
}

/* The context flags the code inside a function is in, from the context around it (what a re-parse of a function
 * written inside it is given). The same rules as the re-parse goal's own: a plain function is given its own
 * `new.target`, a method its `super.x` as well, an arrow takes what it inherits. */
#define ARROW_INHERITS (GLECMA_CONTEXT_NEW_TARGET | GLECMA_CONTEXT_SUPER_PROPERTY | GLECMA_CONTEXT_SUPER_CALL | \
    GLECMA_CONTEXT_FIELD_INITIALIZER | GLECMA_CONTEXT_STATIC_BLOCK)

static uint32_t inner_context(uint32_t unit_kind, uint32_t enclosing, bool strict) {
  uint32_t own;
  switch (unit_kind) {
  case GLECMA_FNKIND_ARROW:
  case GLECMA_FNKIND_ASYNC_ARROW:
    own = enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE | ARROW_INHERITS);
    own |= (enclosing & GLECMA_CONTEXT_STATIC_BLOCK) != 0 ? GLECMA_CONTEXT_FIELD_INITIALIZER : 0u;
    own &= ~(uint32_t)GLECMA_CONTEXT_STATIC_BLOCK;
    own |= unit_kind == GLECMA_FNKIND_ASYNC_ARROW ? GLECMA_CONTEXT_AWAIT : 0u;
    break;
  case GLECMA_FNKIND_METHOD:
  case GLECMA_FNKIND_GETTER:
  case GLECMA_FNKIND_SETTER:
    own = (enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE)) | GLECMA_CONTEXT_NEW_TARGET |
        GLECMA_CONTEXT_SUPER_PROPERTY;
    break;
  case GLECMA_FNKIND_FIELD_INITIALIZER:
    own = (enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE)) | GLECMA_CONTEXT_NEW_TARGET |
        GLECMA_CONTEXT_SUPER_PROPERTY | GLECMA_CONTEXT_FIELD_INITIALIZER;
    break;
  case GLECMA_FNKIND_STATIC_BLOCK:
    own = (enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE)) | GLECMA_CONTEXT_NEW_TARGET |
        GLECMA_CONTEXT_SUPER_PROPERTY | GLECMA_CONTEXT_STATIC_BLOCK;
    break;
  case GLECMA_FNKIND_CONSTRUCTOR:
  case GLECMA_FNKIND_DERIVED_CONSTRUCTOR:
    own = (enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE)) | GLECMA_CONTEXT_NEW_TARGET |
        GLECMA_CONTEXT_SUPER_PROPERTY;
    own |= unit_kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR ? GLECMA_CONTEXT_SUPER_CALL : 0u;
    break;
  default:
    own = (enclosing & (GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE)) | GLECMA_CONTEXT_NEW_TARGET;
    own |= unit_kind == GLECMA_FNKIND_GENERATOR || unit_kind == GLECMA_FNKIND_ASYNC_GENERATOR ? GLECMA_CONTEXT_YIELD : 0u;
    own |= unit_kind == GLECMA_FNKIND_ASYNC_FUNCTION || unit_kind == GLECMA_FNKIND_ASYNC_GENERATOR ? GLECMA_CONTEXT_AWAIT : 0u;
    break;
  }
  return strict ? own | GLECMA_CONTEXT_STRICT : own;
}

static uint32_t binding_decl_kind(uint32_t binding_kind) {
  switch (binding_kind) {
  case BKIND_FUNCTION: return GLECMA_BDECL_FUNCTION;
  case BKIND_LET: return GLECMA_BDECL_LET;
  case BKIND_CONST: return GLECMA_BDECL_CONST;
  case BKIND_CLASS: return GLECMA_BDECL_CLASS;
  case BKIND_PARAM: return GLECMA_BDECL_PARAM;
  case BKIND_FUNCTION_NAME: return GLECMA_BDECL_FUNCTION_NAME;
  case BKIND_CATCH: return GLECMA_BDECL_CATCH_PARAM;
  case BKIND_ARGUMENTS: return GLECMA_ADECL_ARGUMENTS;
  default: return GLECMA_BDECL_VAR;
  }
}

/* The uncompiled constant of the function at `node` (its scope is `scope`): everything the function needs to be
 * read again and compiled alone, and nothing of the tree. */
static bool fill_uncompiled(Fn * f, const GLECMA_Node * node, uint32_t unit_kind, uint32_t scope,
    GLECMA_Uncompiled * k) {
  Compiler * c = f->c;
  const GLECMA_Analysis * an = c->an;
  const GLECMA_ScopeInfo * sc = &an->scopes[scope];
  memset(k, 0, sizeof(*k));
  k->start = glecma_node_start(node);
  k->end = glecma_node_end(node);
  k->kind = unit_kind;
  const GLECMA_Node * body = glecma_node_child(node, 2);
  bool expression_body = (glecma_node_flags(node) & GLECMA_NODEF_EXPRESSION_BODY) != 0;
  bool strict = f->strict || (!expression_body && body != NULL && (glecma_node_flags(body) & GLECMA_NODEF_STRICT) != 0) ||
      (glecma_node_flags(node) & GLECMA_NODEF_STRICT) != 0;
  k->flags = (f->ctx & GLECMA_CONTEXT_FUNCTION_MASK) | (strict ? GLECMA_CONTEXT_STRICT : 0u) |
      (kind_of(node) == GLECMA_NODE_FUNCTION_DECLARATION ? GLECMA_FNCTX_DECLARATION : 0u) |
      (inside_dynamic(f) ? GLECMA_UNCOMPILED_DYNAMIC : 0u);
  k->suspends = ((glecma_node_flags(node) & GLECMA_NODEF_GENERATOR) != 0 ? GLECMA_UNIT_GENERATOR : 0u) |
      ((glecma_node_flags(node) & GLECMA_NODEF_ASYNC) != 0 ? GLECMA_UNIT_ASYNC : 0u);
  k->summary = sc->flags & GLECMA_SUMMARY_MASK;
  if ((sc->flags & GLECMA_SF_SUPER_CALL) != 0) {
    k->summary |= GLECMA_SUMMARY_SUPER;
  }
  k->ordinal = c->ordinal_of[scope];
  k->level = f->level + 1u;
  const GLECMA_Node * params = glecma_node_child(node, 1);
  size_t count = params == NULL ? 0 : glecma_node_child_count(params);
  for (size_t i = 0; i < count; i++) {
    uint32_t pk = kind_of(glecma_node_child(params, i));
    if (pk == GLECMA_NODE_ASSIGNMENT_PATTERN || pk == GLECMA_NODE_REST_ELEMENT) {
      break;
    }
    k->formal_length++;
  }
  /* The private names the function can use, which a re-parse needs to accept the `#x` it reads (clause 15.7.1): those
   * of its free names that are private (their `#` is the binding's, not the name's), and, with a direct eval in it,
   * every one visible, since the eval code may name any. */
  {
    NameList list = {NULL, 0, 0};
    for (uint32_t i = 0; i < sc->free_count; i++) {
      uint32_t symbol = an->free_names[sc->free_first + i];
      if (an->symbol_lengths[symbol] > 1u && an->symbol_units[symbol][0] == '#') {
        name_list_add(c, &list, an->symbol_units[symbol] + 1, an->symbol_lengths[symbol] - 1u);
      }
    }
    if ((sc->flags & GLECMA_SF_EVAL) != 0) {
      visible_private_names(c, sc->parent, &list);
    }
    if (list.count != 0) {
      k->private_names = glecma_unit_alloc(f->unit, list.count, sizeof(*k->private_names));
      if (k->private_names == NULL) {
        fail_oom(c);
      } else {
        for (uint32_t i = 0; i < list.count; i++) {
          k->private_names[k->private_name_count++] = name_index_text(f, list.names[i].units, list.names[i].length);
        }
      }
    }
    gcu_allocator_free(c->allocator, list.names);
    if (failed(c)) {
      return false;
    }
  }
  /* The free names, each resolved from the scope around the function. */
  if (sc->free_count != 0) {
    k->free = glecma_unit_alloc(f->unit, sc->free_count, sizeof(*k->free));
    if (k->free == NULL) {
      fail_oom(c);
      return false;
    }
  }
  for (uint32_t i = 0; i < sc->free_count; i++) {
    uint32_t symbol = an->free_names[sc->free_first + i];
    uint32_t d = GLECMA_NO_DECL;
    for (uint32_t s = sc->parent; s != GLECMA_NO_SCOPE && d == GLECMA_NO_DECL; s = an->scopes[s].parent) {
      uint32_t found = glecma_analysis_find(an, s, symbol);
      if (found != GLECMA_NO_DECL && decl_visible(f, &an->decls[found])) {
        d = found;
      }
    }
    if (d == GLECMA_NO_DECL || dynamic_name(f, symbol)) {
      continue; /* not declared in the script, or behind a `with`: looked up by name, as any unresolved name is */
    }
    const GLECMA_Decl * decl = &an->decls[d];
    const BindInfo * b = &c->bind[d];
    GLECMA_FreeBinding * fb = &k->free[k->free_count];
    memset(fb, 0, sizeof(*fb));
    if (b->home == HOME_ENV) {
      fb->home = GLECMA_FREE_ENVIRONMENT;
      fb->hops = bind_hops(f, b);
      fb->index = b->index;
    } else if (b->home == HOME_GLOBAL) {
      fb->home = GLECMA_FREE_GLOBAL;
    } else {
      fail(c, GLECMA_ERR_INTERNAL, "a name a function reads is not in an environment");
      return false;
    }
    const bool lexical = bind_lexical(decl, b);
    fb->kind = binding_kind(decl);
    fb->check = lexical && (!b->initialized || b->no_elide) ? 1u : 0u;
    fb->name = name_index_symbol(f, symbol);
    k->free_count++;
  }
  return !failed(c);
}

/* The cap a failure is, or none: the failure of a function to compile that is the function's alone. */
static uint32_t cap_of_failure(const Compiler * c) {
  uint32_t cap = c->result == GLECMA_ERR_LIMIT ? glecma_compiler_cap_of_limit(c->limit_name) : (uint32_t)GLECMA_CAP_NONE;
  // Running out of native stack is of where the compile ran, not of the function: it is recorded in no constant.
  return cap == GLECMA_CAP_NATIVE_STACK ? (uint32_t)GLECMA_CAP_NONE : cap;
}

static void clear_failure(Compiler * c) {
  c->result = GLECMA_OK;
  c->message = NULL;
  c->limit_name = NULL;
  c->reason = NULL;
  c->verify_rule = 0;
  c->verify_offset = 0;
}

static void uncompiled_destroy(Fn * f, GLECMA_Uncompiled * k) {
  if (k->free != NULL) {
    f->unit->allocator->free_fn(f->unit->allocator->ctx, k->free);
  }
  if (k->private_names != NULL) {
    f->unit->allocator->free_fn(f->unit->allocator->ctx, k->private_names);
  }
}

/* Adds the function at `node` as a constant of the unit being compiled; its index. The constant is the function
 * left to be compiled when it is first called, and in the eager mode the unit itself, unless the function meets a
 * cap, which the constant then records (the script does not fail). */
static uint32_t compile_function_kind(Fn * f, const GLECMA_Node * node, uint32_t unit_kind) {
  Compiler * c = f->c;
  uint32_t scope_kind = arrow_kind(unit_kind) ? GLECMA_BSCOPE_ARROW : GLECMA_BSCOPE_FUNCTION;
  uint32_t scope = find_scope(c, scope_kind, glecma_node_start(node));
  if (scope == GLECMA_NO_SCOPE) {
    fail(c, GLECMA_ERR_INTERNAL, "a function has no scope");
    return 0;
  }
  if (!check_stack(c)) {
    return 0;
  }
  GLECMA_Uncompiled k;
  memset(&k, 0, sizeof(k));
  GLECMA_Unit * made = NULL;
  uint32_t cap = GLECMA_CAP_NONE;
  if (!c->eager) {
    if (!fill_uncompiled(f, node, unit_kind, scope, &k)) {
      if (!failed(c)) {
        fail_oom(c);
      }
      uncompiled_destroy(f, &k);
      return 0;
    }
  } else {
    if (!c->builtin && !fill_uncompiled(f, node, unit_kind, scope, &k)) {
      uncompiled_destroy(f, &k);
      return 0;
    }
    if (!c->builtin && f->level + 1u > c->limits.function_depth) {
      cap = GLECMA_CAP_FUNCTION_DEPTH;
    } else {
      Attempt att;
      function_attempt(c, f, node, unit_kind, scope, false, &att);
      if (att.unit == NULL && att.overflow) {
        function_attempt(c, f, node, unit_kind, scope, true, &att);
      }
      if (att.unit == NULL) {
        cap = c->builtin ? (uint32_t)GLECMA_CAP_NONE : cap_of_failure(c);
        if (cap == GLECMA_CAP_NONE) {
          if (!failed(c)) {
            fail(c, GLECMA_ERR_INTERNAL, "a function was not made");
          }
          if (!c->builtin) {
            uncompiled_destroy(f, &k);
          }
          return 0;
        }
        clear_failure(c);
      } else {
        made = att.unit;
      }
    }
  }
  uint32_t index = f->unit->constant_count;
  GLECMA_Constant * constant = glecma_unit_add_constant(f->unit);
  if (constant == NULL) {
    if (made != NULL) {
      glecma_unit_release(made);
    }
    if (!c->builtin) {
      uncompiled_destroy(f, &k);
    }
    fail_oom(c);
    return 0;
  }
  if (made != NULL) {
    constant->type = GLECMA_CONSTANT_UNIT;
    constant->u.unit = made; /* the draft's own reference goes to the parent */
    if (!c->builtin) {
      uncompiled_destroy(f, &k);
    }
  } else {
    k.compiler_cap = cap;
    constant->type = GLECMA_CONSTANT_UNCOMPILED;
    constant->u.uncompiled = k;
  }
  return index;
}

/* ---- Classes ----------------------------------------------------------------------------------- */

/* The constructor of a class that has none (clause 15.7.14 step 14): a function with no parameters whose text is the
 * class's. A base class's returns at once, and the call makes its object. */
static void default_constructor_attempt(Compiler * c, Fn * outer, const GLECMA_Node * cls, uint32_t scope, bool wide,
    bool derived, Attempt * att) {
  Fn f;
  memset(&f, 0, sizeof(f));
  att->unit = NULL;
  att->overflow = false;
  f.c = c;
  f.outer = outer;
  f.scope = scope;
  f.var_scope = scope;
  const uint32_t kind = derived ? GLECMA_FNKIND_DERIVED_CONSTRUCTOR : GLECMA_FNKIND_CONSTRUCTOR;
  f.kind = kind;
  f.has_rest = derived; // the derived one keeps its arguments, to pass them on
  f.wide_jumps = wide;
  f.chain_nullish = NO_LABEL;
  f.top = outer->top;
  f.level = outer->level + 1u;
  f.function_node = cls;
  f.strict = true;
  f.ctx = inner_context(kind, outer->ctx, true);
  GLECMA_Unit * u;
  GLECMA_Failure failure = {0};
  failure.size = (uint32_t)sizeof(failure);
  if (glecma_unit_new(c->allocator, &u, &failure) != GLECMA_OK) {
    fail_oom(c);
    return;
  }
  f.unit = u;
  f.name_of_symbol_count = c->an->symbol_count;
  f.name_of_symbol = gcu_allocator_calloc(c->allocator, c->an->symbol_count + 1u, sizeof(uint32_t));
  if (f.name_of_symbol == NULL) {
    fail_oom(c);
    glecma_unit_release(u);
    return;
  }
  unit_header(&f, kind, glecma_node_start(cls), glecma_node_end(cls), 0);
  // The slot after the (no) parameters holds the argument list of a function that keeps it.
  f.next_slot = derived ? 1u : 0u;
  f.max_slot = f.next_slot;
  set_position(&f, cls, GLECMA_LOCATION_STATEMENT);
  emit0(&f, GLECMA_OP_Entry);
  if (derived) {
    // constructor(...args) { super(...args); }, without the iteration of the array that would make (clause 15.7.14 step 14)
    uint32_t bound = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadUninitialized, bound);
    uint32_t array = alloc_slot(&f);
    emit3(&f, GLECMA_OP_CreateRestArray, array, 0, new_site(&f, GLECMA_OP_CreateRestArray));
    uint32_t made = alloc_slot(&f);
    emit3(&f, GLECMA_OP_SuperCallSpread, made, array, new_site(&f, GLECMA_OP_SuperCallSpread));
    emit1(&f, GLECMA_OP_BindThis, bound);
    emit2(&f, GLECMA_OP_Mov, bound, made);
    emit1(&f, GLECMA_OP_InitializeInstanceElements, made);
    uint32_t none = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadUndefined, none);
    uint32_t out = alloc_slot(&f);
    emit3(&f, GLECMA_OP_DerivedReturn, out, none, bound);
    emit1(&f, GLECMA_OP_Return, out);
  } else {
    uint32_t t = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadThis, t);
    emit1(&f, GLECMA_OP_InitializeInstanceElements, t);
    emit1(&f, GLECMA_OP_LoadUndefined, t);
    emit1(&f, GLECMA_OP_Return, t);
  }
  bool ok = finish_unit(&f);
  bool overflow = f.overflow;
  fn_release(c, &f);
  if (!ok) {
    glecma_unit_release(u);
    att->overflow = overflow && !failed(c);
    return;
  }
  att->unit = u;
}

/* The constant of the default constructor of the class `cls`: always the unit itself, which is a handful of
 * instructions, in both compile modes. */
static uint32_t default_constructor(Fn * f, const GLECMA_Node * cls, bool derived) {
  Compiler * c = f->c;
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_FUNCTION, glecma_node_start(cls));
  if (scope == GLECMA_NO_SCOPE) {
    fail(c, GLECMA_ERR_INTERNAL, "a class without a constructor has no scope for one");
    return 0;
  }
  Attempt att;
  default_constructor_attempt(c, f, cls, scope, false, derived, &att);
  if (att.unit == NULL && att.overflow) {
    default_constructor_attempt(c, f, cls, scope, true, derived, &att);
  }
  if (att.unit == NULL) {
    if (!failed(c)) {
      fail(c, GLECMA_ERR_INTERNAL, "a default constructor was not made");
    }
    return 0;
  }
  uint32_t index = f->unit->constant_count;
  GLECMA_Constant * constant = glecma_unit_add_constant(f->unit);
  if (constant == NULL) {
    glecma_unit_release(att.unit);
    fail_oom(c);
    return 0;
  }
  constant->type = GLECMA_CONSTANT_UNIT;
  constant->u.unit = att.unit;
  return index;
}

/* ---- Fields and static blocks: units of their own ----------------------------------------------- */

/* The scope of the initializer of the field at `member`: the first FIELD_INIT scope that begins inside it (a class
 * inside the initializer has scopes of its own, which begin later). */
static uint32_t find_field_scope(Compiler * c, const GLECMA_Node * member) {
  const size_t from = glecma_node_start(member), to = glecma_node_end(member);
  uint32_t best = GLECMA_NO_SCOPE;
  for (uint32_t i = 0; i < c->an->scope_count; i++) {
    const GLECMA_ScopeInfo * sc = &c->an->scopes[i];
    if (sc->kind == GLECMA_BSCOPE_FIELD_INIT && sc->start >= from && sc->start < to &&
        (best == GLECMA_NO_SCOPE || sc->start < c->an->scopes[best].start)) {
      best = i;
    }
  }
  return best;
}

/* The unit of a field's initializer (a function of no parameters whose body is the expression, called with the instance
 * as `this`; one that names an anonymous function after a public key takes the key as its argument) or of a static
 * block (the statements). `name_units` names an anonymous function of a private field (its `#x`); `key_param` says the
 * unit takes the key. Both are made whole, in both compile modes: they are small and have no lazy form. */
static void member_unit_attempt(Compiler * c, Fn * outer, const GLECMA_Node * member, uint32_t scope, bool wide,
    bool key_param, const uint16_t * name_units, size_t name_length, Attempt * att) {
  Fn f;
  memset(&f, 0, sizeof(f));
  att->unit = NULL;
  att->overflow = false;
  const bool block = kind_of(member) == GLECMA_NODE_STATIC_BLOCK;
  const GLECMA_Node * value = block ? NULL : glecma_node_child(member, 1);
  const uint32_t kind = block ? GLECMA_FNKIND_STATIC_BLOCK : GLECMA_FNKIND_FIELD_INITIALIZER;
  f.c = c;
  f.outer = outer;
  f.scope = scope;
  f.var_scope = scope;
  f.kind = kind;
  f.wide_jumps = wide;
  f.chain_nullish = NO_LABEL;
  f.top = outer->top;
  f.level = outer->level + 1u;
  f.function_node = member;
  f.strict = true;
  f.ctx = inner_context(kind, outer->ctx, true);
  const GLECMA_ScopeInfo * sc = &c->an->scopes[scope];
  GLECMA_Unit * u;
  GLECMA_Failure failure = {0};
  failure.size = (uint32_t)sizeof(failure);
  if (glecma_unit_new(c->allocator, &u, &failure) != GLECMA_OK) {
    fail_oom(c);
    return;
  }
  f.unit = u;
  f.name_of_symbol_count = c->an->symbol_count;
  f.name_of_symbol = gcu_allocator_calloc(c->allocator, c->an->symbol_count + 1u, sizeof(uint32_t));
  if (f.name_of_symbol == NULL) {
    fail_oom(c);
    glecma_unit_release(u);
    return;
  }
  unit_header(&f, kind, block ? glecma_node_start(member) : glecma_node_start(value),
      block ? glecma_node_end(member) : glecma_node_end(value), sc->flags);
  u->param_count = key_param ? 1u : 0u;
  u->formal_length = 0;
  f.next_slot = u->param_count;
  f.max_slot = f.next_slot;
  set_position(&f, block ? member : value, GLECMA_LOCATION_STATEMENT);
  emit0(&f, GLECMA_OP_Entry);
  Frame fr;
  frame_begin(&f, &fr, scope, true);
  frame_initialize_slots(&f, &fr);
  begin_region(&f);
  if (block) {
    hoist_functions(&f, member, 0, scope);
    stmt_list(&f, member, 0);
    uint32_t t = alloc_slot(&f);
    emit1(&f, GLECMA_OP_LoadUndefined, t);
    emit1(&f, GLECMA_OP_Return, t);
  } else {
    int32_t v;
    if (anonymous_function(value)) {
      if (name_units != NULL) {
        v = closure_value(&f, value, -1, name_units, name_length, true);
      } else if (kind_of(value) == GLECMA_NODE_CLASS_EXPRESSION) {
        v = class_value(&f, value, -1, 0);
      } else {
        v = closure_value(&f, value, -1, NULL, 0, false);
        emit3(&f, GLECMA_OP_SetFunctionName, (uint32_t)v, 0, 0);
      }
    } else {
      v = expr(&f, value, -1);
    }
    set_position(&f, value, GLECMA_LOCATION_RETURN);
    emit1(&f, GLECMA_OP_Return, (uint32_t)v);
  }
  frame_end(&f, &fr, false);
  bool ok = finish_unit(&f);
  bool overflow = f.overflow;
  fn_release(c, &f);
  if (!ok) {
    glecma_unit_release(u);
    att->overflow = overflow && !failed(c);
    return;
  }
  att->unit = u;
}

/* The constant of the unit of a field's initializer or a static block (see member_unit_attempt). */
static uint32_t member_unit(Fn * f, const GLECMA_Node * member, bool key_param, const uint16_t * name_units,
    size_t name_length) {
  Compiler * c = f->c;
  const bool block = kind_of(member) == GLECMA_NODE_STATIC_BLOCK;
  uint32_t scope = block ? find_scope(c, GLECMA_BSCOPE_STATIC_BLOCK, glecma_node_start(member))
                         : find_field_scope(c, member);
  if (scope == GLECMA_NO_SCOPE) {
    fail(c, GLECMA_ERR_INTERNAL, "a class field or static block has no scope");
    return 0;
  }
  if (!check_stack(c)) {
    return 0;
  }
  Attempt att;
  member_unit_attempt(c, f, member, scope, false, key_param, name_units, name_length, &att);
  if (att.unit == NULL && att.overflow) {
    member_unit_attempt(c, f, member, scope, true, key_param, name_units, name_length, &att);
  }
  if (att.unit == NULL) {
    if (!failed(c)) {
      fail(c, GLECMA_ERR_INTERNAL, "a field initializer was not made");
    }
    return 0;
  }
  uint32_t index = f->unit->constant_count;
  GLECMA_Constant * constant = glecma_unit_add_constant(f->unit);
  if (constant == NULL) {
    glecma_unit_release(att.unit);
    fail_oom(c);
    return 0;
  }
  constant->type = GLECMA_CONSTANT_UNIT;
  constant->u.unit = att.unit;
  return index;
}

/* What a class keeps of one private name while its elements are evaluated. */
typedef struct PrivateInfo {
  uint32_t symbol;
  uint32_t name_reg;  /* the private name itself */
  uint32_t first_reg; /* a method's function, an accessor's getter */
  uint32_t second_reg; /* an accessor's setter */
  bool accessor;
  bool is_static;
  bool method;        /* a method or an accessor (a field has neither register) */
} PrivateInfo;

/* One field or static block, kept until the class's elements are all evaluated. */
typedef struct ClassElement {
  bool block;
  bool is_static;
  bool is_private;
  uint32_t key_reg;  /* the property key, or the private name */
  uint32_t init_reg; /* the initializer function (undefined when the field has none), or the block's function */
} ClassElement;

static PrivateInfo * private_info(PrivateInfo * list, uint32_t count, uint32_t symbol) {
  for (uint32_t i = 0; i < count; i++) {
    if (list[i].symbol == symbol) {
      return &list[i];
    }
  }
  return NULL;
}

/* A call of `fn` with `this` and at most one argument; the value is not kept. */
static void call_with_this(Fn * f, uint32_t dst, uint32_t fn, uint32_t this_reg, int32_t arg) {
  uint32_t first = alloc_slot(f);
  emit2(f, GLECMA_OP_Mov, first, this_reg);
  uint32_t count = 1u;
  if (arg >= 0) {
    uint32_t second = alloc_slot(f);
    emit2(f, GLECMA_OP_Mov, second, (uint32_t)arg);
    count = 2u;
  }
  emit5(f, GLECMA_OP_CallWithThis, dst, fn, first, count, new_site(f, GLECMA_OP_CallWithThis));
}

/* A class (clause 15.7.14): the class scope with the inner name binding in its dead zone and the private names made,
 * the constructor, the methods and accessors on the prototype object and on the constructor, then the inner binding,
 * the instance elements kept on the constructor, and the static elements run in order. `name_reg` holds the name a
 * class with none of its own is given (clause 8.4.5), or is negative. The class's value is the constructor. */
static int32_t class_value(Fn * f, const GLECMA_Node * n, int32_t dst, int32_t name_reg) {
  Compiler * c = f->c;
  const GLECMA_Node * id = glecma_node_child(n, 0);
  const GLECMA_Node * heritage = glecma_node_child(n, 1);
  const GLECMA_Node * body = glecma_node_child(n, 2);
  const bool derived = heritage != NULL;
  const GLECMA_Node * ctor = NULL;
  size_t count = glecma_node_child_count(body);
  for (size_t i = 0; i < count; i++) {
    const GLECMA_Node * m = glecma_node_child(body, i);
    if (kind_of(m) == GLECMA_NODE_METHOD_DEFINITION && (glecma_node_flags(m) & GLECMA_NODEF_CONSTRUCTOR) != 0) {
      ctor = glecma_node_child(m, 1);
    }
  }
  uint32_t scope = find_scope(c, GLECMA_BSCOPE_CLASS, glecma_node_start(n));
  if (scope == GLECMA_NO_SCOPE) {
    fail(c, GLECMA_ERR_INTERNAL, "a class has no scope");
    return 0;
  }
  if (!check_stack(c)) {
    return 0;
  }
  const GLECMA_Analysis * an = c->an;
  const GLECMA_ScopeInfo * sc = &an->scopes[scope];
  uint32_t private_count = 0;
  for (uint32_t i = 0; i < sc->decl_count; i++) {
    const GLECMA_Decl * d = &an->decls[an->decl_order[sc->decl_first + i]];
    if (an->symbol_lengths[d->symbol] != 0 && an->symbol_units[d->symbol][0] == '#') {
      private_count++;
    }
  }
  PrivateInfo * privates = NULL;
  ClassElement * elements = NULL;
  if (private_count != 0) {
    privates = gcu_allocator_calloc(c->allocator, private_count, sizeof(*privates));
    if (privates == NULL) {
      fail_oom(c);
      return 0;
    }
  }
  if (count != 0) {
    elements = gcu_allocator_calloc(c->allocator, count, sizeof(*elements));
    if (elements == NULL) {
      gcu_allocator_free(c->allocator, privates);
      fail_oom(c);
      return 0;
    }
  }
  uint32_t element_count = 0;
  uint32_t to = temp_dst(f, dst);
  uint32_t slots = f->next_slot;
  Frame fr;
  frame_begin(f, &fr, scope, true);
  frame_initialize_slots(f, &fr);
  begin_region(f);
  uint32_t first = alloc_slot(f); // the parent of the prototype object, the parent of F, F's name
  uint32_t second = alloc_slot(f);
  uint32_t third = alloc_slot(f);
  emit1(f, GLECMA_OP_LoadUndefined, first);
  emit1(f, GLECMA_OP_LoadUndefined, second);
  // The private names, made before anything of the class is evaluated (clause 15.7.14 step 6): one identity for each name
  // for each evaluation of the class, kept in a hidden binding of the class scope that its functions capture.
  {
    uint32_t at = 0;
    for (uint32_t i = 0; i < sc->decl_count && !failed(c); i++) {
      uint32_t decl = an->decl_order[sc->decl_first + i];
      const GLECMA_Decl * d = &an->decls[decl];
      if (an->symbol_lengths[d->symbol] == 0 || an->symbol_units[d->symbol][0] != '#') {
        continue;
      }
      PrivateInfo * pi = &privates[at++];
      pi->symbol = d->symbol;
      pi->name_reg = alloc_slot(f);
      emit2(f, GLECMA_OP_NewPrivateName, pi->name_reg, name_index_symbol(f, d->symbol));
      store_decl(f, decl, pi->name_reg, true, d->symbol);
    }
    for (size_t i = 0; i < count && !failed(c); i++) {
      const GLECMA_Node * m = glecma_node_child(body, i);
      if (kind_of(m) != GLECMA_NODE_METHOD_DEFINITION || kind_of(glecma_node_child(m, 0)) != GLECMA_NODE_PRIVATE_NAME) {
        continue;
      }
      uint32_t flags = glecma_node_flags(m);
      PrivateInfo * pi = private_info(privates, private_count, private_symbol(c, glecma_node_child(m, 0)));
      if (pi == NULL) {
        fail(c, GLECMA_ERR_INTERNAL, "a private method has no name");
        break;
      }
      pi->method = true;
      pi->is_static = (flags & GLECMA_NODEF_STATIC) != 0;
      if ((flags & (GLECMA_NODEF_GETTER | GLECMA_NODEF_SETTER)) != 0 && !pi->accessor) {
        pi->accessor = true;
        pi->second_reg = alloc_slot(f);
        emit1(f, GLECMA_OP_LoadUndefined, pi->second_reg);
      }
      if (pi->first_reg == 0) {
        pi->first_reg = alloc_slot(f);
        emit1(f, GLECMA_OP_LoadUndefined, pi->first_reg);
      }
    }
  }
  if (derived && !failed(c)) {
    // The heritage is evaluated in the class scope (its name is in its dead zone), then checked, then its `prototype`
    // is read, a dispatch step when that is a getter (clause 15.7.14 steps 8 to 10); null means no parent object and
    // %Function.prototype% for the constructor's.
    uint32_t inner = f->next_slot;
    int32_t hv = expr(f, heritage, -1);
    emit2(f, GLECMA_OP_CheckHeritage, (uint32_t)hv, 0);
    uint32_t is_null = new_label(f), done = new_label(f);
    jump_to(f, GLECMA_OP_JumpIfNullish, (uint32_t)hv, is_null);
    {
      static const uint16_t prototype[] = {'p', 'r', 'o', 't', 'o', 't', 'y', 'p', 'e'};
      emit4(f, GLECMA_OP_GetNamed, first, (uint32_t)hv, name_index_text(f, prototype, 9), new_site(f, GLECMA_OP_GetNamed));
    }
    emit2(f, GLECMA_OP_CheckHeritage, first, 1);
    emit2(f, GLECMA_OP_Mov, second, (uint32_t)hv);
    jump_to(f, GLECMA_OP_Jump, 0, done);
    bind_label(f, is_null);
    emit1(f, GLECMA_OP_LoadNull, first);
    bind_label(f, done);
    f->next_slot = inner;
  }
  uint32_t constant = 0;
  if (!failed(c)) {
    constant = ctor != NULL
        ? compile_function_kind(f, ctor, derived ? GLECMA_FNKIND_DERIVED_CONSTRUCTOR : GLECMA_FNKIND_CONSTRUCTOR)
        : default_constructor(f, n, derived);
  }
  // The constructor's [[SourceText]] is the whole class's (clause 15.7.14), whether it is written or not; its own
  // range stays what a first call parses again.
  if (!failed(c) && ctor != NULL) {
    f->unit->constants[constant].text_start = glecma_node_start(n);
    f->unit->constants[constant].text_end = glecma_node_end(n);
  }
  if (failed(c)) {
    gcu_allocator_free(c->allocator, privates);
    gcu_allocator_free(c->allocator, elements);
    return (int32_t)to;
  }
  if (name_reg >= 0) {
    emit2(f, GLECMA_OP_Mov, third, (uint32_t)name_reg);
  } else {
    const uint16_t * units = NULL;
    size_t length = 0;
    if (id == NULL || !text_of(id, 0, &units, &length)) {
      units = NULL;
      length = 0;
    }
    load_string(f, third, units, length);
  }
  uint32_t ctor_reg = alloc_slot(f);
  emit3(f, GLECMA_OP_CreateClass, ctor_reg, constant, first);
  uint32_t proto_reg = alloc_slot(f);
  {
    static const uint16_t prototype[] = {'p', 'r', 'o', 't', 'o', 't', 'y', 'p', 'e'};
    emit4(f, GLECMA_OP_GetNamed, proto_reg, ctor_reg, name_index_text(f, prototype, 9), new_site(f, GLECMA_OP_GetNamed));
  }
  uint16_t * private_text = NULL; // the `#x` text of the member being evaluated
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * m = glecma_node_child(body, i);
    uint32_t flags = glecma_node_flags(m);
    const uint32_t mk = kind_of(m);
    if (mk == GLECMA_NODE_METHOD_DEFINITION && (flags & GLECMA_NODEF_CONSTRUCTOR) != 0) {
      continue;
    }
    if (mk == GLECMA_NODE_STATIC_BLOCK) {
      // The block is a function called with the class as `this` once the class is defined (clause 15.7.14 step 31).
      ClassElement * e = &elements[element_count++];
      e->block = true;
      e->is_static = true;
      uint32_t k = member_unit(f, m, false, NULL, 0);
      if (failed(c)) {
        break;
      }
      e->init_reg = alloc_slot(f);
      emit3(f, GLECMA_OP_CreateClosure, e->init_reg, k, new_site(f, GLECMA_OP_CreateClosure));
      emit2(f, GLECMA_OP_SetHomeObject, e->init_reg, ctor_reg);
      continue;
    }
    const GLECMA_Node * key = glecma_node_child(m, 0);
    const bool is_private = kind_of(key) == GLECMA_NODE_PRIVATE_NAME;
    const bool is_static = (flags & GLECMA_NODEF_STATIC) != 0;
    uint32_t inner = f->next_slot;
    uint32_t key_reg = 0;
    PrivateInfo * pi = NULL;
    const uint16_t * private_units = NULL;
    size_t private_length = 0;
    gcu_allocator_free(c->allocator, private_text); // the last member's
    private_text = NULL;
    if (is_private) {
      pi = private_info(privates, private_count, private_symbol(c, key));
      if (pi == NULL) {
        fail(c, GLECMA_ERR_INTERNAL, "a private member has no name");
        break;
      }
      key_reg = pi->name_reg;
      const uint16_t * units;
      size_t length;
      (void)text_of(key, 0, &units, &length);
      private_text = gcu_allocator_calloc(c->allocator, length + 1u, sizeof(uint16_t));
      if (private_text == NULL) {
        fail_oom(c);
        break;
      }
      private_text[0] = '#';
      memcpy(private_text + 1, units, length * sizeof(uint16_t));
      private_units = private_text;
      private_length = length + 1u;
    } else if ((flags & GLECMA_NODEF_COMPUTED) != 0) {
      int32_t kv = expr(f, key, -1);
      if (mk == GLECMA_NODE_FIELD_DEFINITION) {
        key_reg = alloc_slot(f); // kept: the field's definition uses it later
        inner = f->next_slot;
      } else {
        key_reg = alloc_slot(f);
      }
      emit_unary(f, GLECMA_OP_ToPropertyKey, key_reg, (uint32_t)kv);
    } else {
      uint32_t name = 0;
      int32_t reg = -1;
      bool is_name = false;
      if (!literal_key(f, key, &name, &reg, &is_name)) {
        break;
      }
      if (is_name) {
        const uint16_t * units;
        size_t length;
        (void)text_of(key, 0, &units, &length);
        key_reg = alloc_slot(f);
        load_string(f, key_reg, units, length);
      } else {
        key_reg = (uint32_t)reg;
      }
      if (mk == GLECMA_NODE_FIELD_DEFINITION) {
        inner = f->next_slot;
      }
    }
    if (mk == GLECMA_NODE_FIELD_DEFINITION) {
      const GLECMA_Node * value = glecma_node_child(m, 1);
      ClassElement * e = &elements[element_count++];
      e->is_static = is_static;
      e->is_private = is_private;
      e->key_reg = key_reg;
      e->init_reg = alloc_slot(f);
      inner = f->next_slot;
      if (value == NULL) {
        emit1(f, GLECMA_OP_LoadUndefined, e->init_reg);
      } else {
        const bool takes_key = anonymous_function(value) && !is_private;
        uint32_t k = member_unit(f, m, takes_key, private_units, private_length);
        if (failed(c)) {
          break;
        }
        emit3(f, GLECMA_OP_CreateClosure, e->init_reg, k, new_site(f, GLECMA_OP_CreateClosure));
        emit2(f, GLECMA_OP_SetHomeObject, e->init_reg, is_static ? ctor_reg : proto_reg);
      }
      f->next_slot = inner;
      continue;
    }
    uint32_t method_kind = (flags & GLECMA_NODEF_GETTER) != 0 ? 1u : (flags & GLECMA_NODEF_SETTER) != 0 ? 2u : 0u;
    uint32_t unit_kind = method_kind == 1 ? GLECMA_FNKIND_GETTER : method_kind == 2 ? GLECMA_FNKIND_SETTER : GLECMA_FNKIND_METHOD;
    const GLECMA_Node * fn = glecma_node_child(m, 1);
    uint32_t closure = alloc_slot(f);
    uint32_t k = compile_function_kind(f, fn, unit_kind);
    if (failed(c)) {
      break;
    }
    emit3(f, GLECMA_OP_CreateClosure, closure, k, new_site(f, GLECMA_OP_CreateClosure));
    if (is_private) {
      // A private method is no property: its function is kept to be added to the objects (clause 7.3.28), named for its
      // private name, with the home object it gives `super`.
      uint32_t text = alloc_slot(f);
      load_string(f, text, private_units, private_length);
      emit3(f, GLECMA_OP_SetFunctionName, closure, text, method_kind);
      emit2(f, GLECMA_OP_SetHomeObject, closure, is_static ? ctor_reg : proto_reg);
      emit2(f, GLECMA_OP_Mov, method_kind == 2 ? pi->second_reg : pi->first_reg, closure);
    } else {
      emit4(f, GLECMA_OP_DefineMethod, is_static ? ctor_reg : proto_reg, key_reg, closure, method_kind);
    }
    f->next_slot = inner;
  }
  gcu_allocator_free(c->allocator, private_text);
  if (!failed(c) && id != NULL) {
    uint32_t symbol = symbol_of_node(c, id);
    uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : glecma_analysis_find(c->an, scope, symbol);
    if (d != GLECMA_NO_DECL) {
      store_decl(f, d, ctor_reg, true, symbol);
    }
  }
  if (!failed(c)) {
    // What each instance gets, kept on the constructor for InitializeInstanceElements: the private methods and
    // accessors, then the fields in order (clause 15.7.14 steps 29 to 30).
    uint32_t mark = f->next_slot;
    uint32_t rows = 0;
    for (uint32_t i = 0; i < private_count; i++) {
      rows += privates[i].method && !privates[i].is_static ? 1u : 0u;
    }
    for (uint32_t i = 0; i < element_count; i++) {
      rows += !elements[i].block && !elements[i].is_static ? 1u : 0u;
    }
    if (rows != 0) {
      uint32_t array = alloc_slot(f);
      emit3(f, GLECMA_OP_NewArray, array, 0, new_site(f, GLECMA_OP_NewArray));
      uint32_t cell = alloc_slot(f);
      for (uint32_t i = 0; i < private_count; i++) {
        const PrivateInfo * pi = &privates[i];
        if (!pi->method || pi->is_static) {
          continue;
        }
        load_number(f, cell, pi->accessor ? 1.0 : 0.0);
        emit2(f, GLECMA_OP_ArrayPush, array, cell);
        emit2(f, GLECMA_OP_ArrayPush, array, pi->name_reg);
        emit2(f, GLECMA_OP_ArrayPush, array, pi->first_reg);
        if (pi->accessor) {
          emit2(f, GLECMA_OP_ArrayPush, array, pi->second_reg);
        } else {
          emit1(f, GLECMA_OP_LoadUndefined, cell);
          emit2(f, GLECMA_OP_ArrayPush, array, cell);
        }
      }
      for (uint32_t i = 0; i < element_count; i++) {
        const ClassElement * e = &elements[i];
        if (e->block || e->is_static) {
          continue;
        }
        load_number(f, cell, e->is_private ? 3.0 : 2.0);
        emit2(f, GLECMA_OP_ArrayPush, array, cell);
        emit2(f, GLECMA_OP_ArrayPush, array, e->key_reg);
        emit2(f, GLECMA_OP_ArrayPush, array, e->init_reg);
        emit1(f, GLECMA_OP_LoadUndefined, cell);
        emit2(f, GLECMA_OP_ArrayPush, array, cell);
      }
      emit2(f, GLECMA_OP_SetInstanceElements, ctor_reg, array);
    }
    // The static private methods and accessors, then the static fields and blocks in order, with the class as `this`
    // (clause 15.7.14 steps 31 to 33).
    for (uint32_t i = 0; i < private_count; i++) {
      const PrivateInfo * pi = &privates[i];
      if (!pi->method || !pi->is_static) {
        continue;
      }
      if (pi->accessor) {
        emit4(f, GLECMA_OP_AddPrivateAccessor, ctor_reg, pi->name_reg, pi->first_reg, pi->second_reg);
      } else {
        emit3(f, GLECMA_OP_AddPrivateMethod, ctor_reg, pi->name_reg, pi->first_reg);
      }
    }
    for (uint32_t i = 0; i < element_count && !failed(c); i++) {
      const ClassElement * e = &elements[i];
      if (!e->is_static) {
        continue;
      }
      uint32_t inner = f->next_slot;
      uint32_t result = alloc_slot(f);
      if (e->block) {
        call_with_this(f, result, e->init_reg, ctor_reg, -1);
      } else {
        // A field with no initializer is undefined; one with is called with the class as `this` and the key.
        uint32_t skip = new_label(f), done = new_label(f);
        jump_to(f, GLECMA_OP_JumpIfUndefined, e->init_reg, skip);
        call_with_this(f, result, e->init_reg, ctor_reg, e->is_private ? -1 : (int32_t)e->key_reg);
        jump_to(f, GLECMA_OP_Jump, 0, done);
        bind_label(f, skip);
        emit1(f, GLECMA_OP_LoadUndefined, result);
        bind_label(f, done);
        if (e->is_private) {
          emit3(f, GLECMA_OP_AddPrivateField, ctor_reg, e->key_reg, result);
        } else {
          emit4(f, GLECMA_OP_DefineKeyed, ctor_reg, e->key_reg, result, new_site(f, GLECMA_OP_DefineKeyed));
        }
      }
      f->next_slot = inner;
    }
    f->next_slot = mark;
  }
  if (ctor_reg != to) {
    emit2(f, GLECMA_OP_Mov, to, ctor_reg);
  }
  gcu_allocator_free(c->allocator, privates);
  gcu_allocator_free(c->allocator, elements);
  frame_end(f, &fr, !failed(c));
  f->next_slot = slots;
  return (int32_t)to;
}

/* The script's own unit. */
/* ---- A Module's record (clause 16.2.1.7) --------------------------------------------------------- */

/* Whether the module's own code, outside every function in it, awaits. */
static bool awaits_at_top(Compiler * c, const GLECMA_Node * n) {
  const uint32_t k = kind_of(n);
  if (k == GLECMA_NODE_AWAIT_EXPRESSION ||
      (k == GLECMA_NODE_FOR_OF_STATEMENT && (glecma_node_flags(n) & GLECMA_NODEF_AWAIT) != 0)) {
    return true;
  }
  if (k == GLECMA_NODE_FUNCTION_DECLARATION || k == GLECMA_NODE_FUNCTION_EXPRESSION || k == GLECMA_NODE_ARROW_FUNCTION ||
      k == GLECMA_NODE_STATIC_BLOCK || !check_stack(c)) {
    return false;
  }
  const size_t count = glecma_node_child_count(n);
  for (size_t i = 0; i < count; i++) {
    const GLECMA_Node * child = glecma_node_child(n, i);
    if (child != NULL && awaits_at_top(c, child)) {
      return true;
    }
  }
  return false;
}

/* What the record is built with: for each name (by its index) the first request of that specifier and the import entry
 * that binds it, each plus one; and the chain of requests of one specifier. */
typedef struct ModuleBuild {
  uint32_t *request_of, *import_of, *next_request;
  uint32_t name_capacity, request_capacity;
} ModuleBuild;

static bool module_reserve(Fn * f, ModuleBuild * m, uint32_t names, uint32_t requests) {
  Compiler * c = f->c;
  if (names >= m->name_capacity) {
    const uint32_t next = names * 2u + 16u;
    uint32_t * a = gcu_allocator_calloc(c->allocator, next, sizeof(uint32_t));
    uint32_t * b = gcu_allocator_calloc(c->allocator, next, sizeof(uint32_t));
    if (a == NULL || b == NULL) {
      gcu_allocator_free(c->allocator, a);
      gcu_allocator_free(c->allocator, b);
      fail_oom(c);
      return false;
    }
    if (m->name_capacity != 0) {
      memcpy(a, m->request_of, m->name_capacity * sizeof(uint32_t));
      memcpy(b, m->import_of, m->name_capacity * sizeof(uint32_t));
    }
    gcu_allocator_free(c->allocator, m->request_of);
    gcu_allocator_free(c->allocator, m->import_of);
    m->request_of = a;
    m->import_of = b;
    m->name_capacity = next;
  }
  if (requests >= m->request_capacity) {
    const uint32_t next = requests * 2u + 16u;
    uint32_t * a = gcu_allocator_calloc(c->allocator, next, sizeof(uint32_t));
    if (a == NULL) {
      fail_oom(c);
      return false;
    }
    if (m->request_capacity != 0) {
      memcpy(a, m->next_request, m->request_capacity * sizeof(uint32_t));
    }
    gcu_allocator_free(c->allocator, m->next_request);
    m->next_request = a;
    m->request_capacity = next;
  }
  return true;
}

/* The index in the unit's names of an identifier's or a string's text. */
static uint32_t module_name(Fn * f, const GLECMA_Node * n) {
  const uint16_t * units;
  size_t length;
  (void)text_of(n, 0, &units, &length);
  return name_index_text(f, units, length);
}

static int attribute_order(const void * a, const void * b) {
  const uint32_t x = ((const GLECMA_ModuleAttribute *)a)->key, y = ((const GLECMA_ModuleAttribute *)b)->key;
  return x < y ? -1 : x > y ? 1 : 0;
}

/* The request of `source` with `attributes` (NULL when there are none): an equal one already asked for, or a new one.
 * Two are equal with one specifier and one set of attributes. */
static uint32_t module_request(Fn * f, ModuleBuild * m, const GLECMA_Node * source, const GLECMA_Node * attributes) {
  Compiler * c = f->c;
  GLECMA_Unit * u = f->unit;
  const uint32_t specifier = module_name(f, source);
  const uint32_t first = u->module_attribute_count;
  const size_t count = attributes == NULL ? 0 : glecma_node_child_count(attributes);
  for (size_t i = 0; i < count && !failed(c); i++) {
    const GLECMA_Node * a = glecma_node_child(attributes, i);
    const uint32_t key = module_name(f, glecma_node_child(a, 0)), value = module_name(f, glecma_node_child(a, 1));
    GLECMA_ModuleAttribute * out = glecma_unit_add_module_attribute(u);
    if (out == NULL) {
      fail_oom(c);
      break;
    }
    out->key = key;
    out->value = value;
  }
  if (failed(c) || !module_reserve(f, m, u->name_count, u->module_request_count)) {
    return 0;
  }
  if (count > 1) {
    qsort(u->module_attributes + first, count, sizeof(*u->module_attributes), attribute_order);
  }
  for (uint32_t i = m->request_of[specifier]; i != 0; i = m->next_request[i - 1u]) {
    const GLECMA_ModuleRequest * r = &u->module_requests[i - 1u];
    if (r->attribute_count == count && (count == 0 ||
            memcmp(u->module_attributes + r->attribute_first, u->module_attributes + first,
                count * sizeof(*u->module_attributes)) == 0)) {
      u->module_attribute_count = first;
      return i - 1u;
    }
  }
  const uint32_t index = u->module_request_count;
  GLECMA_ModuleRequest * r = glecma_unit_add_module_request(u);
  if (r == NULL) {
    fail_oom(c);
    return 0;
  }
  r->specifier = specifier;
  r->attribute_first = first;
  r->attribute_count = (uint32_t)count;
  m->next_request[index] = m->request_of[specifier];
  m->request_of[specifier] = index + 1u;
  return index;
}

static void module_entry(Fn * f, GLECMA_ModuleEntryKind kind, uint32_t request, uint32_t name, uint32_t local) {
  GLECMA_ModuleEntry * e = glecma_unit_add_module_entry(f->unit);
  if (e == NULL) {
    fail_oom(f->c);
    return;
  }
  e->kind = (uint8_t)kind;
  e->request = request;
  e->name = name;
  e->local = local;
}

/* A local export: of a binding the module declares, or one it imports, which is passed on as the other module's. */
static void module_export(Fn * f, ModuleBuild * m, uint32_t name, uint32_t local) {
  const uint32_t at = local < m->name_capacity ? m->import_of[local] : 0u;
  if (at != 0) {
    const GLECMA_ModuleEntry imported = f->unit->module_entries[at - 1u];
    if (imported.kind == GLECMA_MODULE_IMPORT) {
      module_entry(f, GLECMA_MODULE_EXPORT_INDIRECT, imported.request, name, imported.name);
      return;
    }
  }
  module_entry(f, GLECMA_MODULE_EXPORT_LOCAL, GLECMA_NO_INDEX, name, local);
}

/* The names a binding target declares, each exported as itself. */
static void module_export_names(Fn * f, ModuleBuild * m, const GLECMA_Node * target) {
  if (target == NULL || failed(f->c) || !check_stack(f->c)) {
    return;
  }
  switch (kind_of(target)) {
  case GLECMA_NODE_IDENTIFIER: {
    const uint32_t name = module_name(f, target);
    module_export(f, m, name, name);
    return;
  }
  case GLECMA_NODE_ASSIGNMENT_PATTERN:
  case GLECMA_NODE_REST_ELEMENT:
    module_export_names(f, m, glecma_node_child(target, 0));
    return;
  case GLECMA_NODE_PATTERN_PROPERTY:
    module_export_names(f, m, glecma_node_child(target, 1));
    return;
  default:
    for (size_t i = 0; i < glecma_node_child_count(target); i++) {
      module_export_names(f, m, glecma_node_child(target, i));
    }
  }
}

/* ParseModule's entries: the imports first, since an export may name one that is declared after it. */
static void module_record(Fn * f, const GLECMA_Node * root) {
  Compiler * c = f->c;
  ModuleBuild m = {NULL, NULL, NULL, 0, 0};
  const size_t items = glecma_node_child_count(root);
  for (size_t i = 0; i < items && !failed(c); i++) {
    const GLECMA_Node * n = glecma_node_child(root, i);
    if (kind_of(n) != GLECMA_NODE_IMPORT_DECLARATION) {
      continue;
    }
    const uint32_t request = module_request(f, &m, glecma_node_child(n, 0), glecma_node_child(n, 1));
    for (size_t j = 2; j < glecma_node_child_count(n) && !failed(c); j++) {
      const GLECMA_Node * s = glecma_node_child(n, j);
      tick(c, 1u);
      const uint32_t at = f->unit->module_entry_count;
      uint32_t local;
      if (kind_of(s) == GLECMA_NODE_IMPORT_NAMESPACE_SPECIFIER) {
        local = module_name(f, glecma_node_child(s, 0));
        module_entry(f, GLECMA_MODULE_IMPORT_NAMESPACE, request, GLECMA_NO_INDEX, local);
      } else if (kind_of(s) == GLECMA_NODE_IMPORT_DEFAULT_SPECIFIER) {
        local = module_name(f, glecma_node_child(s, 0));
        module_entry(f, GLECMA_MODULE_IMPORT, request, name_index_text(f, default_units, 7u), local);
      } else {
        const uint32_t imported = module_name(f, glecma_node_child(s, 0));
        local = module_name(f, glecma_node_child(s, 1));
        module_entry(f, GLECMA_MODULE_IMPORT, request, imported, local);
      }
      if (module_reserve(f, &m, f->unit->name_count, f->unit->module_request_count)) {
        m.import_of[local] = at + 1u;
      }
    }
  }
  for (size_t i = 0; i < items && !failed(c); i++) {
    const GLECMA_Node * n = glecma_node_child(root, i);
    tick(c, 1u);
    switch (kind_of(n)) {
    case GLECMA_NODE_EXPORT_DECLARATION: {
      const GLECMA_Node * d = glecma_node_child(n, 0);
      if (kind_of(d) == GLECMA_NODE_VARIABLE_DECLARATION) {
        for (size_t j = 0; j < glecma_node_child_count(d); j++) {
          module_export_names(f, &m, glecma_node_child(glecma_node_child(d, j), 0));
        }
      } else {
        module_export_names(f, &m, glecma_node_child(d, 0));
      }
      break;
    }
    case GLECMA_NODE_EXPORT_DEFAULT: {
      const GLECMA_Node * d = glecma_node_child(n, 0);
      const uint32_t dk = kind_of(d);
      const uint32_t name = name_index_text(f, default_units, 7u);
      if ((dk == GLECMA_NODE_FUNCTION_DECLARATION || dk == GLECMA_NODE_CLASS_DECLARATION) &&
          glecma_node_child(d, 0) != NULL) {
        module_export(f, &m, name, module_name(f, glecma_node_child(d, 0)));
      } else {
        static const uint16_t star_default[] = {'*', 'd', 'e', 'f', 'a', 'u', 'l', 't', '*'};
        module_entry(f, GLECMA_MODULE_EXPORT_LOCAL, GLECMA_NO_INDEX, name, name_index_text(f, star_default, 9u));
      }
      break;
    }
    case GLECMA_NODE_EXPORT_NAMED: {
      const GLECMA_Node * source = glecma_node_child(n, 0);
      const uint32_t request =
          source == NULL ? GLECMA_NO_INDEX : module_request(f, &m, source, glecma_node_child(n, 1));
      for (size_t j = 2; j < glecma_node_child_count(n) && !failed(c); j++) {
        const GLECMA_Node * s = glecma_node_child(n, j);
        tick(c, 1u);
        const uint32_t local = module_name(f, glecma_node_child(s, 0));
        const uint32_t name = module_name(f, glecma_node_child(s, 1));
        if (source == NULL) {
          module_export(f, &m, name, local);
        } else {
          module_entry(f, GLECMA_MODULE_EXPORT_INDIRECT, request, name, local);
        }
      }
      break;
    }
    case GLECMA_NODE_EXPORT_ALL: {
      const uint32_t request = module_request(f, &m, glecma_node_child(n, 0), glecma_node_child(n, 1));
      const GLECMA_Node * exported = glecma_node_child(n, 2);
      if (exported == NULL) {
        module_entry(f, GLECMA_MODULE_EXPORT_STAR, request, GLECMA_NO_INDEX, GLECMA_NO_INDEX);
      } else {
        module_entry(f, GLECMA_MODULE_EXPORT_NAMESPACE, request, module_name(f, exported), GLECMA_NO_INDEX);
      }
      break;
    }
    default:
      break;
    }
  }
  gcu_allocator_free(c->allocator, m.request_of);
  gcu_allocator_free(c->allocator, m.import_of);
  gcu_allocator_free(c->allocator, m.next_request);
}

static void script_attempt(Compiler * c, const GLECMA_Node * root, bool wide, Attempt * att) {
  Fn f;
  memset(&f, 0, sizeof(f));
  att->unit = NULL;
  att->overflow = false;
  f.c = c;
  f.script = true;
  f.scope = 0;
  f.var_scope = 0;
  f.kind = c->module ? GLECMA_UNITKIND_MODULE : c->eval ? GLECMA_UNITKIND_EVAL : GLECMA_UNITKIND_SCRIPT;
  f.wide_jumps = wide;
  f.strict = glecma_tree_strict(c->tree);
  f.ctx = c->root_ctx | (f.strict ? GLECMA_CONTEXT_STRICT : 0u);
  f.level = 1u;
  f.chain_nullish = NO_LABEL;
  f.function_node = root;
  const GLECMA_ScopeInfo * sc = &c->an->scopes[0];
  c->marks[0] = c->module ? MARK_ENV : 0;
  if (c->eval) {
    memset(c->annex_slot, 0, (c->an->symbol_count + 1u) * sizeof(*c->annex_slot));
  }
  GLECMA_Unit * u;
  GLECMA_Failure failure = {0};
  failure.size = (uint32_t)sizeof(failure);
  if (glecma_unit_new(c->allocator, &u, &failure) != GLECMA_OK) {
    fail_oom(c);
    return;
  }
  f.unit = u;
  f.name_of_symbol_count = c->an->symbol_count;
  f.name_of_symbol = gcu_allocator_calloc(c->allocator, c->an->symbol_count + 1u, sizeof(uint32_t));
  if (f.name_of_symbol == NULL) {
    fail_oom(c);
    glecma_unit_release(u);
    return;
  }
  unit_header(&f, f.kind, 0, c->source_end, sc->flags);
  u->param_count = 0;
  u->formal_length = 0;
  if (c->module) {
    u->flags |= GLECMA_UNIT_MODULE_CODE | (awaits_at_top(c, root) ? GLECMA_UNIT_ASYNC : 0u);
  }
  f.completion = alloc_slot(&f);
  set_position(&f, root, GLECMA_LOCATION_STATEMENT);
  emit0(&f, GLECMA_OP_Entry);
  emit1(&f, GLECMA_OP_LoadUndefined, f.completion);
  /* A module that awaits is an async function's body: whatever leaves it by a throw rejects its promise. */
  const bool settles = (u->flags & GLECMA_UNIT_ASYNC) != 0;
  uint32_t rejection = 0, rejection_handler = 0;
  if (settles) {
    rejection = alloc_slot(&f);
    if (reserve_handler(&f, &rejection_handler, GLECMA_HANDLER_CATCH, rejection) == NULL) {
      glecma_unit_release(u);
      fn_release(c, &f);
      return;
    }
  }
  Frame fr;
  frame_begin(&f, &fr, 0, true);
  begin_region(&f);
  frame_initialize_slots(&f, &fr); /* Eval code's own lexical bindings; a script's are the global environment's. */
  if (!c->eval && !c->module && fr.unit_scope != GLECMA_NO_INDEX && u->scopes[fr.unit_scope].binding_count != 0) {
    emit1(&f, GLECMA_OP_DeclareGlobals, fr.unit_scope);
    u->scopes[fr.unit_scope].start = u->code_size;
  }
  if (c->eval && !f.strict && fr.unit_scope != GLECMA_NO_INDEX) {
    const GLECMA_UnitScope * us = &u->scopes[fr.unit_scope];
    bool declares = false;
    for (uint32_t i = 0; i < us->binding_count; i++) {
      declares = declares || us->bindings[i].kind == GLECMA_BKIND_VAR || us->bindings[i].kind == GLECMA_BKIND_FUNCTION ||
          us->bindings[i].kind == GLECMA_BKIND_ANNEX_B;
    }
    if (declares) {
      emit1(&f, GLECMA_OP_DeclareEval, fr.unit_scope);
    }
  }
  if (c->module) {
    module_record(&f, root);
  }
  hoist_functions(&f, root, 0, 0);
  stmt_list(&f, root, 0);
  if (fr.unit_scope != GLECMA_NO_INDEX) {
    u->scopes[fr.unit_scope].end = u->code_size;
  }
  if (fr.has_env) {
    f.env_depth--;
  }
  if (c->module) {
    emit1(&f, GLECMA_OP_LoadUndefined, f.completion); /* a module's evaluation has no completion value */
  }
  if (settles) {
    emit2(&f, GLECMA_OP_AsyncSettle, f.completion, 0);
    if (!failed(c)) {
      GLECMA_Handler * h = &f.unit->handlers[rejection_handler];
      h->end = f.unit->code_size;
      h->target = f.unit->code_size;
      emit2(&f, GLECMA_OP_AsyncSettle, rejection, 1);
    }
  } else {
    emit1(&f, GLECMA_OP_Return, f.completion);
  }
  f.top = NULL;
  bool ok = finish_unit(&f);
  bool overflow = f.overflow;
  fn_release(c, &f);
  if (!ok) {
    glecma_unit_release(u);
    att->overflow = overflow && !failed(c);
    return;
  }
  att->unit = u;
}

static void compile_ordinals(Compiler * c) {
  const GLECMA_Analysis * an = c->an;
  c->ordinal_of = gcu_allocator_calloc(c->allocator, an->scope_count + 1u, sizeof(uint32_t));
  if (c->ordinal_of == NULL) {
    fail_oom(c);
    return;
  }
  uint32_t next = c->function_mode ? c->base_ordinal : 0u;
  for (uint32_t i = c->function_mode ? 1u : 0u; i < an->scope_count; i++) {
    if (glecma_scope_is_function_like(an->scopes[i].kind)) {
      c->ordinal_of[i] = next++;
    }
  }
  c->ordinals = next;
}

static GLECMA_Result compile_tree(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out,
    bool builtin, bool eager) {
  if (tree == NULL || out == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "a NULL tree or output", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  /* A feature this build lacks is refused before any work. */
  const char * unbuilt_feature = glecma_feature_set_first_unbuilt(features);
  if (unbuilt_feature != NULL) {
    glecma_failure_set(failure, GLECMA_ERR_UNSUPPORTED, "the feature set names a feature this build lacks", NULL, NULL,
        0, unbuilt_feature);
    return GLECMA_ERR_UNSUPPORTED;
  }
  Compiler c;
  memset(&c, 0, sizeof(c));
  if (!glecma_limits_resolve(limits, &c.limits)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "limits smaller than their header", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  uint32_t goal = glecma_tree_goal(tree);
  if (goal != GLECMA_PARSE_SCRIPT && goal != GLECMA_PARSE_MODULE && goal != GLECMA_PARSE_INDIRECT_EVAL &&
      goal != GLECMA_PARSE_DIRECT_EVAL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "the tree is no Script and no Module", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  c.module = goal == GLECMA_PARSE_MODULE;
  c.eval = goal == GLECMA_PARSE_INDIRECT_EVAL || goal == GLECMA_PARSE_DIRECT_EVAL;
  if (c.module) {
    /* AWAIT: a computed key at a module's top level may await, and a method read again is read with its key. */
    c.root_ctx = GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_MODULE | GLECMA_CONTEXT_AWAIT;
    const GLECMA_Node * items = glecma_tree_root(tree);
    for (size_t i = 0; i < glecma_node_child_count(items); i++) {
      const GLECMA_Node * n = glecma_node_child(items, i);
      if (kind_of(n) == GLECMA_NODE_EXPORT_DEFAULT) {
        const GLECMA_Node * d = glecma_node_child(n, 0);
        c.module_default = !((kind_of(d) == GLECMA_NODE_FUNCTION_DECLARATION ||
                                 kind_of(d) == GLECMA_NODE_CLASS_DECLARATION) && glecma_node_child(d, 0) != NULL);
      }
    }
  }
  if (c.eval) {
    /* Eval code's names are looked up from the environments it runs in (clause 19.2.1.1). */
    c.root_dynamic = true;
    c.root_strict = glecma_tree_strict(tree);
  }
  c.builtin = builtin;
  c.eager = eager || builtin;
  c.tree = tree;
  c.allocator = allocator;
  c.features = features;
  c.result = GLECMA_OK;
  c.stack_base = COMPILE_STACK_POSITION();
  c.root_level = 1u;
  c.source_end = glecma_source_units(glecma_tree_source(tree));
  GLECMA_IdentityOptions io;
  memset(&io, 0, sizeof(io));
  io.goal = goal;
  io.kind = glecma_tree_source(tree)->dynamic_function;
  io.features = features;
  if (goal == GLECMA_PARSE_DIRECT_EVAL) {
    const GLECMA_EvalContext * context = glecma_tree_eval_context(tree);
    c.root_ctx = context->flags;
    c.outer_private = context->private_names;
    c.outer_private_count = context->private_name_count;
    io.context = context->flags;
    io.private_names = context->private_names;
    io.private_name_count = context->private_name_count;
  }
  GLECMA_Result r = glecma_source_identity(glecma_tree_source(tree), &io, c.identity);
  if (r != GLECMA_OK) {
    glecma_failure_set(failure, r, "the source identity does not compute", NULL, NULL, 0, NULL);
    return r;
  }
  if (!builtin) {
    /* The record the script's units share: it keeps the source, so a function can be read again from it. */
    r = glecma_script_new(glecma_tree_source(tree), &c.limits, features, c.identity, allocator, &c.script, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    if (c.eval) {
      glecma_script_set_from_eval(c.script); // the frames of its functions say so (documentation/design.md, "Stack traces")
    }
  }
  r = glecma_analyze(tree, allocator, &c.an);
  if (r != GLECMA_OK) {
    glecma_script_release(c.script);
    glecma_failure_set(failure, r, "the scope analysis failed", NULL, NULL, 0, NULL);
    return r;
  }
  c.bind = gcu_allocator_calloc(allocator, c.an->decl_count + 1u, sizeof(BindInfo));
  c.marks = gcu_allocator_calloc(allocator, c.an->scope_count + 1u, 1u);
  c.annex_slot = gcu_allocator_calloc(allocator, c.an->symbol_count + 1u, sizeof(*c.annex_slot));
  if (c.bind == NULL || c.marks == NULL || c.annex_slot == NULL) {
    fail_oom(&c);
  }
  if (!failed(&c)) {
    compile_ordinals(&c);
  }
  if (!failed(&c)) {
    index_scopes(&c);
  }
  Attempt att = {NULL, false};
  if (!failed(&c)) {
    script_attempt(&c, glecma_tree_root(tree), false, &att);
    if (att.unit == NULL && att.overflow) {
      script_attempt(&c, glecma_tree_root(tree), true, &att);
    }
  }
  gcu_allocator_free(allocator, c.bind);
  gcu_allocator_free(allocator, c.marks);
  gcu_allocator_free(allocator, c.annex_slot);
  gcu_allocator_free(allocator, c.ordinal_of);
  gcu_allocator_free(allocator, c.scope_by_start);
  glecma_analysis_destroy(c.an);
  glecma_script_release(c.script); /* every unit made holds its own reference */
  if (att.unit == NULL) {
    GLECMA_Result result = failed(&c) ? c.result : GLECMA_ERR_INTERNAL;
    glecma_failure_set(failure, result, c.message != NULL ? c.message : "the compiler failed", NULL, c.limit_name, 0,
        NULL);
    if (c.reason != NULL) {
      glecma_failure_set_reason(failure, c.reason);
    }
    return result;
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  *out = att.unit;
  return GLECMA_OK;
}

GLECMA_Result glecma_compile(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return compile_tree(tree, allocator, features, limits, failure, out, false, false);
}

GLECMA_Result glecma_compile_mode(const GLECMA_Tree * tree, uint32_t mode, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  if (mode != GLECMA_COMPILE_LAZY && mode != GLECMA_COMPILE_EAGER) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "not a compile mode", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  return compile_tree(tree, allocator, features, limits, failure, out, false, mode == GLECMA_COMPILE_EAGER);
}

GLECMA_Result glecma_compile_builtin(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return compile_tree(tree, allocator, NULL, limits, failure, out, true, true);
}

/* ---- One function, from its constant --------------------------------------------------------- */

GLECMA_Result glecma_compile_function(const GLECMA_Unit * parent, const GLECMA_Uncompiled * k,
    const GLECMA_Allocator * allocator, GLECMA_CompilePoll * poll, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return glecma_compile_function_within(parent, k, allocator, 0, poll, failure, out);
}

GLECMA_Result glecma_compile_function_within(const GLECMA_Unit * parent, const GLECMA_Uncompiled * k,
    const GLECMA_Allocator * allocator, uint64_t native_stack_bytes, GLECMA_CompilePoll * poll,
    GLECMA_Failure * failure, GLECMA_Unit ** out) {
  if (parent == NULL || k == NULL || out == NULL || parent->script == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "no unit, constant or output, or a unit with no script record", NULL,
        NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  GLECMA_Script * script = parent->script;
  Compiler c;
  memset(&c, 0, sizeof(c));
  c.limits = *glecma_script_limits(script);
  if (native_stack_bytes != 0) {
    c.limits.native_stack_bytes = native_stack_bytes;
  }
  c.allocator = allocator;
  c.features = &parent->features;
  c.result = GLECMA_OK;
  c.stack_base = COMPILE_STACK_POSITION();
  c.poll = poll;
  c.function_mode = true;
  c.script = script;
  c.root_ctx = k->flags & ~(uint32_t)(GLECMA_FNCTX_DECLARATION | GLECMA_UNCOMPILED_DYNAMIC);
  c.root_dynamic = (k->flags & GLECMA_UNCOMPILED_DYNAMIC) != 0;
  c.root_strict = (k->flags & GLECMA_CONTEXT_STRICT) != 0;
  c.root_level = k->level;
  c.base_ordinal = k->ordinal;
  c.outer_frame.scope = 0;
  c.outer_frame.unit_scope = GLECMA_NO_INDEX;
  memcpy(c.identity, parent->identity, sizeof(c.identity));
  if (k->level > c.limits.function_depth) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "functions nested deeper than the limit", NULL, "function_depth", 0,
        NULL);
    return GLECMA_ERR_LIMIT;
  }
  c.source_end = glecma_source_units(glecma_script_source(script));
  /* The read again: the cost of the source it reads is work, and a poll may end the compile before it starts. */
  tick(&c, (k->end - k->start) / 8u);
  if (failed(&c)) {
    glecma_failure_set(failure, c.result, c.message, NULL, NULL, 0, NULL);
    glecma_failure_set_reason(failure, c.reason);
    return c.result;
  }
  GLECMA_FunctionContext fc = GLECMA_FUNCTION_CONTEXT_INIT;
  fc.kind = k->kind;
  fc.start = k->start;
  fc.end = k->end;
  fc.flags = k->flags & ~(uint32_t)GLECMA_UNCOMPILED_DYNAMIC;
  fc.features = &parent->features;
  GLECMA_PrivateName * privates = NULL;
  if (k->private_name_count != 0) {
    privates = gcu_allocator_calloc(allocator, k->private_name_count, sizeof(*privates));
    if (privates == NULL) {
      glecma_failure_set(failure, GLECMA_ERR_OOM, "no memory for the private names", NULL, NULL, 0, NULL);
      return GLECMA_ERR_OOM;
    }
    for (uint32_t i = 0; i < k->private_name_count; i++) {
      privates[i].units = parent->names[k->private_names[i]].units;
      privates[i].length = (uint32_t)parent->names[k->private_names[i]].length;
    }
    fc.private_name_count = k->private_name_count;
    fc.private_names = privates;
  }
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.limits = &c.limits;
  options.features = &parent->features;
  GLECMA_Tree * tree = NULL;
  GLECMA_Failure pf = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_parse_function(glecma_script_source(script), &fc, &options, allocator, &pf, &tree);
  c.outer_private = privates;
  c.outer_private_count = k->private_name_count;
  if (r != GLECMA_OK) {
    gcu_allocator_free(allocator, privates);
    glecma_failure_set(failure, r == GLECMA_ERR_SYNTAX ? GLECMA_ERR_INTERNAL : r, pf.message, NULL, pf.limit, 0, NULL);
    return r == GLECMA_ERR_SYNTAX ? GLECMA_ERR_INTERNAL : r;
  }
  c.tree = tree;
  /* The code around the function, as its constant recorded it. */
  GLECMA_OuterDecl * outer = NULL;
  if (k->free_count != 0) {
    outer = gcu_allocator_calloc(allocator, k->free_count, sizeof(*outer));
    if (outer == NULL) {
      gcu_allocator_free(allocator, privates);
      glecma_tree_destroy(tree);
      glecma_failure_set(failure, GLECMA_ERR_OOM, "no memory for the free names", NULL, NULL, 0, NULL);
      return GLECMA_ERR_OOM;
    }
  }
  for (uint32_t i = 0; i < k->free_count; i++) {
    const GLECMA_UString * name = &parent->names[k->free[i].name];
    outer[i].units = name->units;
    outer[i].length = name->length;
    outer[i].kind = binding_decl_kind(k->free[i].kind);
    outer[i].flags = 0;
  }
  r = glecma_analyze_function(tree, allocator, outer, k->free_count, &c.an);
  if (r != GLECMA_OK) {
    gcu_allocator_free(allocator, privates);
    gcu_allocator_free(allocator, outer);
    glecma_tree_destroy(tree);
    glecma_failure_set(failure, r, "the scope analysis failed", NULL, NULL, 0, NULL);
    return r;
  }
  c.bind = gcu_allocator_calloc(allocator, c.an->decl_count + 1u, sizeof(BindInfo));
  c.marks = gcu_allocator_calloc(allocator, c.an->scope_count + 1u, 1u);
  if (c.bind == NULL || c.marks == NULL) {
    fail_oom(&c);
  } else {
    for (uint32_t i = 0; i < k->free_count; i++) {
      uint32_t symbol = glecma_analysis_symbol(c.an, outer[i].units, outer[i].length);
      uint32_t d = symbol == GLECMA_NO_SYMBOL ? GLECMA_NO_DECL : glecma_analysis_find(c.an, 0, symbol);
      if (d == GLECMA_NO_DECL) {
        continue;
      }
      BindInfo * b = &c.bind[d];
      b->home = k->free[i].home == GLECMA_FREE_GLOBAL ? HOME_GLOBAL : HOME_ENV;
      b->index = k->free[i].index;
      b->outer_hops = k->free[i].hops;
      b->frame = &c.outer_frame;
      b->initialized = k->free[i].check != 0 ? 0u : 1u;
      b->no_elide = 0;
    }
    /* A declaration read again declares its own name around itself. Where the first compile resolved that name at run
     * time (it is a sloppy eval's function), no free name records it: it is looked up by name. */
    for (uint32_t i = 0; i < c.an->scopes[0].decl_count; i++) {
      BindInfo * b = &c.bind[c.an->decl_order[c.an->scopes[0].decl_first + i]];
      if (b->frame == NULL) {
        b->home = HOME_EVAL_VAR;
        b->initialized = 1;
        b->frame = &c.outer_frame;
      }
    }
    compile_ordinals(&c);
  }
  if (!failed(&c)) {
    index_scopes(&c);
  }
  Attempt att = {NULL, false};
  if (!failed(&c)) {
    const GLECMA_Node * root = glecma_tree_root(tree);
    uint32_t scope_kind = arrow_kind(k->kind) ? GLECMA_BSCOPE_ARROW : GLECMA_BSCOPE_FUNCTION;
    uint32_t scope = find_scope(&c, scope_kind, glecma_node_start(root));
    if (scope == GLECMA_NO_SCOPE || scope == 0) {
      fail(&c, GLECMA_ERR_INTERNAL, "the function read again has no scope");
    } else {
      function_attempt(&c, NULL, root, k->kind, scope, false, &att);
      if (att.unit == NULL && att.overflow) {
        function_attempt(&c, NULL, root, k->kind, scope, true, &att);
      }
    }
  }
  gcu_allocator_free(allocator, privates);
  gcu_allocator_free(allocator, outer);
  gcu_allocator_free(allocator, c.bind);
  gcu_allocator_free(allocator, c.marks);
  gcu_allocator_free(allocator, c.ordinal_of);
  gcu_allocator_free(allocator, c.scope_by_start);
  glecma_analysis_destroy(c.an);
  glecma_tree_destroy(tree);
  if (att.unit == NULL) {
    GLECMA_Result result = failed(&c) ? c.result : GLECMA_ERR_INTERNAL;
    glecma_failure_set(failure, result, c.message != NULL ? c.message : "the compiler failed", NULL, c.limit_name, 0,
        NULL);
    if (c.reason != NULL) {
      glecma_failure_set_reason(failure, c.reason);
    }
    return result;
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  *out = att.unit;
  return GLECMA_OK;
}
