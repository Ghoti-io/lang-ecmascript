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
 * @file namespace.h
 * @stability free
 *
 * Maps every public name of this library into its version namespace.
 *
 * One list, included from macros.h, so a type rename is in effect before any
 * struct tag that uses the name. A rename spread across headers fails when an
 * internal header defines a struct tag without including the public header
 * that declares its typedef, and the error is nowhere near its cause.
 *
 * Every function and type a public header declares is listed here, and
 * `make check-symbols` fails on an exported symbol that escaped the list.
 */

#ifndef GHOTI_IO_GLECMA_NAMESPACE_H
#define GHOTI_IO_GLECMA_NAMESPACE_H

#include <ghoti.io/lang-ecmascript/libver.h>

/// @cond HIDDEN_SYMBOLS

// core.h and allocator.h
#define GLECMA_Allocator GHOTIIO_LANG_ECMASCRIPT(GLECMA_Allocator)
#define GLECMA_Failure GHOTIIO_LANG_ECMASCRIPT(GLECMA_Failure)
#define GLECMA_Location GHOTIIO_LANG_ECMASCRIPT(GLECMA_Location)
#define GLECMA_Result GHOTIIO_LANG_ECMASCRIPT(GLECMA_Result)
#define GLECMA_Rule GHOTIIO_LANG_ECMASCRIPT(GLECMA_Rule)
#define glecma_allocator_default GHOTIIO_LANG_ECMASCRIPT(glecma_allocator_default)
#define glecma_ecma262_edition GHOTIIO_LANG_ECMASCRIPT(glecma_ecma262_edition)
#define glecma_result_string GHOTIIO_LANG_ECMASCRIPT(glecma_result_string)
#define glecma_rule_clause GHOTIIO_LANG_ECMASCRIPT(glecma_rule_clause)
#define glecma_rule_name GHOTIIO_LANG_ECMASCRIPT(glecma_rule_name)
#define glecma_unicode_version GHOTIIO_LANG_ECMASCRIPT(glecma_unicode_version)
#define glecma_version_number GHOTIIO_LANG_ECMASCRIPT(glecma_version_number)
#define glecma_version_string GHOTIIO_LANG_ECMASCRIPT(glecma_version_string)

// engine.h
#define glecma_engine_descriptor GHOTIIO_LANG_ECMASCRIPT(glecma_engine_descriptor)
#define glecma_engine_find GHOTIIO_LANG_ECMASCRIPT(glecma_engine_find)
#define glecma_engine_set_run_time_limits GHOTIIO_LANG_ECMASCRIPT(glecma_engine_set_run_time_limits)
#define glecma_engine_register GHOTIIO_LANG_ECMASCRIPT(glecma_engine_register)

// goals.h
#define GLECMA_DynamicFunction GHOTIIO_LANG_ECMASCRIPT(GLECMA_DynamicFunction)
#define GLECMA_FunctionContext GHOTIIO_LANG_ECMASCRIPT(GLECMA_FunctionContext)
#define glecma_parse_dynamic_function                                          \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_dynamic_function)
#define glecma_parse_function GHOTIIO_LANG_ECMASCRIPT(glecma_parse_function)
#define glecma_parse_function_internal                                         \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_function_internal)

// limits.h
#define GLECMA_Limits GHOTIIO_LANG_ECMASCRIPT(GLECMA_Limits)
#define glecma_limits_default GHOTIIO_LANG_ECMASCRIPT(glecma_limits_default)

// options.h
#define GLECMA_EvalContext GHOTIIO_LANG_ECMASCRIPT(GLECMA_EvalContext)
#define GLECMA_FeatureSet GHOTIIO_LANG_ECMASCRIPT(GLECMA_FeatureSet)
#define GLECMA_ParseOptions GHOTIIO_LANG_ECMASCRIPT(GLECMA_ParseOptions)
#define GLECMA_PrivateName GHOTIIO_LANG_ECMASCRIPT(GLECMA_PrivateName)
#define glecma_eval_context_default                                            \
  GHOTIIO_LANG_ECMASCRIPT(glecma_eval_context_default)
#define glecma_feature_set_add GHOTIIO_LANG_ECMASCRIPT(glecma_feature_set_add)
#define glecma_feature_set_has GHOTIIO_LANG_ECMASCRIPT(glecma_feature_set_has)
#define glecma_parse_options_default                                           \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_options_default)

// source.h
#define GLECMA_Encoding GHOTIIO_LANG_ECMASCRIPT(GLECMA_Encoding)
#define GLECMA_Source GHOTIIO_LANG_ECMASCRIPT(GLECMA_Source)
#define glecma_source_code_points                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_code_points)
#define glecma_source_create_utf16                                             \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_create_utf16)
#define glecma_source_create_utf8                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_create_utf8)
#define glecma_source_release GHOTIIO_LANG_ECMASCRIPT(glecma_source_release)
#define glecma_source_retain GHOTIIO_LANG_ECMASCRIPT(glecma_source_retain)
#define glecma_source_dump GHOTIIO_LANG_ECMASCRIPT(glecma_source_dump)
#define glecma_source_encoding GHOTIIO_LANG_ECMASCRIPT(glecma_source_encoding)
#define glecma_source_lines GHOTIIO_LANG_ECMASCRIPT(glecma_source_lines)
#define glecma_source_location GHOTIIO_LANG_ECMASCRIPT(glecma_source_location)
#define glecma_source_units GHOTIIO_LANG_ECMASCRIPT(glecma_source_units)

// Internal (src/); hidden by -fvisibility=hidden, renamed to keep one rule.
#define glecma_limits_resolve GHOTIIO_LANG_ECMASCRIPT(glecma_limits_resolve)
#define glecma_result_from_grcore                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_result_from_grcore)
#define GLECMA_SourceCheckpoint                                                \
  GHOTIIO_LANG_ECMASCRIPT(GLECMA_SourceCheckpoint)
#define GLECMA_SourceCursor GHOTIIO_LANG_ECMASCRIPT(GLECMA_SourceCursor)
#define glecma_source_cursor_location                                          \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_cursor_location)
#define glecma_source_cursor_next                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_cursor_next)
#define glecma_source_cursor_seek                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_cursor_seek)
#define glecma_source_cursor_start                                             \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_cursor_start)
#define glecma_source_utf8_decode                                              \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_utf8_decode)

// Internal: the tokenizer, and the failure and options helpers.
#define GLECMA_Keyword GHOTIIO_LANG_ECMASCRIPT(GLECMA_Keyword)
#define GLECMA_LexError GHOTIIO_LANG_ECMASCRIPT(GLECMA_LexError)
#define GLECMA_LexText GHOTIIO_LANG_ECMASCRIPT(GLECMA_LexText)
#define GLECMA_LexVisitor GHOTIIO_LANG_ECMASCRIPT(GLECMA_LexVisitor)
#define GLECMA_Lexer GHOTIIO_LANG_ECMASCRIPT(GLECMA_Lexer)
#define GLECMA_TemplatePart GHOTIIO_LANG_ECMASCRIPT(GLECMA_TemplatePart)
#define GLECMA_Token GHOTIIO_LANG_ECMASCRIPT(GLECMA_Token)
#define GLECMA_TokenKind GHOTIIO_LANG_ECMASCRIPT(GLECMA_TokenKind)
#define GLECMA_ValueKind GHOTIIO_LANG_ECMASCRIPT(GLECMA_ValueKind)
#define glecma_failure_set GHOTIIO_LANG_ECMASCRIPT(glecma_failure_set)
/* The value word, the agent and the heap (src/value, src/agent, src/heap). */
#define glecma_failure_set_reason GHOTIIO_LANG_ECMASCRIPT(glecma_failure_set_reason)
#define glecma_value_codec GHOTIIO_LANG_ECMASCRIPT(glecma_value_codec)
#define glecma_number GHOTIIO_LANG_ECMASCRIPT(glecma_number)
#define glecma_number_from_int32 GHOTIIO_LANG_ECMASCRIPT(glecma_number_from_int32)
#define glecma_value_int32_form GHOTIIO_LANG_ECMASCRIPT(glecma_value_int32_form)
#define glecma_value_set_int32_form GHOTIIO_LANG_ECMASCRIPT(glecma_value_set_int32_form)
#define glecma_number_equal GHOTIIO_LANG_ECMASCRIPT(glecma_number_equal)
#define glecma_number_same_value GHOTIIO_LANG_ECMASCRIPT(glecma_number_same_value)
#define glecma_number_same_value_zero GHOTIIO_LANG_ECMASCRIPT(glecma_number_same_value_zero)
#define GLECMA_Agent GHOTIIO_LANG_ECMASCRIPT(GLECMA_Agent)
#define GLECMA_Scope GHOTIIO_LANG_ECMASCRIPT(GLECMA_Scope)
#define GLECMA_OptionsBytes GHOTIIO_LANG_ECMASCRIPT(GLECMA_OptionsBytes)
#define GLECMA_RootSlot GHOTIIO_LANG_ECMASCRIPT(GLECMA_RootSlot)
#define GLECMA_AttachReason GHOTIIO_LANG_ECMASCRIPT(GLECMA_AttachReason)
#define GLECMA_Option GHOTIIO_LANG_ECMASCRIPT(GLECMA_Option)
#define GLECMA_MiscCode GHOTIIO_LANG_ECMASCRIPT(GLECMA_MiscCode)
#define glecma_agent_key GHOTIIO_LANG_ECMASCRIPT(glecma_agent_key)
#define glecma_root_slot_name GHOTIIO_LANG_ECMASCRIPT(glecma_root_slot_name)
#define glecma_agent_root GHOTIIO_LANG_ECMASCRIPT(glecma_agent_root)
#define glecma_agent_set_root GHOTIIO_LANG_ECMASCRIPT(glecma_agent_set_root)
#define glecma_attach_reason_name GHOTIIO_LANG_ECMASCRIPT(glecma_attach_reason_name)
#define glecma_agent_attach GHOTIIO_LANG_ECMASCRIPT(glecma_agent_attach)
#define glecma_agent_of GHOTIIO_LANG_ECMASCRIPT(glecma_agent_of)
#define glecma_agent_context GHOTIIO_LANG_ECMASCRIPT(glecma_agent_context)
#define glecma_agent_heap GHOTIIO_LANG_ECMASCRIPT(glecma_agent_heap)
#define glecma_agent_root_counts GHOTIIO_LANG_ECMASCRIPT(glecma_agent_root_counts)
#define glecma_option_name GHOTIIO_LANG_ECMASCRIPT(glecma_option_name)
#define glecma_option_default GHOTIIO_LANG_ECMASCRIPT(glecma_option_default)
#define glecma_option_max GHOTIIO_LANG_ECMASCRIPT(glecma_option_max)
#define glecma_options_set GHOTIIO_LANG_ECMASCRIPT(glecma_options_set)
#define glecma_options_get GHOTIIO_LANG_ECMASCRIPT(glecma_options_get)
#define glecma_agent_option GHOTIIO_LANG_ECMASCRIPT(glecma_agent_option)
#define glecma_options_read GHOTIIO_LANG_ECMASCRIPT(glecma_options_read)
#define glecma_options_read_run_limits GHOTIIO_LANG_ECMASCRIPT(glecma_options_read_run_limits)
#define glecma_agent_alloc_failed GHOTIIO_LANG_ECMASCRIPT(glecma_agent_alloc_failed)
#define glecma_agent_heap_result GHOTIIO_LANG_ECMASCRIPT(glecma_agent_heap_result)
#define glecma_agent_handles_release GHOTIIO_LANG_ECMASCRIPT(glecma_agent_handles_release)
#define glecma_scope_open GHOTIIO_LANG_ECMASCRIPT(glecma_scope_open)
#define glecma_scope_close GHOTIIO_LANG_ECMASCRIPT(glecma_scope_close)
#define glecma_scope_close_escape GHOTIIO_LANG_ECMASCRIPT(glecma_scope_close_escape)
#define glecma_scope_depth GHOTIIO_LANG_ECMASCRIPT(glecma_scope_depth)
#define glecma_handle_new GHOTIIO_LANG_ECMASCRIPT(glecma_handle_new)
#define glecma_handle_get GHOTIIO_LANG_ECMASCRIPT(glecma_handle_get)
#define glecma_handle_set GHOTIIO_LANG_ECMASCRIPT(glecma_handle_set)
#define glecma_alloc GHOTIIO_LANG_ECMASCRIPT(glecma_alloc)
#define glecma_slots_type GHOTIIO_LANG_ECMASCRIPT(glecma_slots_type)
#define glecma_slots_new GHOTIIO_LANG_ECMASCRIPT(glecma_slots_new)
#define glecma_slots_length GHOTIIO_LANG_ECMASCRIPT(glecma_slots_length)
#define glecma_slots_get GHOTIIO_LANG_ECMASCRIPT(glecma_slots_get)
#define glecma_slots_set GHOTIIO_LANG_ECMASCRIPT(glecma_slots_set)
#define glecma_slots_resize GHOTIIO_LANG_ECMASCRIPT(glecma_slots_resize)
#define glecma_slots_cell GHOTIIO_LANG_ECMASCRIPT(glecma_slots_cell)
#define glecma_string_type GHOTIIO_LANG_ECMASCRIPT(glecma_string_type)
#define glecma_string_latin1_form GHOTIIO_LANG_ECMASCRIPT(glecma_string_latin1_form)
#define glecma_string_set_latin1_form GHOTIIO_LANG_ECMASCRIPT(glecma_string_set_latin1_form)
#define glecma_string_from_latin1 GHOTIIO_LANG_ECMASCRIPT(glecma_string_from_latin1)
#define glecma_string_from_utf16 GHOTIIO_LANG_ECMASCRIPT(glecma_string_from_utf16)
#define glecma_string_from_utf8 GHOTIIO_LANG_ECMASCRIPT(glecma_string_from_utf8)
#define glecma_string_concat GHOTIIO_LANG_ECMASCRIPT(glecma_string_concat)
#define glecma_string_substring GHOTIIO_LANG_ECMASCRIPT(glecma_string_substring)
#define glecma_string_length GHOTIIO_LANG_ECMASCRIPT(glecma_string_length)
#define glecma_string_unit_at GHOTIIO_LANG_ECMASCRIPT(glecma_string_unit_at)
#define glecma_string_units GHOTIIO_LANG_ECMASCRIPT(glecma_string_units)
#define glecma_string_kind GHOTIIO_LANG_ECMASCRIPT(glecma_string_kind)
#define glecma_string_equal GHOTIIO_LANG_ECMASCRIPT(glecma_string_equal)
#define glecma_string_compare GHOTIIO_LANG_ECMASCRIPT(glecma_string_compare)
#define glecma_string_hash GHOTIIO_LANG_ECMASCRIPT(glecma_string_hash)
#define glecma_string_to_utf8 GHOTIIO_LANG_ECMASCRIPT(glecma_string_to_utf8)
#define glecma_string_cell GHOTIIO_LANG_ECMASCRIPT(glecma_string_cell)
#define glecma_string_value_length GHOTIIO_LANG_ECMASCRIPT(glecma_string_value_length)
#define glecma_string_value_unit_at GHOTIIO_LANG_ECMASCRIPT(glecma_string_value_unit_at)
#define glecma_string_value_equal GHOTIIO_LANG_ECMASCRIPT(glecma_string_value_equal)
#define glecma_string_value_compare GHOTIIO_LANG_ECMASCRIPT(glecma_string_value_compare)
#define glecma_string_value_hash GHOTIIO_LANG_ECMASCRIPT(glecma_string_value_hash)
#define glecma_string_hash_units GHOTIIO_LANG_ECMASCRIPT(glecma_string_hash_units)
#define glecma_feature_built GHOTIIO_LANG_ECMASCRIPT(glecma_feature_built)
#define glecma_feature_set_same GHOTIIO_LANG_ECMASCRIPT(glecma_feature_set_same)
#define glecma_feature_set_first_unbuilt \
  GHOTIIO_LANG_ECMASCRIPT(glecma_feature_set_first_unbuilt)
#define glecma_keyword_text GHOTIIO_LANG_ECMASCRIPT(glecma_keyword_text)
#define glecma_lex_ascii_class GHOTIIO_LANG_ECMASCRIPT(glecma_lex_ascii_class)
#define glecma_lex_ascii_is GHOTIIO_LANG_ECMASCRIPT(glecma_lex_ascii_is)
#define glecma_lex_count_cps GHOTIIO_LANG_ECMASCRIPT(glecma_lex_count_cps)
#define glecma_lex_cp GHOTIIO_LANG_ECMASCRIPT(glecma_lex_cp)
#define glecma_lex_hex_value GHOTIIO_LANG_ECMASCRIPT(glecma_lex_hex_value)
#define glecma_lex_is_id_part GHOTIIO_LANG_ECMASCRIPT(glecma_lex_is_id_part)
#define glecma_lex_is_id_start GHOTIIO_LANG_ECMASCRIPT(glecma_lex_is_id_start)
#define glecma_lex_is_line_terminator \
  GHOTIIO_LANG_ECMASCRIPT(glecma_lex_is_line_terminator)
#define glecma_lex_literal_limit \
  GHOTIIO_LANG_ECMASCRIPT(glecma_lex_literal_limit)
#define glecma_lex_locate GHOTIIO_LANG_ECMASCRIPT(glecma_lex_locate)
#define glecma_lex_scan_name_escape \
  GHOTIIO_LANG_ECMASCRIPT(glecma_lex_scan_name_escape)
#define glecma_lex_scan_number GHOTIIO_LANG_ECMASCRIPT(glecma_lex_scan_number)
#define glecma_lex_scan_regexp GHOTIIO_LANG_ECMASCRIPT(glecma_lex_scan_regexp)
#define glecma_lex_scan_string GHOTIIO_LANG_ECMASCRIPT(glecma_lex_scan_string)
#define glecma_lex_scan_template \
  GHOTIIO_LANG_ECMASCRIPT(glecma_lex_scan_template)
#define glecma_lex_syntax_error GHOTIIO_LANG_ECMASCRIPT(glecma_lex_syntax_error)
#define glecma_lex_text_init GHOTIIO_LANG_ECMASCRIPT(glecma_lex_text_init)
#define glecma_lex_unit GHOTIIO_LANG_ECMASCRIPT(glecma_lex_unit)
#define glecma_lex_walk GHOTIIO_LANG_ECMASCRIPT(glecma_lex_walk)
#define glecma_lexer_failure GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_failure)
#define glecma_lexer_next GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_next)
#define glecma_lexer_open GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_open)
#define glecma_lexer_open_builtin \
  GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_open_builtin)
#define glecma_lexer_reset GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_reset)
#define glecma_lexer_run GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_run)
#define glecma_lexer_set_strict GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_set_strict)
#define glecma_lexer_set_range GHOTIIO_LANG_ECMASCRIPT(glecma_lexer_set_range)
#define glecma_parse_options_resolve \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_options_resolve)
#define glecma_rule_message GHOTIIO_LANG_ECMASCRIPT(glecma_rule_message)
#define glecma_token_identifier_check \
  GHOTIIO_LANG_ECMASCRIPT(glecma_token_identifier_check)
#define glecma_token_kind_name GHOTIIO_LANG_ECMASCRIPT(glecma_token_kind_name)
#define glecma_token_punctuator GHOTIIO_LANG_ECMASCRIPT(glecma_token_punctuator)
#define glecma_token_value GHOTIIO_LANG_ECMASCRIPT(glecma_token_value)
#define glecma_token_value_free GHOTIIO_LANG_ECMASCRIPT(glecma_token_value_free)

// stream.h
#define GLECMA_Stream GHOTIIO_LANG_ECMASCRIPT(GLECMA_Stream)
#define GLECMA_StreamCloseFn GHOTIIO_LANG_ECMASCRIPT(GLECMA_StreamCloseFn)
#define GLECMA_StreamReadFn GHOTIIO_LANG_ECMASCRIPT(GLECMA_StreamReadFn)
#define glecma_source_create_stream \
  GHOTIIO_LANG_ECMASCRIPT(glecma_source_create_stream)
#define glecma_stream_create_callback \
  GHOTIIO_LANG_ECMASCRIPT(glecma_stream_create_callback)
#define glecma_stream_create_file \
  GHOTIIO_LANG_ECMASCRIPT(glecma_stream_create_file)
#define glecma_stream_create_memory \
  GHOTIIO_LANG_ECMASCRIPT(glecma_stream_create_memory)
#define glecma_stream_destroy GHOTIIO_LANG_ECMASCRIPT(glecma_stream_destroy)
#define glecma_stream_eof GHOTIIO_LANG_ECMASCRIPT(glecma_stream_eof)
#define glecma_stream_read GHOTIIO_LANG_ECMASCRIPT(glecma_stream_read)
#define glecma_stream_seek GHOTIIO_LANG_ECMASCRIPT(glecma_stream_seek)
#define glecma_stream_size GHOTIIO_LANG_ECMASCRIPT(glecma_stream_size)
#define glecma_stream_tell GHOTIIO_LANG_ECMASCRIPT(glecma_stream_tell)

// tree.h and the parser (internal)
#define GLECMA_Node GHOTIIO_LANG_ECMASCRIPT(GLECMA_Node)
#define GLECMA_Tree GHOTIIO_LANG_ECMASCRIPT(GLECMA_Tree)
#define glecma_node_child GHOTIIO_LANG_ECMASCRIPT(glecma_node_child)
#define glecma_node_child_count GHOTIIO_LANG_ECMASCRIPT(glecma_node_child_count)
#define glecma_node_end GHOTIIO_LANG_ECMASCRIPT(glecma_node_end)
#define glecma_node_flags GHOTIIO_LANG_ECMASCRIPT(glecma_node_flags)
#define glecma_node_kind GHOTIIO_LANG_ECMASCRIPT(glecma_node_kind)
#define glecma_node_kind_name GHOTIIO_LANG_ECMASCRIPT(glecma_node_kind_name)
#define glecma_node_location GHOTIIO_LANG_ECMASCRIPT(glecma_node_location)
#define glecma_node_operator GHOTIIO_LANG_ECMASCRIPT(glecma_node_operator)
#define glecma_node_start GHOTIIO_LANG_ECMASCRIPT(glecma_node_start)
#define glecma_node_text GHOTIIO_LANG_ECMASCRIPT(glecma_node_text)
#define glecma_operator_text GHOTIIO_LANG_ECMASCRIPT(glecma_operator_text)
#define glecma_parse GHOTIIO_LANG_ECMASCRIPT(glecma_parse)
#define glecma_tree_destroy GHOTIIO_LANG_ECMASCRIPT(glecma_tree_destroy)
#define glecma_tree_dump GHOTIIO_LANG_ECMASCRIPT(glecma_tree_dump)
#define glecma_tree_eval_context GHOTIIO_LANG_ECMASCRIPT(glecma_tree_eval_context)
#define glecma_tree_goal GHOTIIO_LANG_ECMASCRIPT(glecma_tree_goal)
#define glecma_tree_root GHOTIIO_LANG_ECMASCRIPT(glecma_tree_root)
#define glecma_tree_source GHOTIIO_LANG_ECMASCRIPT(glecma_tree_source)
#define glecma_tree_strict GHOTIIO_LANG_ECMASCRIPT(glecma_tree_strict)
#define GLECMA_BEvent GHOTIIO_LANG_ECMASCRIPT(GLECMA_BEvent)
#define GLECMA_BMark GHOTIIO_LANG_ECMASCRIPT(GLECMA_BMark)
#define GLECMA_BNode GHOTIIO_LANG_ECMASCRIPT(GLECMA_BNode)
#define GLECMA_BSpec GHOTIIO_LANG_ECMASCRIPT(GLECMA_BSpec)
#define GLECMA_BText GHOTIIO_LANG_ECMASCRIPT(GLECMA_BText)
#define GLECMA_TreeBuilder GHOTIIO_LANG_ECMASCRIPT(GLECMA_TreeBuilder)
#define GLECMA_TreeBuilderOps GHOTIIO_LANG_ECMASCRIPT(GLECMA_TreeBuilderOps)
#define glecma_tree_builder GHOTIIO_LANG_ECMASCRIPT(glecma_tree_builder)
#define glecma_tree_event GHOTIIO_LANG_ECMASCRIPT(glecma_tree_event)
#define glecma_tree_event_count GHOTIIO_LANG_ECMASCRIPT(glecma_tree_event_count)
#define glecma_tree_finish GHOTIIO_LANG_ECMASCRIPT(glecma_tree_finish)
#define glecma_tree_is_checking GHOTIIO_LANG_ECMASCRIPT(glecma_tree_is_checking)
#define glecma_tree_open GHOTIIO_LANG_ECMASCRIPT(glecma_tree_open)
#define glecma_parse_internal GHOTIIO_LANG_ECMASCRIPT(glecma_parse_internal)
#define glecma_token_value_into GHOTIIO_LANG_ECMASCRIPT(glecma_token_value_into)
#define glecma_parse_options_goal \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_options_goal)
#define glecma_parse_options_raw \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_options_raw)
#define glecma_parse_options_eval \
  GHOTIIO_LANG_ECMASCRIPT(glecma_parse_options_eval)
#define glecma_context_flags_valid \
  GHOTIIO_LANG_ECMASCRIPT(glecma_context_flags_valid)
#define glecma_private_names_valid \
  GHOTIIO_LANG_ECMASCRIPT(glecma_private_names_valid)
#define glecma_tree_set_eval_context \
  GHOTIIO_LANG_ECMASCRIPT(glecma_tree_set_eval_context)

// The parser's internal functions (src/parse/parser.h).
#define parser_fail GHOTIIO_LANG_ECMASCRIPT(parser_fail)
#define parser_fail_token GHOTIIO_LANG_ECMASCRIPT(parser_fail_token)
#define parser_fail_limit GHOTIIO_LANG_ECMASCRIPT(parser_fail_limit)
#define parser_fail_result GHOTIIO_LANG_ECMASCRIPT(parser_fail_result)
#define parser_unexpected GHOTIIO_LANG_ECMASCRIPT(parser_unexpected)
#define parser_next GHOTIIO_LANG_ECMASCRIPT(parser_next)
#define parser_peek GHOTIIO_LANG_ECMASCRIPT(parser_peek)
#define parser_rescan GHOTIIO_LANG_ECMASCRIPT(parser_rescan)
#define parser_expect GHOTIIO_LANG_ECMASCRIPT(parser_expect)
#define parser_eat GHOTIIO_LANG_ECMASCRIPT(parser_eat)
#define parser_semicolon GHOTIIO_LANG_ECMASCRIPT(parser_semicolon)
#define parser_snap GHOTIIO_LANG_ECMASCRIPT(parser_snap)
#define parser_restore GHOTIIO_LANG_ECMASCRIPT(parser_restore)
#define parser_enter GHOTIIO_LANG_ECMASCRIPT(parser_enter)
#define parser_leave GHOTIIO_LANG_ECMASCRIPT(parser_leave)
#define parser_set_strict GHOTIIO_LANG_ECMASCRIPT(parser_set_strict)
#define parser_memo_add GHOTIIO_LANG_ECMASCRIPT(parser_memo_add)
#define parser_memo_has GHOTIIO_LANG_ECMASCRIPT(parser_memo_has)
#define parser_ptrset_add GHOTIIO_LANG_ECMASCRIPT(parser_ptrset_add)
#define parser_ptrset_has GHOTIIO_LANG_ECMASCRIPT(parser_ptrset_has)
#define parser_ptrset_clear GHOTIIO_LANG_ECMASCRIPT(parser_ptrset_clear)
#define parser_ptrset_release GHOTIIO_LANG_ECMASCRIPT(parser_ptrset_release)
#define module_free GHOTIIO_LANG_ECMASCRIPT(module_free)
#define parse_module_items GHOTIIO_LANG_ECMASCRIPT(parse_module_items)
#define module_finish GHOTIIO_LANG_ECMASCRIPT(module_finish)
#define parser_prologue GHOTIIO_LANG_ECMASCRIPT(parser_prologue)
#define parser_refuse GHOTIIO_LANG_ECMASCRIPT(parser_refuse)
#define parser_execute GHOTIIO_LANG_ECMASCRIPT(parser_execute)
#define parser_kid GHOTIIO_LANG_ECMASCRIPT(parser_kid)
#define parser_make GHOTIIO_LANG_ECMASCRIPT(parser_make)
#define parser_make_body GHOTIIO_LANG_ECMASCRIPT(parser_make_body)
#define parser_make_text GHOTIIO_LANG_ECMASCRIPT(parser_make_text)
#define parser_text GHOTIIO_LANG_ECMASCRIPT(parser_text)
#define parser_slice GHOTIIO_LANG_ECMASCRIPT(parser_slice)
#define parser_event GHOTIIO_LANG_ECMASCRIPT(parser_event)
#define parser_amend_reference GHOTIIO_LANG_ECMASCRIPT(parser_amend_reference)
#define parser_materializing GHOTIIO_LANG_ECMASCRIPT(parser_materializing)
#define parse_expression GHOTIIO_LANG_ECMASCRIPT(parse_expression)
#define parse_assignment GHOTIIO_LANG_ECMASCRIPT(parse_assignment)
#define parse_unary GHOTIIO_LANG_ECMASCRIPT(parse_unary)
#define parse_lhs GHOTIIO_LANG_ECMASCRIPT(parse_lhs)
#define parse_ident_ref GHOTIIO_LANG_ECMASCRIPT(parse_ident_ref)
#define parse_arguments GHOTIIO_LANG_ECMASCRIPT(parse_arguments)
#define parse_template GHOTIIO_LANG_ECMASCRIPT(parse_template)
#define parse_function_expression \
  GHOTIIO_LANG_ECMASCRIPT(parse_function_expression)
#define parse_class_expression GHOTIIO_LANG_ECMASCRIPT(parse_class_expression)
#define parse_arrow_paren GHOTIIO_LANG_ECMASCRIPT(parse_arrow_paren)
#define parse_arrow_ident GHOTIIO_LANG_ECMASCRIPT(parse_arrow_ident)
#define expr_valid_target GHOTIIO_LANG_ECMASCRIPT(expr_valid_target)
#define expr_mark_write GHOTIIO_LANG_ECMASCRIPT(expr_mark_write)
#define parse_property_key GHOTIIO_LANG_ECMASCRIPT(parse_property_key)
#define token_is_ascii GHOTIIO_LANG_ECMASCRIPT(token_is_ascii)
#define parse_binding_target GHOTIIO_LANG_ECMASCRIPT(parse_binding_target)
#define parse_binding_element GHOTIIO_LANG_ECMASCRIPT(parse_binding_element)
#define parse_assignment_pattern \
  GHOTIIO_LANG_ECMASCRIPT(parse_assignment_pattern)
#define parse_binding_identifier \
  GHOTIIO_LANG_ECMASCRIPT(parse_binding_identifier)
#define parse_function_declaration \
  GHOTIIO_LANG_ECMASCRIPT(parse_function_declaration)
#define parse_method GHOTIIO_LANG_ECMASCRIPT(parse_method)
#define parse_class_declaration GHOTIIO_LANG_ECMASCRIPT(parse_class_declaration)
#define parse_function_params GHOTIIO_LANG_ECMASCRIPT(parse_function_params)
#define parse_function_body GHOTIIO_LANG_ECMASCRIPT(parse_function_body)
#define parse_statement GHOTIIO_LANG_ECMASCRIPT(parse_statement)
#define parse_statement_list_item \
  GHOTIIO_LANG_ECMASCRIPT(parse_statement_list_item)
#define parse_block GHOTIIO_LANG_ECMASCRIPT(parse_block)
#define parse_statement_list GHOTIIO_LANG_ECMASCRIPT(parse_statement_list)
#define parse_variable_declaration \
  GHOTIIO_LANG_ECMASCRIPT(parse_variable_declaration)

/// @endcond

#endif // GHOTI_IO_GLECMA_NAMESPACE_H
