/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rsubtitle_vtt.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * What it implements: WebVTT cue parsing and text/entity handling.
 *
 * What it does not implement: subtitle rendering or WebVTT encoding.
 */

#include <float.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "rsubtitle_vtt_internal.h"
#include "rsubtitle_languages.h"
#include "rsubtitle_entities.h"

enum vtt_css_state
{
   VTT_CSS_START, VTT_CSS_SPACE, VTT_CSS_COMMENT, VTT_CSS_NAME,
   VTT_CSS_STRING, VTT_CSS_URL_START, VTT_CSS_URL, VTT_CSS_URL_END,
   VTT_CSS_BAD_URL, VTT_CSS_INTEGER, VTT_CSS_FRACTION,
   VTT_CSS_EXP_SIGN, VTT_CSS_EXPONENT, VTT_CSS_ESCAPE, VTT_CSS_DONE
};

struct rsubtitle_vtt_css
{
   const char *input;
   char *buffer;
   size_t size, position, capacity, used;
   double number;
   rsubtitle_vtt_css_token_t token;
   enum vtt_css_state state, return_state;
   uint32_t escape;
   unsigned escape_digits, digits, exponent;
   int power, negative, exponent_negative, quote;
   int begun, reset, star, url_space, pending_space;
};

struct vtt_css_tree_node
{
   rsubtitle_vtt_css_node_t view;
   size_t last_child;
   uint32_t closing;
};

struct vtt_css_pool
{
   struct vtt_css_pool *next;
   size_t used, capacity;
};

struct rsubtitle_vtt_css_tree
{
   struct vtt_css_tree_node **nodes;
   struct vtt_css_pool *pool;
   rsubtitle_vtt_css_t *lexer;
   rsubtitle_vtt_css_token_t pending;
   char *copy;
   size_t copied, count, current, pool_bytes;
   unsigned chunks, depth;
   int begun, active, failed;
};

enum vtt_css_declaration_phase
{
   VTT_CSS_DECL_START = 0,
   VTT_CSS_DECL_COLON,
   VTT_CSS_DECL_VALUE,
   VTT_CSS_DECL_BAD,
   VTT_CSS_DECL_AT
};

struct rsubtitle_vtt_selector_pattern
{
   const char *value;
   uint32_t *prefix;
   size_t length, capacity, position, matched;
   enum rsubtitle_vtt_selector_operator op;
   unsigned insensitive, space, ready, begun;
};

enum vtt_tag_grammar
{
   VTT_TAG_FIRST, VTT_TAG_EXTLANG, VTT_TAG_SCRIPT, VTT_TAG_REGION,
   VTT_TAG_VARIANT, VTT_TAG_EXTENSION, VTT_TAG_PRIVATE
};

struct rsubtitle_vtt_tag
{
   uint64_t key, singletons;
   uint64_t *variants;
   const char *text;
   size_t length, position, count, capacity, clearing, probe;
   rsubtitle_vtt_alias_lookup_t alias;
   uint32_t hash;
   enum vtt_tag_grammar grammar;
   unsigned begun, whole, alpha, digit, first_digit, extlangs;
   unsigned need_value, ended, hashing, cleared;
   int result;
};

struct vtt_language_span
{
   const char *text;
   size_t length;
};

enum vtt_normal_phase
{
   VTT_NORMAL_VALIDATE, VTT_NORMAL_RANGE_KEY, VTT_NORMAL_WHOLE, VTT_NORMAL_PRIMARY,
   VTT_NORMAL_PRIMARY_ALIAS, VTT_NORMAL_EXTLANG, VTT_NORMAL_EXTLANG_ALIAS,
   VTT_NORMAL_PREFIX_ALIAS, VTT_NORMAL_HEAD, VTT_NORMAL_SUBTAG,
   VTT_NORMAL_SUBTAG_ALIAS, VTT_NORMAL_GROUP_SCAN,
   VTT_NORMAL_GROUP_EMIT, VTT_NORMAL_FINISH
};

struct rsubtitle_vtt_normalize
{
   rsubtitle_vtt_tag_t *grammar;
   char *output;
   const char *original, *text, *emit;
   const char *tail;
   size_t original_length, length, capacity, position, token_start, token_length;
   size_t output_position, copying, emit_length, emit_position;
   struct vtt_language_span head[5], groups[37], pending;
   rsubtitle_vtt_alias_lookup_t alias;
   rsubtitle_vtt_language_match_t validation;
   enum vtt_normal_phase phase;
   enum vtt_tag_grammar subtag;
   enum rsubtitle_vtt_alias_kind kind;
   unsigned begun, extlang, extlangs, unknown, head_index, group, group_index;
   unsigned token_ready, emit_active, emit_dash, changed, copy_active;
   unsigned alias_hops;
   unsigned range, first_wildcard, primary_target, group_payload, key_length;
   int result;
   char range_key[65];
};

enum vtt_text_state
{
   VTT_TEXT_DATA, VTT_TEXT_TAG, VTT_TEXT_NAME, VTT_TEXT_CLASS_NAME,
   VTT_TEXT_ANNOTATION, VTT_TEXT_END, VTT_TEXT_TIME,
   VTT_TEXT_REFERENCE, VTT_TEXT_NUMBER_START, VTT_TEXT_NUMBER,
   VTT_TEXT_PENDING
};

enum vtt_seal_stage
{
   VTT_SEAL_HINTS, VTT_SEAL_SUFFIX, VTT_SEAL_RELATIVE
};

enum vtt_language_state
{
   VTT_LANGUAGE_NONE, VTT_LANGUAGE_HASH, VTT_LANGUAGE_LOOKUP,
   VTT_LANGUAGE_COMPARE, VTT_LANGUAGE_NORMALIZE
};

struct vtt_text_node
{
   rsubtitle_vtt_node_t view;
   const char *raw;
   size_t offset, classes, last_child;
   uint32_t subtree_end, suffix_timestamp;
   /* Sealed language nodes use storage as a prepared-key index. */
   unsigned depth, storage;
   char bytes[8];
};

struct vtt_text_class
{
   const char *text;
   size_t size;
};

struct vtt_text_language
{
   const char *raw;
   size_t raw_length;
   rsubtitle_vtt_language_key_t key;
   uint32_t hash, next;
};

struct rsubtitle_vtt_text
{
   struct vtt_text_node **nodes;
   struct vtt_text_class **classes;
   struct vtt_text_language **languages;
   rsubtitle_vtt_normalize_t *language_normal;
   uint32_t *language_buckets;
   char **pool;
   const char *input;
   rsubtitle_vtt_cue_t cue;
   size_t count, class_count, language_count, pool_size;
   size_t language_position;
   unsigned node_chunks, class_chunks, language_chunks, pool_chunks;
   size_t size, position, raw_start, base, current, seal, seal_class;
   size_t name_start, class_start, class_mark, pool_mark;
   size_t reference_start, match, match_end, entity_node;
   unsigned name_length, base_number, number_digits, pending_count, pending_index;
   uint32_t number, pending[2];
   uint32_t before_timestamp;
   uint32_t language_hash, language_lookup;
   enum vtt_text_state state, return_state;
   enum vtt_seal_stage seal_stage;
   enum vtt_language_state language_state;
   enum rsubtitle_vtt_node_kind kind;
   int active, sealed, annotation_space;
   char name[33];
};

enum vtt_region_setting
{
   VTT_REGION_UNKNOWN, VTT_REGION_ID, VTT_REGION_WIDTH, VTT_REGION_LINES,
   VTT_REGION_ANCHOR, VTT_REGION_VIEWPORT, VTT_REGION_SCROLL
};

struct vtt_region_entry
{
   rsubtitle_vtt_region_t view;
   uint32_t hash, next;
};

struct rsubtitle_vtt_regions
{
   struct vtt_region_entry **entries;
   uint32_t *buckets;
   const char *input;
   size_t count, size, position, token, colon, value;
   double number, decimal, place, first;
   uint32_t hash;
   unsigned chunks, lines, component;
   enum vtt_region_setting kind;
   int active, in_token, bad, digits, fraction, after_dot, percent;
};


static int vtt_css_peek(const rsubtitle_vtt_css_t *css, size_t offset)
{
   return offset < css->size - css->position
      ? (unsigned char)css->input[css->position + offset] : -1;
}

static int vtt_css_space(int c)
{
   return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static int vtt_css_digit(int c)
{
   return c >= '0' && c <= '9';
}

static int vtt_css_hex(int c)
{
   if (vtt_css_digit(c)) return c - '0';
   if (c >= 'a' && c <= 'f') return c - 'a' + 10;
   return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int vtt_css_name_start(int c)
{
   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
      || c == '_' || c >= 128 || c == 0;
}

static int vtt_css_escape_valid(int a, int b)
{
   return a == '\\' && b != '\n' && b != '\r' && b != '\f';
}

static int vtt_css_ident(int a, int b, int c)
{
   if (a == '-') return vtt_css_name_start(b) || b == '-' || vtt_css_escape_valid(b, c);
   return vtt_css_name_start(a) || vtt_css_escape_valid(a, b);
}

static int vtt_css_number_start(int a, int b, int c)
{
   if (a == '+' || a == '-') return vtt_css_digit(b) || (b == '.' && vtt_css_digit(c));
   return vtt_css_digit(a) || (a == '.' && vtt_css_digit(b));
}

static void vtt_css_scalar(rsubtitle_vtt_css_t *css, uint32_t c)
{
   if (css->state == VTT_CSS_ESCAPE && css->return_state == VTT_CSS_BAD_URL) return;
   if (!c || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) c = 0xfffd;
   if (c < 0x80) css->buffer[css->used++] = (char)c;
   else if (c < 0x800)
   {
      css->buffer[css->used++] = (char)(0xc0 | (c >> 6));
      css->buffer[css->used++] = (char)(0x80 | (c & 63));
   }
   else if (c < 0x10000)
   {
      css->buffer[css->used++] = (char)(0xe0 | (c >> 12));
      css->buffer[css->used++] = (char)(0x80 | ((c >> 6) & 63));
      css->buffer[css->used++] = (char)(0x80 | (c & 63));
   }
   else
   {
      css->buffer[css->used++] = (char)(0xf0 | (c >> 18));
      css->buffer[css->used++] = (char)(0x80 | ((c >> 12) & 63));
      css->buffer[css->used++] = (char)(0x80 | ((c >> 6) & 63));
      css->buffer[css->used++] = (char)(0x80 | (c & 63));
   }
}

static void vtt_css_byte(rsubtitle_vtt_css_t *css, int c)
{
   if (c) css->buffer[css->used++] = (char)c;
   else vtt_css_scalar(css, 0);
   css->position++;
}

static int vtt_css_emit(rsubtitle_vtt_css_t *css, rsubtitle_vtt_css_token_t *token)
{
   css->buffer[css->used] = 0;
   css->token.text = css->buffer;
   css->token.length = css->used;
   *token = css->token;
   css->reset = 1;
   return 1;
}

static void vtt_css_escape_begin(rsubtitle_vtt_css_t *css)
{
   css->return_state = css->state;
   css->state = VTT_CSS_ESCAPE;
   css->escape = css->escape_digits = 0;
   css->position++;
}

static double vtt_css_numeric_value(const rsubtitle_vtt_css_t *css)
{
   static const double powers[] = {1e1, 1e2, 1e4, 1e8, 1e16, 1e32, 1e64, 1e128, 1e256};
   int power = css->power + (css->exponent_negative ? -(int)css->exponent : (int)css->exponent);
   unsigned i, magnitude;
   double value = css->number;
   if (!value || power < -340) value = 0.0;
   else if (power > 308) value = DBL_MAX;
   else
   {
      magnitude = (unsigned)(power < 0 ? -power : power);
      for (i = 0; i < sizeof(powers) / sizeof(powers[0]); i++)
         if (magnitude & (1u << i))
         {
            if (power < 0) value /= powers[i];
            else if (value > DBL_MAX / powers[i]) value = DBL_MAX;
            else value *= powers[i];
         }
   }
   return css->negative ? -value : value;
}

static int vtt_css_numeric_step(rsubtitle_vtt_css_t *css,
      rsubtitle_vtt_css_token_t *token, int c)
{
   int next = vtt_css_peek(css, 1), third = vtt_css_peek(css, 2);
   if (css->state == VTT_CSS_EXP_SIGN)
   {
      css->exponent_negative = c == '-';
      if (c == '+' || c == '-') css->position++;
      css->state = VTT_CSS_EXPONENT;
      return 0;
   }
   if (vtt_css_digit(c))
   {
      unsigned digit = (unsigned)(c - '0');
      if (css->state == VTT_CSS_EXPONENT)
      {
         if (css->exponent < 100000) css->exponent = css->exponent * 10 + digit;
         if (css->exponent > 100000) css->exponent = 100000;
      }
      else if (!css->number && !digit)
      {
         if (css->state == VTT_CSS_FRACTION) css->power--;
      }
      else if (css->digits < 17)
      {
         css->number = css->number * 10 + digit;
         css->digits++;
         if (css->state == VTT_CSS_FRACTION) css->power--;
      }
      else if (css->state == VTT_CSS_INTEGER) css->power++;
      css->position++;
      return 0;
   }
   if (css->state == VTT_CSS_INTEGER && c == '.' && vtt_css_digit(next))
   {
      css->token.flags &= ~RSUBTITLE_CSS_INTEGER; css->state = VTT_CSS_FRACTION; css->position++;
      return 0;
   }
   if (css->state != VTT_CSS_EXPONENT && (c == 'e' || c == 'E')
         && (vtt_css_digit(next) || ((next == '+' || next == '-') && vtt_css_digit(third))))
   {
      css->token.flags &= ~RSUBTITLE_CSS_INTEGER; css->state = VTT_CSS_EXP_SIGN; css->position++;
      return 0;
   }
   css->token.number = vtt_css_numeric_value(css);
   css->state = VTT_CSS_START;
   if (c == '%')
   {
      css->token.kind = RSUBTITLE_CSS_PERCENT; css->position++;
   }
   else if (vtt_css_ident(c, next, third))
   {
      css->token.kind = RSUBTITLE_CSS_DIMENSION; css->state = VTT_CSS_NAME;
      return 0;
   }
   return vtt_css_emit(css, token);
}

rsubtitle_vtt_css_t *rsubtitle_vtt_css_new(void)
{
   return (rsubtitle_vtt_css_t*)calloc(1, sizeof(rsubtitle_vtt_css_t));
}

void rsubtitle_vtt_css_free(rsubtitle_vtt_css_t *css)
{
   if (css) { free(css->buffer); free(css); }
}

int rsubtitle_vtt_css_begin(rsubtitle_vtt_css_t *css, const char *input, size_t size)
{
   char *buffer;
   size_t capacity;
   if (!css || (!input && size) || size > 65536
         || (css->begun && css->state != VTT_CSS_DONE)) return 0;
   capacity = size * 3 + 4;
   if (css->capacity < capacity)
   {
      buffer = (char*)realloc(css->buffer, capacity);
      if (!buffer) return 0;
      css->buffer = buffer; css->capacity = capacity;
   }
   css->input = input; css->size = size; css->position = 0;
   css->state = VTT_CSS_START; css->return_state = VTT_CSS_START;
   css->used = css->pending_space = css->star = css->url_space = 0;
   css->begun = css->reset = 1;
   return 1;
}

static int vtt_css_start_step(rsubtitle_vtt_css_t *css,
      rsubtitle_vtt_css_token_t *token, int c, int next, int third)
{
   if (c < 0) { css->state = VTT_CSS_DONE; return 2; }
   if (c == '/' && next == '*')
   {
      css->state = VTT_CSS_COMMENT; css->star = 0; css->position += 2;
   }
   else if (vtt_css_space(c)) css->state = VTT_CSS_SPACE;
   else if (c == '"' || c == '\'')
   {
      css->quote = c; css->state = VTT_CSS_STRING;
      css->token.kind = RSUBTITLE_CSS_STRING; css->position++;
   }
   else if (c == '<' && next == '!' && third == '-' && vtt_css_peek(css, 3) == '-')
   {
      css->position += 4; css->token.kind = RSUBTITLE_CSS_CDO;
      return vtt_css_emit(css, token);
   }
   else if (c == '-' && next == '-' && third == '>')
   {
      css->position += 3; css->token.kind = RSUBTITLE_CSS_CDC;
      return vtt_css_emit(css, token);
   }
   else if (vtt_css_number_start(c, next, third))
   {
      css->negative = c == '-'; css->number = 0; css->power = 0;
      css->digits = css->exponent = css->exponent_negative = 0;
      css->state = VTT_CSS_INTEGER; css->token.kind = RSUBTITLE_CSS_NUMBER;
      css->token.flags = RSUBTITLE_CSS_INTEGER;
      if (c == '+') css->token.flags |= RSUBTITLE_CSS_PLUS;
      else if (c == '-') css->token.flags |= RSUBTITLE_CSS_MINUS;
      if (c == '+' || c == '-') css->position++;
   }
   else if (c == '#' && (vtt_css_name_start(next) || vtt_css_digit(next)
            || next == '-' || vtt_css_escape_valid(next, third)))
   {
      css->token.kind = RSUBTITLE_CSS_HASH;
      css->token.flags = vtt_css_ident(next, third, vtt_css_peek(css, 3)) ? RSUBTITLE_CSS_ID : 0;
      css->state = VTT_CSS_NAME; css->position++;
   }
   else if (c == '@' && vtt_css_ident(next, third, vtt_css_peek(css, 3)))
   {
      css->token.kind = RSUBTITLE_CSS_AT; css->state = VTT_CSS_NAME; css->position++;
   }
   else if (vtt_css_ident(c, next, third))
   {
      css->token.kind = RSUBTITLE_CSS_IDENT; css->state = VTT_CSS_NAME;
   }
   else
   {
      css->token.kind = RSUBTITLE_CSS_DELIM; css->token.delimiter = (unsigned)c;
      css->position++;
      return vtt_css_emit(css, token);
   }
   return 0;
}

static int vtt_css_name_step(rsubtitle_vtt_css_t *css,
      rsubtitle_vtt_css_token_t *token, int c, int next)
{
   if (vtt_css_name_start(c) || vtt_css_digit(c) || c == '-') vtt_css_byte(css, c);
   else if (vtt_css_escape_valid(c, next)) vtt_css_escape_begin(css);
   else
   {
      css->state = VTT_CSS_START;
      if (c == '(' && css->token.kind == RSUBTITLE_CSS_IDENT)
      {
         css->position++; css->token.kind = RSUBTITLE_CSS_FUNCTION;
         if (css->used == 3 && (css->buffer[0] == 'u' || css->buffer[0] == 'U')
               && (css->buffer[1] == 'r' || css->buffer[1] == 'R')
               && (css->buffer[2] == 'l' || css->buffer[2] == 'L'))
         {
            css->url_space = 0; css->state = VTT_CSS_URL_START;
            return 0;
         }
      }
      return vtt_css_emit(css, token);
   }
   return 0;
}

static int vtt_css_string_step(rsubtitle_vtt_css_t *css,
      rsubtitle_vtt_css_token_t *token, int c, int next, int third)
{
   if (c < 0 || c == css->quote)
   {
      if (c >= 0) css->position++;
      css->state = VTT_CSS_START;
      return vtt_css_emit(css, token);
   }
   if (c == '\n' || c == '\r' || c == '\f')
   {
      css->used = 0; css->token.kind = RSUBTITLE_CSS_BAD_STRING; css->state = VTT_CSS_START;
      return vtt_css_emit(css, token);
   }
   if (c == '\\')
   {
      if (next < 0) css->position++;
      else if (next == '\n' || next == '\r' || next == '\f')
         css->position += next == '\r' && third == '\n' ? 3 : 2;
      else vtt_css_escape_begin(css);
   }
   else vtt_css_byte(css, c);
   return 0;
}

static int vtt_css_url_step(rsubtitle_vtt_css_t *css,
      rsubtitle_vtt_css_token_t *token, int c, int next)
{
   switch (css->state)
   {
      case VTT_CSS_URL_START:
         if (vtt_css_space(c)) { css->position++; css->url_space = 1; return 0; }
         if (c == '"' || c == '\'')
         {
            css->pending_space = css->url_space; css->state = VTT_CSS_START;
            return vtt_css_emit(css, token);
         }
         css->used = 0; css->token.kind = RSUBTITLE_CSS_URL; css->state = VTT_CSS_URL;
         return 0;
      case VTT_CSS_URL:
      case VTT_CSS_URL_END:
         if (c < 0 || c == ')')
         {
            if (c >= 0) css->position++;
            css->state = VTT_CSS_START;
            return vtt_css_emit(css, token);
         }
         if (vtt_css_space(c)) { css->position++; css->state = VTT_CSS_URL_END; return 0; }
         if (css->state == VTT_CSS_URL_END || c == '"' || c == '\'' || c == '('
               || (c > 0 && c <= 8) || c == 11 || (c >= 14 && c <= 31) || c == 127
               || (c == '\\' && !vtt_css_escape_valid(c, next)))
         {
            css->state = VTT_CSS_BAD_URL; css->token.kind = RSUBTITLE_CSS_BAD_URL;
         }
         else if (c == '\\') vtt_css_escape_begin(css);
         else vtt_css_byte(css, c);
         return 0;
      case VTT_CSS_BAD_URL:
         if (c < 0 || c == ')')
         {
            if (c >= 0) css->position++;
            css->used = 0; css->state = VTT_CSS_START;
            return vtt_css_emit(css, token);
         }
         if (vtt_css_escape_valid(c, next)) vtt_css_escape_begin(css);
         else css->position++;
         return 0;
      default: return -1;
   }
}

static int vtt_css_escape_step(rsubtitle_vtt_css_t *css, int c, int next)
{
   int hex = vtt_css_hex(c);
   if (hex >= 0 && css->escape_digits < 6)
   {
      css->escape = css->escape * 16 + (unsigned)hex;
      css->escape_digits++; css->position++;
      return 0;
   }
   if (css->escape_digits)
   {
      if (vtt_css_space(c)) css->position += c == '\r' && next == '\n' ? 2 : 1;
      vtt_css_scalar(css, css->escape);
   }
   else if (c < 0) vtt_css_scalar(css, 0xfffd);
   else
   {
      if (css->return_state != VTT_CSS_BAD_URL) vtt_css_byte(css, c);
      else css->position++;
   }
   css->state = css->return_state;
   return 0;
}

int rsubtitle_vtt_css_step(rsubtitle_vtt_css_t *css, rsubtitle_vtt_css_token_t *token)
{
   int c, next, third;
   if (!css || !token || !css->begun) return -1;
   if (css->reset)
   {
      memset(&css->token, 0, sizeof(css->token));
      css->used = css->reset = 0;
   }
   if (css->pending_space)
   {
      css->pending_space = 0; css->token.kind = RSUBTITLE_CSS_SPACE;
      css->buffer[css->used++] = ' ';
      return vtt_css_emit(css, token);
   }
   c = vtt_css_peek(css, 0); next = vtt_css_peek(css, 1); third = vtt_css_peek(css, 2);
   if (css->state >= VTT_CSS_INTEGER && css->state <= VTT_CSS_EXPONENT)
      return vtt_css_numeric_step(css, token, c);
   switch (css->state)
   {
      case VTT_CSS_START: return vtt_css_start_step(css, token, c, next, third);
      case VTT_CSS_SPACE:
         if (vtt_css_space(c)) { css->position++; return 0; }
         css->state = VTT_CSS_START; css->token.kind = RSUBTITLE_CSS_SPACE;
         css->buffer[css->used++] = ' ';
         return vtt_css_emit(css, token);
      case VTT_CSS_COMMENT:
         if (c < 0) { css->state = VTT_CSS_DONE; return 2; }
         css->position++;
         if (css->star && c == '/') css->state = VTT_CSS_START;
         css->star = c == '*';
         return 0;
      case VTT_CSS_NAME: return vtt_css_name_step(css, token, c, next);
      case VTT_CSS_STRING: return vtt_css_string_step(css, token, c, next, third);
      case VTT_CSS_URL_START:
      case VTT_CSS_URL:
      case VTT_CSS_URL_END:
      case VTT_CSS_BAD_URL: return vtt_css_url_step(css, token, c, next);
      case VTT_CSS_ESCAPE: return vtt_css_escape_step(css, c, next);
      case VTT_CSS_DONE: return 2;
      default: return -1;
   }
}

#define VTT_CSS_NODE_LIMIT 262144u
#define VTT_CSS_NODE_CHUNK 256u
#define VTT_CSS_POOL_CHUNK 4096u

static struct vtt_css_tree_node *vtt_css_tree_at(
      const rsubtitle_vtt_css_tree_t *tree, size_t index)
{
   return &tree->nodes[index / VTT_CSS_NODE_CHUNK][index % VTT_CSS_NODE_CHUNK];
}

static char *vtt_css_tree_string(rsubtitle_vtt_css_tree_t *tree, size_t size)
{
   struct vtt_css_pool *pool = tree->pool;
   char *text;
   if (size > RSUBTITLE_SRT_MAX_INPUT - tree->pool_bytes) return NULL;
   if (!pool || size > pool->capacity - pool->used)
   {
      size_t capacity = size < VTT_CSS_POOL_CHUNK ? VTT_CSS_POOL_CHUNK : size;
      pool = (struct vtt_css_pool*)malloc(sizeof(*pool) + capacity);
      if (!pool) return NULL;
      pool->capacity = capacity; pool->used = 0;
      pool->next = tree->pool; tree->pool = pool;
   }
   text = (char*)(pool + 1) + pool->used;
   pool->used += size;
   tree->pool_bytes += size;
   return text;
}

static size_t vtt_css_tree_add(rsubtitle_vtt_css_tree_t *tree,
      const rsubtitle_vtt_css_token_t *token, uint32_t closing)
{
   size_t index = tree->count;
   struct vtt_css_tree_node *node;
   char *text = NULL;
   if (index == VTT_CSS_NODE_LIMIT) return RSUBTITLE_VTT_NO_NODE;
   if (!tree->nodes)
   {
      tree->nodes = (struct vtt_css_tree_node**)calloc(
            VTT_CSS_NODE_LIMIT / VTT_CSS_NODE_CHUNK, sizeof(*tree->nodes));
      if (!tree->nodes) return RSUBTITLE_VTT_NO_NODE;
   }
   if (index == (size_t)tree->chunks * VTT_CSS_NODE_CHUNK)
   {
      struct vtt_css_tree_node *chunk = (struct vtt_css_tree_node*)malloc(
            VTT_CSS_NODE_CHUNK * sizeof(*node));
      if (!chunk) return RSUBTITLE_VTT_NO_NODE;
      tree->nodes[tree->chunks++] = chunk;
   }
   if (token->length)
   {
      text = vtt_css_tree_string(tree, token->length + 1);
      if (!text) return RSUBTITLE_VTT_NO_NODE;
      tree->pending = *token; tree->copy = text; tree->copied = 0;
   }
   node = vtt_css_tree_at(tree, index);
   memset(node, 0, sizeof(*node));
   node->view.token = *token;
   node->view.token.text = text ? text : "";
   node->view.parent = tree->current;
   node->view.first_child = node->view.next = node->last_child = RSUBTITLE_VTT_NO_NODE;
   node->closing = closing;
   if (tree->current != RSUBTITLE_VTT_NO_NODE)
   {
      struct vtt_css_tree_node *parent = vtt_css_tree_at(tree, tree->current);
      if (parent->last_child != RSUBTITLE_VTT_NO_NODE)
         vtt_css_tree_at(tree, parent->last_child)->view.next = index;
      else parent->view.first_child = index;
      parent->last_child = index;
   }
   tree->count++;
   return index;
}

rsubtitle_vtt_css_tree_t *rsubtitle_vtt_css_tree_new(void)
{
   rsubtitle_vtt_css_tree_t *tree = (rsubtitle_vtt_css_tree_t*)calloc(1, sizeof(*tree));
   if (!tree) return NULL;
   tree->lexer = rsubtitle_vtt_css_new();
   if (!tree->lexer) { free(tree); return NULL; }
   tree->current = RSUBTITLE_VTT_NO_NODE;
   return tree;
}

void rsubtitle_vtt_css_tree_free(rsubtitle_vtt_css_tree_t *tree)
{
   unsigned i;
   if (!tree) return;
   while (tree->pool)
   {
      struct vtt_css_pool *next = tree->pool->next;
      free(tree->pool); tree->pool = next;
   }
   for (i = 0; i < tree->chunks; i++) free(tree->nodes[i]);
   free(tree->nodes);
   rsubtitle_vtt_css_free(tree->lexer);
   free(tree);
}

int rsubtitle_vtt_css_tree_begin(rsubtitle_vtt_css_tree_t *tree,
      const char *input, size_t size, size_t *root)
{
   rsubtitle_vtt_css_token_t token;
   if (root) *root = RSUBTITLE_VTT_NO_NODE;
   if (!tree || !root || tree->active || tree->failed
         || !rsubtitle_vtt_css_begin(tree->lexer, input, size)) return 0;
   memset(&token, 0, sizeof(token));
   token.kind = RSUBTITLE_CSS_ROOT;
   tree->current = RSUBTITLE_VTT_NO_NODE;
   *root = vtt_css_tree_add(tree, &token, 0);
   if (*root == RSUBTITLE_VTT_NO_NODE) { tree->failed = 1; return 0; }
   tree->current = *root; tree->depth = 0;
   tree->begun = tree->active = 1;
   return 1;
}

int rsubtitle_vtt_css_tree_step(rsubtitle_vtt_css_tree_t *tree)
{
   rsubtitle_vtt_css_token_t token;
   uint32_t closing = 0;
   size_t index;
   int status;
   if (!tree || !tree->begun || tree->failed) return -1;
   if (!tree->active) return 1;
   if (tree->copy)
   {
      if (tree->copied < tree->pending.length)
      {
         tree->copy[tree->copied] = tree->pending.text[tree->copied];
         tree->copied++;
      }
      else { tree->copy[tree->copied] = 0; tree->copy = NULL; }
      return 0;
   }
   status = rsubtitle_vtt_css_step(tree->lexer, &token);
   if (status < 0) { tree->failed = 1; return -1; }
   if (!status) return 0;
   if (status == 2)
   {
      tree->active = 0;
      return 1;
   }
   if (token.kind == RSUBTITLE_CSS_FUNCTION) closing = ')';
   else if (token.kind == RSUBTITLE_CSS_DELIM)
   {
      uint32_t c = token.delimiter;
      if (c == '(' || c == '[' || c == '{')
      {
         closing = c == '(' ? ')' : c == '[' ? ']' : '}';
         token.kind = RSUBTITLE_CSS_BLOCK;
      }
      else if (vtt_css_tree_at(tree, tree->current)->closing == c)
      {
         tree->current = vtt_css_tree_at(tree, tree->current)->view.parent;
         tree->depth--;
         return 0;
      }
   }
   if (closing && tree->depth == 128) { tree->failed = 1; return -1; }
   index = vtt_css_tree_add(tree, &token, closing);
   if (index == RSUBTITLE_VTT_NO_NODE) { tree->failed = 1; return -1; }
   if (closing) { tree->current = index; tree->depth++; }
   return 0;
}

size_t rsubtitle_vtt_css_tree_count(const rsubtitle_vtt_css_tree_t *tree)
{
   return tree && !tree->active && !tree->failed ? tree->count : 0;
}

const rsubtitle_vtt_css_node_t *rsubtitle_vtt_css_tree_node(
      const rsubtitle_vtt_css_tree_t *tree, size_t index)
{
   return index < rsubtitle_vtt_css_tree_count(tree) ? &vtt_css_tree_at(tree, index)->view : NULL;
}

int rsubtitle_vtt_css_rules_begin(rsubtitle_vtt_css_rules_t *rules,
      const rsubtitle_vtt_css_tree_t *tree, size_t root)
{
   const rsubtitle_vtt_css_node_t *node = rsubtitle_vtt_css_tree_node(tree, root);
   if (!rules || !node || (node->token.kind != RSUBTITLE_CSS_ROOT
         && (node->token.kind != RSUBTITLE_CSS_BLOCK || node->token.delimiter != '{')))
      return 0;
   rules->tree = tree;
   rules->cursor = node->first_child;
   rules->first = rules->last = RSUBTITLE_VTT_NO_NODE;
   rules->at_rule = rules->prefix = 0;
   rules->top_level = node->token.kind == RSUBTITLE_CSS_ROOT;
   return 1;
}

int rsubtitle_vtt_css_rules_step(rsubtitle_vtt_css_rules_t *rules,
      rsubtitle_vtt_css_rule_t *rule)
{
   const rsubtitle_vtt_css_node_t *node;
   size_t index;
   int body, semicolon;
   if (!rules || !rule || !rules->tree) return -1;
   index = rules->cursor;
   if (index == RSUBTITLE_VTT_NO_NODE)
   {
      if (rules->first == RSUBTITLE_VTT_NO_NODE || !rules->at_rule) return 2;
      rule->first = rules->first; rule->last = rules->last;
      rule->body = RSUBTITLE_VTT_NO_NODE; rule->at_rule = 1;
      rules->first = rules->last = RSUBTITLE_VTT_NO_NODE;
      return 1;
   }
   node = rsubtitle_vtt_css_tree_node(rules->tree, index);
   if (!node) return -1;
   rules->cursor = node->next;
   body = node->token.kind == RSUBTITLE_CSS_BLOCK && node->token.delimiter == '{';
   semicolon = node->token.kind == RSUBTITLE_CSS_DELIM && node->token.delimiter == ';';
   if (rules->first == RSUBTITLE_VTT_NO_NODE)
   {
      if (node->token.kind == RSUBTITLE_CSS_SPACE
            || (rules->top_level && (node->token.kind == RSUBTITLE_CSS_CDO
                  || node->token.kind == RSUBTITLE_CSS_CDC)))
         return 0;
      if (body)
      {
         rule->first = rule->last = RSUBTITLE_VTT_NO_NODE;
         rule->body = index; rule->at_rule = 0;
         return 1;
      }
      rules->first = index;
      rules->at_rule = node->token.kind == RSUBTITLE_CSS_AT;
      rules->prefix = node->token.kind == RSUBTITLE_CSS_IDENT && node->token.length >= 2
         && node->token.text[0] == '-' && node->token.text[1] == '-';
      rules->last = index;
      return 0;
   }
   if (body && !rules->at_rule && rules->prefix == 2)
   {
      rules->first = rules->last = RSUBTITLE_VTT_NO_NODE;
      return 0;
   }
   if (node->token.kind != RSUBTITLE_CSS_SPACE && rules->prefix == 1)
      rules->prefix = node->token.kind == RSUBTITLE_CSS_DELIM && node->token.delimiter == ':' ? 2 : 0;
   if (body || (semicolon && rules->at_rule))
   {
      rule->first = rules->first; rule->last = rules->last;
      rule->body = body ? index : RSUBTITLE_VTT_NO_NODE;
      rule->at_rule = rules->at_rule;
      rules->first = rules->last = RSUBTITLE_VTT_NO_NODE;
      return 1;
   }
   rules->last = index;
   return 0;
}

int rsubtitle_vtt_css_declarations_begin(rsubtitle_vtt_css_declarations_t *decls,
      const rsubtitle_vtt_css_tree_t *tree, size_t body)
{
   const rsubtitle_vtt_css_node_t *node = rsubtitle_vtt_css_tree_node(tree, body);
   if (!decls || !node || (node->token.kind != RSUBTITLE_CSS_ROOT
         && (node->token.kind != RSUBTITLE_CSS_BLOCK || node->token.delimiter != '{')))
      return 0;
   memset(decls, 0, sizeof(*decls));
   decls->tree = tree;
   decls->cursor = node->first_child;
   return 1;
}

static int vtt_css_declaration_finish(rsubtitle_vtt_css_declarations_t *decls,
      rsubtitle_vtt_css_declaration_t *declaration)
{
   const rsubtitle_vtt_css_node_t *last = rsubtitle_vtt_css_tree_node(decls->tree, decls->last[0]);
   const rsubtitle_vtt_css_node_t *bang = rsubtitle_vtt_css_tree_node(decls->tree, decls->last[1]);
   const rsubtitle_vtt_css_node_t *property = rsubtitle_vtt_css_tree_node(decls->tree, decls->property);
   size_t i, values = decls->values;
   unsigned important = 0;
   decls->phase = VTT_CSS_DECL_START;
   if (last && bang && last->token.kind == RSUBTITLE_CSS_IDENT
         && last->token.length == 9 && bang->token.kind == RSUBTITLE_CSS_DELIM
         && bang->token.delimiter == '!')
   {
      important = 1;
      for (i = 0; i < 9; i++)
      {
         unsigned c = (unsigned char)last->token.text[i];
         if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
         if (c != (unsigned char)"important"[i]) important = 0;
      }
   }
   if (important) values -= 2;
   if (decls->curly && values != 1 && !(property->token.length >= 2
         && property->token.text[0] == '-' && property->token.text[1] == '-'))
      return 0;
   declaration->property = decls->property;
   declaration->first = values ? decls->first : RSUBTITLE_VTT_NO_NODE;
   declaration->last = values ? decls->last[important ? 2 : 0] : RSUBTITLE_VTT_NO_NODE;
   declaration->important = important;
   return 1;
}

int rsubtitle_vtt_css_declarations_step(rsubtitle_vtt_css_declarations_t *decls,
      rsubtitle_vtt_css_declaration_t *declaration)
{
   const rsubtitle_vtt_css_node_t *node;
   size_t index;
   int semicolon;
   if (!decls || !declaration || !decls->tree) return -1;
   index = decls->cursor;
   if (index == RSUBTITLE_VTT_NO_NODE)
      return decls->phase == VTT_CSS_DECL_VALUE
         ? vtt_css_declaration_finish(decls, declaration) : 2;
   node = rsubtitle_vtt_css_tree_node(decls->tree, index);
   if (!node) return -1;
   decls->cursor = node->next;
   semicolon = node->token.kind == RSUBTITLE_CSS_DELIM && node->token.delimiter == ';';
   if (semicolon)
   {
      if (decls->phase == VTT_CSS_DECL_VALUE)
         return vtt_css_declaration_finish(decls, declaration);
      decls->phase = VTT_CSS_DECL_START;
      return 0;
   }
   if (decls->phase == VTT_CSS_DECL_AT)
   {
      if (node->token.kind == RSUBTITLE_CSS_BLOCK && node->token.delimiter == '{')
         decls->phase = VTT_CSS_DECL_START;
      return 0;
   }
   if (decls->phase == VTT_CSS_DECL_BAD) return 0;
   if (decls->phase == VTT_CSS_DECL_START)
   {
      if (node->token.kind == RSUBTITLE_CSS_SPACE) return 0;
      if (node->token.kind != RSUBTITLE_CSS_IDENT)
      {
         decls->phase = node->token.kind == RSUBTITLE_CSS_AT ? VTT_CSS_DECL_AT : VTT_CSS_DECL_BAD;
         return 0;
      }
      decls->property = index;
      decls->first = decls->last[0] = decls->last[1] = decls->last[2] = RSUBTITLE_VTT_NO_NODE;
      decls->values = decls->curly = 0;
      decls->phase = VTT_CSS_DECL_COLON;
      return 0;
   }
   if (decls->phase == VTT_CSS_DECL_COLON)
   {
      if (node->token.kind == RSUBTITLE_CSS_SPACE) return 0;
      decls->phase = node->token.kind == RSUBTITLE_CSS_DELIM && node->token.delimiter == ':'
         ? VTT_CSS_DECL_VALUE : VTT_CSS_DECL_BAD;
      return 0;
   }
   if (node->token.kind == RSUBTITLE_CSS_SPACE) return 0;
   if (decls->first == RSUBTITLE_VTT_NO_NODE) decls->first = index;
   decls->last[2] = decls->last[1]; decls->last[1] = decls->last[0]; decls->last[0] = index;
   decls->values++;
   if (node->token.kind == RSUBTITLE_CSS_BLOCK && node->token.delimiter == '{') decls->curly++;
   return 0;
}

static unsigned vtt_selector_fold(unsigned c, unsigned insensitive)
{
   return insensitive && c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static int vtt_selector_space(unsigned c)
{
   return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

rsubtitle_vtt_tag_t *rsubtitle_vtt_tag_new(void)
{
   return (rsubtitle_vtt_tag_t*)calloc(1, sizeof(rsubtitle_vtt_tag_t));
}

void rsubtitle_vtt_tag_free(rsubtitle_vtt_tag_t *tag)
{
   if (!tag)
      return;
   free(tag->variants);
   free(tag);
}

int rsubtitle_vtt_tag_begin(rsubtitle_vtt_tag_t *tag,
      const char *text, size_t length)
{
   uint64_t *variants;
   size_t capacity;
   if (!tag)
      return 0;
   variants = tag->variants;
   capacity = tag->capacity;
   memset(tag, 0, sizeof(*tag));
   tag->variants = variants;
   tag->capacity = capacity;
   if ((!text && length) || length > 65536)
      return 0;
   tag->text   = text ? text : "";
   tag->length = length;
   tag->begun  = 1;
   tag->whole  = 1;
   tag->alpha  = tag->digit = 1;
   tag->hash   = 2166136261U;
   if (!length)
      tag->result = 2;
   return rsubtitle_vtt_alias_begin(&tag->alias, RSUBTITLE_ALIAS_TAG,
         tag->text, length);
}

static int vtt_tag_variant(rsubtitle_vtt_tag_t *tag)
{
   size_t capacity = 8;
   if (!tag->cleared)
   {
      while (capacity < (tag->length / 5 + 1) * 2)
         capacity *= 2;
      if (capacity != tag->capacity)
      {
         uint64_t *variants = (uint64_t*)malloc(capacity * sizeof(*variants));
         if (!variants)
            return -1;
         free(tag->variants);
         tag->variants = variants;
         tag->capacity = capacity;
      }
   }
   tag->probe   = tag->hash & (tag->capacity - 1);
   tag->hashing = 1;
   return 0;
}

static int vtt_tag_probe(rsubtitle_vtt_tag_t *tag)
{
   if (!tag->cleared)
   {
      tag->variants[tag->clearing++] = 0;
      if (tag->clearing == tag->capacity)
         tag->cleared = 1;
   }
   else if (tag->variants[tag->probe] == tag->key)
      return 2;
   else if (!tag->variants[tag->probe])
   {
      tag->variants[tag->probe] = tag->key;
      tag->hashing = 0;
      return 1;
   }
   else
      tag->probe = (tag->probe + 1) & (tag->capacity - 1);
   return 0;
}

static int vtt_tag_singleton(rsubtitle_vtt_tag_t *tag)
{
   unsigned c = (unsigned)tag->key;
   unsigned index;
   uint64_t bit;
   if (c == 'x')
      tag->grammar = VTT_TAG_PRIVATE;
   else
   {
      index = c >= 'a' ? c - 'a' + 10 : c - '0';
      bit = (uint64_t)1 << index;
      if (tag->singletons & bit)
         return 2;
      tag->singletons |= bit;
      tag->grammar = VTT_TAG_EXTENSION;
   }
   tag->need_value = 1;
   return 0;
}

static int vtt_tag_subtag(rsubtitle_vtt_tag_t *tag)
{
   size_t n = tag->count;
   if (tag->grammar == VTT_TAG_FIRST)
   {
      if (n == 1 && tag->key == 'x')
         return vtt_tag_singleton(tag);
      if (!tag->alpha || n < 2)
         return 2;
      tag->grammar = n <= 3 ? VTT_TAG_EXTLANG : VTT_TAG_SCRIPT;
      return 0;
   }
   if (tag->grammar == VTT_TAG_EXTLANG)
   {
      if (n == 3 && tag->alpha && tag->extlangs < 3)
      {
         tag->extlangs++;
         return 0;
      }
      tag->grammar = VTT_TAG_SCRIPT;
   }
   if (tag->grammar == VTT_TAG_SCRIPT)
   {
      tag->grammar = VTT_TAG_REGION;
      if (n == 4 && tag->alpha)
         return 0;
   }
   if (tag->grammar == VTT_TAG_REGION)
   {
      tag->grammar = VTT_TAG_VARIANT;
      if ((n == 2 && tag->alpha) || (n == 3 && tag->digit))
         return 0;
   }
   if (tag->grammar == VTT_TAG_VARIANT)
   {
      if (n >= 5 || (n == 4 && tag->first_digit))
         return vtt_tag_variant(tag);
      return n == 1 ? vtt_tag_singleton(tag) : 2;
   }
   if (tag->grammar == VTT_TAG_PRIVATE)
   {
      tag->need_value = 0;
      return 0;
   }
   if (n > 1)
      tag->need_value = 0;
   else if (!tag->need_value)
      return vtt_tag_singleton(tag);
   else
      return 2;
   return 0;
}

static void vtt_tag_reset_subtag(rsubtitle_vtt_tag_t *tag)
{
   tag->key         = 0;
   tag->count       = 0;
   tag->alpha       = tag->digit = 1;
   tag->first_digit = 0;
   tag->hash        = 2166136261U;
}

int rsubtitle_vtt_tag_step(rsubtitle_vtt_tag_t *tag)
{
   unsigned c, alpha, digit;
   int status;
   if (!tag || !tag->begun)
      return -1;
   if (tag->result)
      return tag->result;
   if (tag->whole)
   {
      status = rsubtitle_vtt_alias_step(&tag->alias);
      if (status == 1)
         tag->result = 1;
      else if (status == 2)
         tag->whole = 0;
      return tag->result;
   }
   if (tag->hashing)
   {
      status = vtt_tag_probe(tag);
      if (status == 2)
         tag->result = 2;
      else if (status == 1)
         vtt_tag_reset_subtag(tag);
      return tag->result;
   }
   if (tag->ended)
   {
      tag->result = tag->need_value ? 2 : 1;
      return tag->result;
   }
   c = tag->position < tag->length ? (unsigned char)tag->text[tag->position] : 0;
   if (tag->position == tag->length || c == '-')
   {
      if (!tag->count)
         tag->result = 2;
      else
      {
         tag->ended = tag->position == tag->length;
         tag->result = vtt_tag_subtag(tag);
         if (!tag->hashing)
            vtt_tag_reset_subtag(tag);
         tag->position++;
      }
      return tag->result;
   }
   c = vtt_selector_fold(c, 1);
   alpha = c >= 'a' && c <= 'z';
   digit = c >= '0' && c <= '9';
   if ((!alpha && !digit) || tag->count == 8)
      tag->result = 2;
   else
   {
      tag->alpha &= alpha;
      tag->digit &= digit;
      if (!tag->count)
         tag->first_digit = digit;
      tag->count++;
      tag->position++;
      tag->key = (tag->key << 8) | c;
      tag->hash = (tag->hash ^ c) * 16777619U;
   }
   return tag->result;
}

rsubtitle_vtt_normalize_t *rsubtitle_vtt_normalize_new(void)
{
   rsubtitle_vtt_normalize_t *normal = (rsubtitle_vtt_normalize_t*)calloc(1, sizeof(*normal));
   if (!normal)
      return NULL;
   normal->grammar = rsubtitle_vtt_tag_new();
   if (!normal->grammar)
   {
      free(normal);
      return NULL;
   }
   return normal;
}

void rsubtitle_vtt_normalize_free(rsubtitle_vtt_normalize_t *normal)
{
   if (!normal)
      return;
   rsubtitle_vtt_tag_free(normal->grammar);
   free(normal->output);
   free(normal);
}

int rsubtitle_vtt_normalize_begin(rsubtitle_vtt_normalize_t *normal,
      const char *text, size_t length, unsigned flags)
{
   rsubtitle_vtt_tag_t *grammar;
   char *output;
   size_t capacity;
   if (!normal)
      return 0;
   grammar  = normal->grammar;
   output   = normal->output;
   capacity = normal->capacity;
   memset(normal, 0, sizeof(*normal));
   normal->grammar  = grammar;
   normal->output   = output;
   normal->capacity = capacity;
   if ((!text && length) || length > 65536 || flags > 3)
      return 0;
   normal->original = normal->text = text ? text : "";
   normal->original_length = normal->length = length;
   normal->extlang = !!(flags & RSUBTITLE_NORMALIZE_EXTLANG);
   normal->range = !!(flags & RSUBTITLE_NORMALIZE_RANGE);
   normal->begun = 1;
   if (normal->range)
      rsubtitle_vtt_language_begin(&normal->validation, normal->text, length, "", 0);
   return rsubtitle_vtt_tag_begin(grammar, text, length);
}

static int vtt_normal_next(rsubtitle_vtt_normalize_t *normal)
{
   size_t end = normal->position;
   if (normal->token_ready)
      return 1;
   if (end == normal->length)
      return 0;
   normal->token_start = end;
   while (end < normal->length && normal->text[end] != '-')
      end++;
   normal->token_length = end - normal->position;
   normal->position = end + (end < normal->length);
   normal->token_ready = 1;
   if (normal->range && normal->token_start && normal->token_length == 1
         && normal->text[normal->token_start] == '*')
   {
      normal->token_ready = 0;
      return 2;
   }
   return 1;
}

static unsigned vtt_normal_letters(const char *text, size_t length)
{
   size_t i;
   for (i = 0; i < length; i++)
   {
      unsigned c = vtt_selector_fold((unsigned char)text[i], 1);
      if (c < 'a' || c > 'z')
         return 0;
   }
   return 1;
}

static unsigned vtt_normal_equal(const char *a, size_t an, const char *b, size_t bn)
{
   size_t i;
   if (an != bn)
      return 0;
   for (i = 0; i < an; i++)
      if (vtt_selector_fold((unsigned char)a[i], 1)
            != vtt_selector_fold((unsigned char)b[i], 1))
         return 0;
   return 1;
}

static void vtt_normal_emit(rsubtitle_vtt_normalize_t *normal,
      const char *text, size_t length)
{
   normal->emit = text;
   normal->emit_length = length;
   normal->emit_position = 0;
   normal->emit_dash = normal->output_position != 0;
   normal->emit_active = 1;
}

static int vtt_normal_change(rsubtitle_vtt_normalize_t *normal)
{
   size_t capacity = normal->original_length * 2 + 129;
   if (capacity > 65537)
      capacity = 65537;
   if (normal->capacity < capacity)
   {
      char *output = (char*)malloc(capacity);
      if (!output)
         return -1;
      free(normal->output);
      normal->output = output;
      normal->capacity = capacity;
   }
   normal->changed = normal->copy_active = 1;
   normal->copying = 0;
   return 0;
}

static int vtt_normal_write(rsubtitle_vtt_normalize_t *normal)
{
   unsigned c;
   if (!normal->emit_dash && normal->emit_position == normal->emit_length)
   {
      normal->emit_active = 0;
      return 0;
   }
   if (normal->output_position == 65536)
      return -1;
   c = normal->emit_dash ? '-' : (unsigned char)normal->emit[normal->emit_position];
   if (!normal->changed && (normal->output_position == normal->original_length
         || vtt_selector_fold(c, 1) != vtt_selector_fold(
            (unsigned char)normal->original[normal->output_position], 1)))
      return vtt_normal_change(normal);
   if (normal->changed)
   {
      if (normal->output_position + 1 >= normal->capacity)
         return -1;
      normal->output[normal->output_position] = (char)c;
   }
   normal->output_position++;
   if (normal->emit_dash)
      normal->emit_dash = 0;
   else
      normal->emit_position++;
   return 0;
}

static unsigned vtt_normal_group(unsigned c)
{
   c = vtt_selector_fold(c, 1);
   return c == 'x' ? 36 : c >= 'a' ? c - 'a' + 10 : c - '0';
}

static void vtt_normal_group_begin(rsubtitle_vtt_normalize_t *normal)
{
   unsigned group = vtt_normal_group((unsigned char)normal->text[normal->token_start]);
   if (normal->range && normal->groups[group].text)
   {
      vtt_normal_emit(normal, normal->tail,
            normal->length - (size_t)(normal->tail - normal->text));
      normal->phase = VTT_NORMAL_FINISH;
      return;
   }
   normal->group = group;
   normal->groups[normal->group].text = normal->text + normal->token_start;
   normal->group_payload = 0;
   normal->token_ready = 0;
}

static int vtt_normal_validate_step(rsubtitle_vtt_normalize_t *normal)
{
   int status;
   if (normal->range)
   {
      status = rsubtitle_vtt_language_step(&normal->validation);
      if (status == -1)
         status = 2;
      else
         status = normal->validation.phase == 2 ? 1 : 0;
   }
   else
      status = rsubtitle_vtt_tag_step(normal->grammar);
   if (status == 1)
   {
      normal->grammar->cleared = 0;
      normal->grammar->clearing = 0;
      if (!normal->length)
         normal->result = 1;
      else if (normal->range)
         normal->phase = VTT_NORMAL_RANGE_KEY;
      else
      {
         rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_TAG,
               normal->text, normal->length);
         normal->phase = VTT_NORMAL_WHOLE;
      }
   }
   else if (status)
      normal->result = status;
   return normal->result;
}

static int vtt_normal_range_key_step(rsubtitle_vtt_normalize_t *normal)
{
   int status = vtt_normal_next(normal);
   if (status == 2)
      return 0;
   if (status == 1 && normal->key_length + !!normal->key_length + normal->token_length <= 64)
   {
      if (normal->key_length)
         normal->range_key[normal->key_length++] = '-';
      memcpy(normal->range_key + normal->key_length,
            normal->text + normal->token_start, normal->token_length);
      normal->key_length += (unsigned)normal->token_length;
      normal->token_ready = 0;
      return 0;
   }
   rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_TAG,
         normal->range_key, status ? 0 : normal->key_length);
   normal->position = normal->token_ready = 0;
   normal->phase = VTT_NORMAL_WHOLE;
   return 0;
}

static int vtt_normal_primary_step(rsubtitle_vtt_normalize_t *normal)
{
   rsubtitle_vtt_alias_value_t value;
   struct vtt_language_span *primary;
   const char *text;
   int status;
   switch (normal->phase)
   {
      case VTT_NORMAL_WHOLE:
         status = rsubtitle_vtt_alias_step(&normal->alias);
         if (!status)
            break;
         if (rsubtitle_vtt_alias_result(&normal->alias, &value))
         {
            if (!value.preferred_length)
            {
               normal->output_position = normal->original_length;
               normal->result = 1;
               break;
            }
            normal->text = value.preferred;
            normal->length = value.preferred_length;
         }
         normal->grammar->length = normal->length;
         normal->phase = VTT_NORMAL_PRIMARY;
         break;
      case VTT_NORMAL_PRIMARY:
         vtt_normal_next(normal);
         text = normal->text + normal->token_start;
         if (normal->token_length == 1 && vtt_selector_fold((unsigned char)*text, 1) == 'x')
         {
            vtt_normal_emit(normal, normal->text, normal->length);
            normal->phase = VTT_NORMAL_FINISH;
            break;
         }
         normal->head[1].text = text;
         normal->head[1].length = normal->token_length;
         normal->first_wildcard = normal->token_length == 1 && *text == '*';
         normal->primary_target = 1;
         rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_LANGUAGE,
               text, normal->token_length);
         normal->subtag = normal->token_length <= 3 ? VTT_TAG_EXTLANG : VTT_TAG_SCRIPT;
         normal->token_ready = 0;
         normal->phase = VTT_NORMAL_PRIMARY_ALIAS;
         break;
      case VTT_NORMAL_PRIMARY_ALIAS:
         primary = &normal->head[normal->primary_target];
         status = rsubtitle_vtt_alias_step(&normal->alias);
         if (!status)
            break;
         if (rsubtitle_vtt_alias_result(&normal->alias, &value) && value.preferred_length
               && !vtt_normal_equal(primary->text, primary->length,
                  value.preferred, value.preferred_length))
         {
            primary->text = value.preferred;
            primary->length = value.preferred_length;
            if (++normal->alias_hops > sizeof(vtt_language_aliases) / sizeof(vtt_language_aliases[0]))
               normal->result = -1;
            else
               rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_LANGUAGE,
                     value.preferred, value.preferred_length);
            break;
         }
         normal->alias_hops = 0;
         normal->primary_target = 1;
         normal->phase = VTT_NORMAL_EXTLANG;
         break;
      default:
         break;
   }
   return normal->result;
}

static int vtt_normal_head_step(rsubtitle_vtt_normalize_t *normal)
{
   rsubtitle_vtt_alias_value_t value;
   int status;
   switch (normal->phase)
   {
      case VTT_NORMAL_EXTLANG:
         status = vtt_normal_next(normal);
         if (status == 2)
            break;
         if (normal->subtag == VTT_TAG_EXTLANG && normal->extlangs < 3
               && status && normal->token_length == 3
               && vtt_normal_letters(normal->text + normal->token_start, 3))
         {
            rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_EXTLANG,
                  normal->text + normal->token_start, 3);
            normal->phase = VTT_NORMAL_EXTLANG_ALIAS;
         }
         else
         {
            normal->subtag = VTT_TAG_SCRIPT;
            if (normal->extlang)
            {
               rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_EXTLANG,
                     normal->head[1].text, normal->head[1].length);
               normal->phase = VTT_NORMAL_PREFIX_ALIAS;
            }
            else
               normal->phase = VTT_NORMAL_HEAD;
         }
         break;
      case VTT_NORMAL_EXTLANG_ALIAS:
         status = rsubtitle_vtt_alias_step(&normal->alias);
         if (!status)
            break;
         if (rsubtitle_vtt_alias_result(&normal->alias, &value) && value.preferred_length)
         {
            normal->primary_target = !normal->first_wildcard && !normal->extlangs
               && vtt_normal_equal(normal->head[1].text, normal->head[1].length,
                  value.extlang_prefix, value.extlang_prefix_length)
               ? 1 : 2 + normal->unknown++;
            normal->head[normal->primary_target].text = value.preferred;
            normal->head[normal->primary_target].length = value.preferred_length;
         }
         else
         {
            normal->head[2 + normal->unknown].text = normal->text + normal->token_start;
            normal->head[2 + normal->unknown++].length = normal->token_length;
         }
         normal->extlangs++;
         normal->token_ready = 0;
         rsubtitle_vtt_alias_begin(&normal->alias, RSUBTITLE_ALIAS_LANGUAGE,
               normal->head[normal->primary_target].text,
               normal->head[normal->primary_target].length);
         normal->phase = VTT_NORMAL_PRIMARY_ALIAS;
         break;
      case VTT_NORMAL_PREFIX_ALIAS:
         status = rsubtitle_vtt_alias_step(&normal->alias);
         if (!status)
            break;
         if (rsubtitle_vtt_alias_result(&normal->alias, &value))
         {
            normal->head[0].text = value.extlang_prefix;
            normal->head[0].length = value.extlang_prefix_length;
         }
         normal->phase = VTT_NORMAL_HEAD;
         break;
      case VTT_NORMAL_HEAD:
         if (normal->head_index < 2 + normal->unknown)
         {
            struct vtt_language_span *span = &normal->head[normal->head_index++];
            if (span->length)
               vtt_normal_emit(normal, span->text, span->length);
         }
         else
            normal->phase = VTT_NORMAL_SUBTAG;
         break;
      default:
         break;
   }
   return normal->result;
}

static int vtt_normal_subtag_step(rsubtitle_vtt_normalize_t *normal)
{
   const char *text;
   size_t length;
   int status;
   switch (normal->phase)
   {
      case VTT_NORMAL_SUBTAG:
         status = vtt_normal_next(normal);
         if (status == 2)
            break;
         if (!status)
         {
            normal->phase = VTT_NORMAL_FINISH;
            break;
         }
         text = normal->text + normal->token_start;
         length = normal->token_length;
         normal->kind = RSUBTITLE_ALIAS_VARIANT;
         if (normal->subtag == VTT_TAG_SCRIPT)
         {
            normal->subtag = VTT_TAG_REGION;
            if (length == 4 && vtt_normal_letters(text, length))
               normal->kind = RSUBTITLE_ALIAS_SCRIPT;
         }
         if (normal->kind == RSUBTITLE_ALIAS_VARIANT && normal->subtag == VTT_TAG_REGION)
         {
            normal->subtag = VTT_TAG_VARIANT;
            if ((length == 2 && vtt_normal_letters(text, length)) || length == 3)
               normal->kind = RSUBTITLE_ALIAS_REGION;
         }
         if (normal->range && length == 3 && vtt_normal_letters(text, length))
            normal->kind = RSUBTITLE_ALIAS_EXTLANG;
         if (length == 1)
         {
            normal->tail = text;
            normal->phase = VTT_NORMAL_GROUP_SCAN;
            vtt_normal_group_begin(normal);
            break;
         }
         normal->pending.text = text;
         normal->pending.length = length;
         rsubtitle_vtt_alias_begin(&normal->alias, normal->kind, text, length);
         normal->phase = VTT_NORMAL_SUBTAG_ALIAS;
         break;
      default:
         break;
   }
   return normal->result;
}

static int vtt_normal_alias_step(rsubtitle_vtt_normalize_t *normal)
{
   rsubtitle_vtt_alias_value_t value;
   int status;
   switch (normal->phase)
   {
      case VTT_NORMAL_SUBTAG_ALIAS:
         status = rsubtitle_vtt_alias_step(&normal->alias);
         if (!status)
            break;
         if (normal->kind == RSUBTITLE_ALIAS_EXTLANG
               && rsubtitle_vtt_alias_result(&normal->alias, &value) && value.preferred_length)
         {
            normal->pending.text = value.preferred;
            normal->pending.length = value.preferred_length;
            normal->kind = RSUBTITLE_ALIAS_LANGUAGE;
            rsubtitle_vtt_alias_begin(&normal->alias, normal->kind,
                  value.preferred, value.preferred_length);
            break;
         }
         if (rsubtitle_vtt_alias_result(&normal->alias, &value) && value.preferred_length
               && !vtt_normal_equal(normal->pending.text, normal->pending.length,
                  value.preferred, value.preferred_length))
         {
            normal->pending.text = value.preferred;
            normal->pending.length = value.preferred_length;
            if (++normal->alias_hops > sizeof(vtt_language_aliases) / sizeof(vtt_language_aliases[0]))
               normal->result = -1;
            else
               rsubtitle_vtt_alias_begin(&normal->alias, normal->kind,
                     value.preferred, value.preferred_length);
            break;
         }
         normal->alias_hops = 0;
         normal->token_ready = 0;
         vtt_normal_emit(normal, normal->pending.text, normal->pending.length);
         normal->phase = VTT_NORMAL_SUBTAG;
         break;
      default:
         break;
   }
   return normal->result;
}

static int vtt_normal_group_step(rsubtitle_vtt_normalize_t *normal)
{
   int status;
   switch (normal->phase)
   {
      case VTT_NORMAL_GROUP_SCAN:
         status = normal->group == 36 ? 0 : vtt_normal_next(normal);
         if (status == 2)
            break;
         if (normal->group != 36 && normal->range && !normal->group_payload
               && (!status || normal->token_length == 1))
         {
            vtt_normal_emit(normal, normal->tail,
                  normal->length - (size_t)(normal->tail - normal->text));
            normal->phase = VTT_NORMAL_FINISH;
         }
         else if (normal->group == 36 || !status)
         {
            normal->groups[normal->group].length = normal->length
               - (size_t)(normal->groups[normal->group].text - normal->text);
            normal->phase = VTT_NORMAL_GROUP_EMIT;
         }
         else if (normal->token_length == 1)
         {
            normal->groups[normal->group].length = normal->token_start - 1
               - (size_t)(normal->groups[normal->group].text - normal->text);
            vtt_normal_group_begin(normal);
         }
         else
         {
            normal->group_payload = 1;
            normal->token_ready = 0;
         }
         break;
      case VTT_NORMAL_GROUP_EMIT:
         if (normal->group_index < 37)
         {
            struct vtt_language_span *span = &normal->groups[normal->group_index++];
            if (span->length)
               vtt_normal_emit(normal, span->text, span->length);
         }
         else
            normal->phase = VTT_NORMAL_FINISH;
         break;
      default:
         break;
   }
   return normal->result;
}

int rsubtitle_vtt_normalize_step(rsubtitle_vtt_normalize_t *normal)
{
   if (!normal || !normal->begun)
      return -1;
   if (normal->result)
      return normal->result;
   if (normal->copy_active)
   {
      if (normal->copying < normal->output_position)
      {
         normal->output[normal->copying] = normal->original[normal->copying];
         normal->copying++;
      }
      else
         normal->copy_active = 0;
      return 0;
   }
   if (normal->emit_active)
   {
      normal->result = vtt_normal_write(normal);
      return normal->result;
   }
   switch (normal->phase)
   {
      case VTT_NORMAL_VALIDATE:
         return vtt_normal_validate_step(normal);
      case VTT_NORMAL_RANGE_KEY:
         return vtt_normal_range_key_step(normal);
      case VTT_NORMAL_WHOLE:
      case VTT_NORMAL_PRIMARY:
      case VTT_NORMAL_PRIMARY_ALIAS:
         return vtt_normal_primary_step(normal);
      case VTT_NORMAL_EXTLANG:
      case VTT_NORMAL_EXTLANG_ALIAS:
      case VTT_NORMAL_PREFIX_ALIAS:
      case VTT_NORMAL_HEAD:
         return vtt_normal_head_step(normal);
      case VTT_NORMAL_SUBTAG:
         return vtt_normal_subtag_step(normal);
      case VTT_NORMAL_SUBTAG_ALIAS:
         return vtt_normal_alias_step(normal);
      case VTT_NORMAL_GROUP_SCAN:
      case VTT_NORMAL_GROUP_EMIT:
         return vtt_normal_group_step(normal);
      case VTT_NORMAL_FINISH:
         if (!normal->changed && normal->output_position != normal->original_length)
            normal->result = vtt_normal_change(normal);
         else
         {
            if (normal->changed)
               normal->output[normal->output_position] = 0;
            normal->result = 1;
         }
         break;
   }
   return normal->result;
}

const char *rsubtitle_vtt_normalize_result(
      const rsubtitle_vtt_normalize_t *normal, size_t *length)
{
   if (length)
      *length = 0;
   if (!normal || normal->result != 1)
      return NULL;
   if (length)
      *length = normal->output_position;
   return normal->changed ? normal->output : normal->original;
}

int rsubtitle_vtt_normalize_take(rsubtitle_vtt_normalize_t *normal,
      rsubtitle_vtt_language_key_t *key)
{
   if (!key)
      return 0;
   memset(key, 0, sizeof(*key));
   if (!normal || normal->result != 1)
      return 0;
   key->text = normal->changed ? normal->output : normal->original;
   key->length = normal->output_position;
   if (normal->changed)
   {
      key->owned = normal->output;
      normal->output = NULL;
      normal->capacity = 0;
   }
   normal->begun = normal->result = 0;
   return 1;
}

int rsubtitle_vtt_alias_begin(rsubtitle_vtt_alias_lookup_t *lookup,
      enum rsubtitle_vtt_alias_kind kind, const char *key, size_t length)
{
   if (!lookup)
      return 0;
   memset(lookup, 0, sizeof(*lookup));
   if ((unsigned)kind > RSUBTITLE_ALIAS_TAG || (!key && length))
      return 0;
   lookup->key    = key ? key : "";
   lookup->length = length;
   lookup->kind   = kind;
   lookup->upper  = sizeof(vtt_language_aliases) / sizeof(vtt_language_aliases[0]);
   lookup->begun  = 1;
   if (!length || length > 64)
      lookup->result = 2;
   return 1;
}

int rsubtitle_vtt_alias_step(rsubtitle_vtt_alias_lookup_t *lookup)
{
   const struct vtt_language_alias *row;
   unsigned a, b;
   if (!lookup || !lookup->begun)
      return -1;
   if (lookup->result)
      return lookup->result;
   if (!lookup->comparing)
   {
      if (lookup->lower == lookup->upper)
      {
         lookup->result = 2;
         return 2;
      }
      lookup->middle = lookup->lower + (lookup->upper - lookup->lower) / 2;
      row = &vtt_language_aliases[lookup->middle];
      if (row->kind < (unsigned)lookup->kind)
         lookup->lower = lookup->middle + 1;
      else if (row->kind > (unsigned)lookup->kind)
         lookup->upper = lookup->middle;
      else
      {
         lookup->position = 0;
         lookup->comparing = 1;
      }
      return 0;
   }
   row = &vtt_language_aliases[lookup->middle];
   a = (unsigned char)vtt_language_strings[row->key + lookup->position];
   b = lookup->position < lookup->length
      ? vtt_selector_fold((unsigned char)lookup->key[lookup->position], 1) : 0;
   if (!b && lookup->position < lookup->length)
      lookup->result = 2;
   else if (a < b)
   {
      lookup->lower = lookup->middle + 1;
      lookup->comparing = 0;
   }
   else if (a > b)
   {
      lookup->upper = lookup->middle;
      lookup->comparing = 0;
   }
   else if (!a)
      lookup->result = 1;
   else
      lookup->position++;
   return lookup->result;
}

int rsubtitle_vtt_alias_result(const rsubtitle_vtt_alias_lookup_t *lookup,
      rsubtitle_vtt_alias_value_t *value)
{
   const struct vtt_language_alias *row;
   if (!value)
      return 0;
   memset(value, 0, sizeof(*value));
   if (!lookup || !lookup->begun || lookup->result != 1)
      return 0;
   row = &vtt_language_aliases[lookup->middle];
   value->preferred = vtt_language_strings + row->preferred;
   value->preferred_length = strlen(value->preferred);
   value->extlang_prefix = vtt_language_strings + row->extlang_prefix;
   value->extlang_prefix_length = strlen(value->extlang_prefix);
   return 1;
}

int rsubtitle_vtt_language_begin(rsubtitle_vtt_language_match_t *match,
      const char *range, size_t range_length, const char *tag, size_t tag_length)
{
   if (!match || (!range && range_length) || (!tag && tag_length)
         || range_length > 65536 || tag_length > 65536)
      return 0;
   memset(match, 0, sizeof(*match));
   match->range        = range ? range : "";
   match->tag          = tag ? tag : "";
   match->range_length = range_length;
   match->tag_length   = tag_length;
   match->first        = 1;
   return 1;
}

int rsubtitle_vtt_language_step(rsubtitle_vtt_language_match_t *match)
{
   const char *text;
   size_t length, r, t, i;
   unsigned c, equal;
   if (!match || !match->range || !match->tag)
      return -1;
   if (match->result)
      return match->result;
   if (match->phase < 2)
   {
      text   = match->phase ? match->tag : match->range;
      length = match->phase ? match->tag_length : match->range_length;
      if (match->position == length)
      {
         if (length && !match->subtag_length)
            match->result = -1;
         else
         {
            match->phase++;
            match->position = match->subtag_length = 0;
            match->first = 1;
            match->wildcard = 0;
         }
         return match->result;
      }
      c = (unsigned char)text[match->position++];
      if (c == '-')
      {
         if (!match->subtag_length)
            match->result = -1;
         match->subtag_length = 0;
         match->wildcard = 0;
         match->first = 0;
      }
      else if (!match->phase && c == '*' && !match->subtag_length)
      {
         match->subtag_length = 1;
         match->wildcard = 1;
      }
      else
      {
         c = vtt_selector_fold(c, 1);
         if (match->wildcard || ++match->subtag_length > 8
               || !((c >= 'a' && c <= 'z')
                  || (!match->first && c >= '0' && c <= '9')))
            match->result = -1;
      }
      return match->result;
   }
   if (!match->range_length)
      match->result = match->tag_length ? 2 : 1;
   else if (match->range_position == match->range_length)
      match->result = 1;
   else if (!match->tag_length)
      match->result = 2;
   if (match->result)
      return match->result;
   r = match->range_position;
   while (r < match->range_length && match->range[r] != '-')
      r++;
   if (!match->first && match->range[match->range_position] == '*')
   {
      match->range_position = r + (r < match->range_length);
      return 0;
   }
   if (match->tag_position == match->tag_length)
   {
      match->result = 2;
      return 2;
   }
   t = match->tag_position;
   while (t < match->tag_length && match->tag[t] != '-')
      t++;
   length = r - match->range_position;
   equal  = length == t - match->tag_position;
   for (i = 0; equal && i < length; i++)
      equal = vtt_selector_fold((unsigned char)match->range[match->range_position + i], 1)
         == vtt_selector_fold((unsigned char)match->tag[match->tag_position + i], 1);
   if (equal || match->range[match->range_position] == '*')
      match->range_position = r + (r < match->range_length);
   else if (match->first || t - match->tag_position == 1)
      match->result = 2;
   match->tag_position = t + (t < match->tag_length);
   match->first = 0;
   return match->result;
}

rsubtitle_vtt_selector_pattern_t *rsubtitle_vtt_selector_pattern_new(void)
{
   return (rsubtitle_vtt_selector_pattern_t*)calloc(1, sizeof(rsubtitle_vtt_selector_pattern_t));
}

void rsubtitle_vtt_selector_pattern_free(rsubtitle_vtt_selector_pattern_t *pattern)
{
   if (!pattern) return;
   free(pattern->prefix); free(pattern);
}

int rsubtitle_vtt_selector_pattern_begin(rsubtitle_vtt_selector_pattern_t *pattern,
      const char *value, size_t length, enum rsubtitle_vtt_selector_operator op,
      unsigned insensitive)
{
   if (!pattern || (!value && length) || length > 65536 || insensitive > 1
         || op < RSUBTITLE_SELECTOR_PRESENT || op > RSUBTITLE_SELECTOR_SUBSTRING)
      return 0;
   pattern->ready = pattern->begun = 0;
   if ((op == RSUBTITLE_SELECTOR_WORD || op == RSUBTITLE_SELECTOR_SUBSTRING)
         && length > pattern->capacity)
   {
      uint32_t *prefix = (uint32_t*)realloc(pattern->prefix, length * sizeof(*prefix));
      if (!prefix) return 0;
      pattern->prefix = prefix; pattern->capacity = length;
   }
   pattern->value = value; pattern->length = length; pattern->op = op;
   pattern->position = pattern->matched = 0;
   pattern->insensitive = insensitive; pattern->space = 0; pattern->begun = 1;
   return 1;
}

int rsubtitle_vtt_selector_pattern_step(rsubtitle_vtt_selector_pattern_t *pattern)
{
   unsigned c;
   if (!pattern || !pattern->begun) return -1;
   if (pattern->ready) return 1;
   if (pattern->position == pattern->length) { pattern->ready = 1; return 1; }
   c = (unsigned char)pattern->value[pattern->position];
   if (pattern->op != RSUBTITLE_SELECTOR_WORD && pattern->op != RSUBTITLE_SELECTOR_SUBSTRING)
   {
      pattern->position++;
      return 0;
   }
   if (vtt_selector_space(c)) pattern->space = 1;
   if (pattern->position && vtt_selector_fold(c, pattern->insensitive)
         == vtt_selector_fold((unsigned char)pattern->value[pattern->matched], pattern->insensitive))
      pattern->matched++;
   else if (pattern->matched)
   {
      pattern->matched = pattern->prefix[pattern->matched - 1];
      return 0;
   }
   pattern->prefix[pattern->position++] = (uint32_t)pattern->matched;
   return 0;
}

int rsubtitle_vtt_selector_match_begin(rsubtitle_vtt_selector_match_t *match,
      const rsubtitle_vtt_selector_pattern_t *pattern, const char *value, size_t length)
{
   if (!match || !pattern || !pattern->ready || (!value && length)) return 0;
   memset(match, 0, sizeof(*match));
   match->pattern = pattern; match->value = value; match->length = length;
   if (pattern->op == RSUBTITLE_SELECTOR_PRESENT) match->result = 1;
   else if (pattern->length > length) match->result = 2;
   else if (pattern->op == RSUBTITLE_SELECTOR_WORD || pattern->op == RSUBTITLE_SELECTOR_SUBSTRING)
   {
      if (!pattern->length || (pattern->op == RSUBTITLE_SELECTOR_WORD && pattern->space))
         match->result = 2;
   }
   else if ((pattern->op == RSUBTITLE_SELECTOR_PREFIX || pattern->op == RSUBTITLE_SELECTOR_SUFFIX)
         && !pattern->length) match->result = 2;
   else if (pattern->op == RSUBTITLE_SELECTOR_EXACT && pattern->length != length)
      match->result = 2;
   else if (pattern->op == RSUBTITLE_SELECTOR_DASH && pattern->length != length
         && value[pattern->length] != '-') match->result = 2;
   return 1;
}

int rsubtitle_vtt_selector_match_step(rsubtitle_vtt_selector_match_t *match)
{
   const rsubtitle_vtt_selector_pattern_t *pattern;
   size_t offset;
   unsigned c;
   if (!match || !(pattern = match->pattern) || !pattern->ready) return -1;
   if (match->result) return (int)match->result;
   if (pattern->op != RSUBTITLE_SELECTOR_WORD && pattern->op != RSUBTITLE_SELECTOR_SUBSTRING)
   {
      if (match->position == pattern->length) { match->result = 1; return 1; }
      offset = pattern->op == RSUBTITLE_SELECTOR_SUFFIX ? match->length - pattern->length : 0;
      c = vtt_selector_fold((unsigned char)match->value[offset + match->position], pattern->insensitive);
      if (c != vtt_selector_fold((unsigned char)pattern->value[match->position], pattern->insensitive))
         match->result = 2;
      else match->position++;
      return (int)match->result;
   }
   if (match->position == match->length) { match->result = 2; return 2; }
   c = vtt_selector_fold((unsigned char)match->value[match->position], pattern->insensitive);
   if (c == vtt_selector_fold((unsigned char)pattern->value[match->matched], pattern->insensitive))
      match->matched++;
   else if (match->matched)
   {
      match->matched = pattern->prefix[match->matched - 1];
      return 0;
   }
   match->position++;
   if (match->matched == pattern->length)
   {
      offset = match->position - pattern->length;
      if (pattern->op == RSUBTITLE_SELECTOR_SUBSTRING
            || ((!offset || vtt_selector_space((unsigned char)match->value[offset - 1]))
               && (match->position == match->length
                  || vtt_selector_space((unsigned char)match->value[match->position]))))
         match->result = 1;
      else match->matched = pattern->prefix[match->matched - 1];
   }
   return (int)match->result;
}

int rsubtitle_vtt_selector_subject_begin(rsubtitle_vtt_selector_subject_t *subject,
      const rsubtitle_vtt_selector_pattern_t *pattern, const rsubtitle_srt_t *track,
      size_t cue, size_t index, enum rsubtitle_vtt_selector_kind kind, int64_t position_us)
{
   static const char *names[] = { "", "", "c", "b", "i", "u", "ruby", "rt", "v", "lang", "" };
   const rsubtitle_vtt_node_t *node = rsubtitle_vtt_node(track, cue, index);
   const char *value = NULL;
   size_t length = 0;
   if (!subject || !node || kind < RSUBTITLE_SELECTOR_TYPE || kind > RSUBTITLE_SELECTOR_FUTURE)
      return 0;
   if (kind <= RSUBTITLE_SELECTOR_LANGUAGE && (!pattern || !pattern->ready)) return 0;
   if (kind <= RSUBTITLE_SELECTOR_CLASS && (pattern->op != RSUBTITLE_SELECTOR_EXACT || pattern->insensitive))
      return 0;
   memset(subject, 0, sizeof(*subject));
   subject->track = track; subject->cue = cue; subject->node = index;
   subject->kind = kind; subject->pattern = pattern;
   if (node->kind == RSUBTITLE_VTT_TEXT || node->kind == RSUBTITLE_VTT_TIMESTAMP)
      subject->result = 2;
   else if (kind == RSUBTITLE_SELECTOR_UNIVERSAL) subject->result = 1;
   else if (kind == RSUBTITLE_SELECTOR_ROOT) subject->result = node->kind == RSUBTITLE_VTT_ROOT ? 1 : 2;
   else if (kind == RSUBTITLE_SELECTOR_PAST || kind == RSUBTITLE_SELECTOR_FUTURE)
   {
      unsigned state = kind == RSUBTITLE_SELECTOR_PAST ? RSUBTITLE_VTT_NODE_PAST : RSUBTITLE_VTT_NODE_FUTURE;
      subject->result = rsubtitle_vtt_node_state(track, cue, index, position_us) & state ? 1 : 2;
   }
   else if (kind == RSUBTITLE_SELECTOR_TYPE)
   {
      if (node->kind == RSUBTITLE_VTT_ROOT) subject->result = 2;
      else { value = names[node->kind]; length = strlen(value); }
   }
   else if (kind == RSUBTITLE_SELECTOR_ID)
   {
      if (node->kind != RSUBTITLE_VTT_ROOT) subject->result = 2;
      else subject->phase = 1;
   }
   else if (kind == RSUBTITLE_SELECTOR_CLASS) subject->phase = 2;
   else if ((kind == RSUBTITLE_SELECTOR_VOICE && node->kind == RSUBTITLE_VTT_VOICE)
         || (kind == RSUBTITLE_SELECTOR_LANGUAGE && node->kind == RSUBTITLE_VTT_LANGUAGE))
   {
      value = node->value; length = node->value_length;
   }
   else subject->result = 2;
   if (!subject->result && !subject->phase)
      return rsubtitle_vtt_selector_match_begin(&subject->match, pattern, value, length);
   return 1;
}

int rsubtitle_vtt_selector_subject_step(rsubtitle_vtt_selector_subject_t *subject)
{
   const char *value;
   size_t length;
   int status;
   if (!subject || !subject->track) return -1;
   if (subject->result) return (int)subject->result;
   if (subject->phase == 1)
   {
      const rsubtitle_vtt_cue_t *cue = rsubtitle_vtt_cue_info(subject->track, subject->cue);
      if (!cue->identifier || !*cue->identifier) { subject->result = 2; return 2; }
      if (cue->identifier[subject->length]) { subject->length++; return 0; }
      if (!rsubtitle_vtt_selector_match_begin(&subject->match, subject->pattern, cue->identifier, subject->length))
         return -1;
      subject->phase = 0;
      return 0;
   }
   if (subject->phase == 2)
   {
      value = rsubtitle_vtt_node_class(subject->track, subject->cue, subject->node,
            subject->class_index++, &length);
      if (!value) { subject->result = 2; return 2; }
      if (!rsubtitle_vtt_selector_match_begin(&subject->match, subject->pattern, value, length)) return -1;
      subject->phase = 3;
      return 0;
   }
   status = rsubtitle_vtt_selector_match_step(&subject->match);
   if (status == 2 && subject->phase == 3) { subject->phase = 2; return 0; }
   if (status > 0) subject->result = (unsigned)status;
   return status;
}

#define VTT_TEXT_LIMIT 262144u
#define VTT_TEXT_CHUNK 256u
#define VTT_POOL_CHUNK 65536u
#define VTT_LANGUAGE_BUCKETS 4096u

#define VTT_REGION_LIMIT 65536u
#define VTT_REGION_CHUNK 256u
#define VTT_REGION_BUCKETS 4096u

static struct vtt_text_node *vtt_text_at(const rsubtitle_vtt_text_t *text, size_t index)
{
   return &text->nodes[index / VTT_TEXT_CHUNK][index % VTT_TEXT_CHUNK];
}

static struct vtt_text_class *vtt_text_class_at(const rsubtitle_vtt_text_t *text, size_t index)
{
   return &text->classes[index / VTT_TEXT_CHUNK][index % VTT_TEXT_CHUNK];
}

static struct vtt_text_language *vtt_text_language_at(
      const rsubtitle_vtt_text_t *text, size_t index)
{
   return &text->languages[index / VTT_TEXT_CHUNK][index % VTT_TEXT_CHUNK];
}

static char *vtt_text_pool_at(const rsubtitle_vtt_text_t *text, size_t offset)
{
   return text->pool[offset / VTT_POOL_CHUNK] + offset % VTT_POOL_CHUNK;
}

static int vtt_text_space(unsigned c)
{
   return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static int vtt_text_alnum(unsigned c)
{
   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
      || (c >= '0' && c <= '9');
}

static int vtt_setting_equal(const char *input, size_t size, const char *value)
{
   return strlen(value) == size && !memcmp(input, value, size);
}

static int vtt_setting_number(const char *input, size_t size, int percentage,
      double *value)
{
   double number = 0.0, decimal = 0.0, place = 0.1;
   size_t i = 0;
   int negative = 0, fraction = 0;
   if (percentage)
   {
      if (!size || input[size - 1] != '%') return 0;
      size--;
   }
   else if (size && input[0] == '-') { negative = 1; i++; }
   if (i == size || input[i] < '0' || input[i] > '9') return 0;
   for (; i < size; i++)
   {
      unsigned c = (unsigned char)input[i];
      if (c == '.' && !fraction && i + 1 < size
            && input[i + 1] >= '0' && input[i + 1] <= '9')
         fraction = 1;
      else if (c >= '0' && c <= '9')
      {
         if (fraction) { decimal += (c - '0') * place; place *= 0.1; }
         else number = number * 10.0 + c - '0';
      }
      else return 0;
   }
   number += decimal < 1.0 ? decimal : 1.0;
   if (percentage && number > 100.0) return 0;
   *value = negative ? -number : number;
   return 1;
}

static int vtt_setting_alignment(const char *input, size_t size, int position,
      enum rsubtitle_vtt_alignment *value)
{
   if (vtt_setting_equal(input, size, "center")) *value = RSUBTITLE_VTT_CENTER;
   else if (vtt_setting_equal(input, size, position ? "line-left" : "start"))
      *value = position ? RSUBTITLE_VTT_LEFT : RSUBTITLE_VTT_START;
   else if (vtt_setting_equal(input, size, position ? "line-right" : "end"))
      *value = position ? RSUBTITLE_VTT_RIGHT : RSUBTITLE_VTT_END;
   else return 0;
   return 1;
}

static void vtt_setting_apply(const char *name, size_t name_size,
      const char *value, size_t size, rsubtitle_vtt_settings_t *settings)
{
   double number;
   if (vtt_setting_equal(name, name_size, "region"))
   {
      settings->region = value;
      settings->region_length = size;
   }
   else if (vtt_setting_equal(name, name_size, "vertical"))
   {
      if (vtt_setting_equal(value, size, "rl")) settings->direction = RSUBTITLE_VTT_VERTICAL_RL;
      else if (vtt_setting_equal(value, size, "lr")) settings->direction = RSUBTITLE_VTT_VERTICAL_LR;
      if (settings->direction != RSUBTITLE_VTT_HORIZONTAL) settings->region = NULL;
   }
   else if (vtt_setting_equal(name, name_size, "line")
         || vtt_setting_equal(name, name_size, "position"))
   {
      const char *comma = (const char*)memchr(value, ',', size);
      size_t length = comma ? (size_t)(comma - value) : size;
      int position = name[0] == 'p';
      int percentage = length && value[length - 1] == '%';
      enum rsubtitle_vtt_alignment align = position ? settings->position_align : settings->line_align;
      if (!vtt_setting_number(value, length, position || percentage, &number)) return;
      if (comma && !vtt_setting_alignment(comma + 1, size - length - 1, position, &align)) return;
      if (position)
      {
         settings->position = number; settings->position_auto = 0;
         settings->position_align = align;
      }
      else
      {
         settings->line = number; settings->line_auto = 0;
         settings->snap_to_lines = !percentage; settings->line_align = align;
         settings->region = NULL;
      }
   }
   else if (vtt_setting_equal(name, name_size, "size"))
   {
      if (!vtt_setting_number(value, size, 1, &number)) return;
      settings->size = number;
      if (number != 100.0) settings->region = NULL;
   }
   else if (vtt_setting_equal(name, name_size, "align"))
   {
      if (vtt_setting_equal(value, size, "start")) settings->align = RSUBTITLE_VTT_START;
      else if (vtt_setting_equal(value, size, "center")) settings->align = RSUBTITLE_VTT_CENTER;
      else if (vtt_setting_equal(value, size, "end")) settings->align = RSUBTITLE_VTT_END;
      else if (vtt_setting_equal(value, size, "left")) settings->align = RSUBTITLE_VTT_LEFT;
      else if (vtt_setting_equal(value, size, "right")) settings->align = RSUBTITLE_VTT_RIGHT;
   }
   if (!settings->region) settings->region_length = 0;
}

void rsubtitle_vtt_settings_parse(const char *input, rsubtitle_vtt_settings_t *settings)
{
   const char *p = input ? input : "", *end = p;
   memset(settings, 0, sizeof(*settings));
   settings->size = 100.0;
   settings->align = RSUBTITLE_VTT_CENTER;
   settings->position_align = RSUBTITLE_VTT_AUTO;
   settings->line_auto = settings->position_auto = settings->snap_to_lines = 1;
   while (*end && end - p < 128) end++;
   while (p < end)
   {
      const char *token, *colon;
      while (p < end && vtt_text_space((unsigned char)*p)) p++;
      token = p;
      while (p < end && !vtt_text_space((unsigned char)*p)) p++;
      colon = (const char*)memchr(token, ':', (size_t)(p - token));
      if (colon && colon != token && colon + 1 != p)
         vtt_setting_apply(token, (size_t)(colon - token), colon + 1,
               (size_t)(p - colon - 1), settings);
   }
}

static struct vtt_region_entry *vtt_region_at(
      const rsubtitle_vtt_regions_t *regions, size_t index)
{
   return &regions->entries[index / VTT_REGION_CHUNK][index % VTT_REGION_CHUNK];
}

rsubtitle_vtt_regions_t *rsubtitle_vtt_regions_new(void)
{
   return (rsubtitle_vtt_regions_t*)calloc(1, sizeof(rsubtitle_vtt_regions_t));
}

void rsubtitle_vtt_regions_free(rsubtitle_vtt_regions_t *regions)
{
   unsigned i;
   if (!regions) return;
   for (i = 0; i < regions->chunks; i++) free(regions->entries[i]);
   free(regions->entries);
   free(regions->buckets);
   free(regions);
}

size_t rsubtitle_vtt_regions_count(const rsubtitle_vtt_regions_t *regions)
{
   return regions ? regions->count : 0;
}

const rsubtitle_vtt_region_t *rsubtitle_vtt_regions_get(
      const rsubtitle_vtt_regions_t *regions, size_t index)
{
   return regions && index < regions->count ? &vtt_region_at(regions, index)->view : NULL;
}

int rsubtitle_vtt_regions_begin(rsubtitle_vtt_regions_t *regions,
      const char *input, size_t size)
{
   struct vtt_region_entry *entry;
   if (!regions || !input || regions->active || size > 65536
         || regions->count == VTT_REGION_LIMIT) return 0;
   if (!regions->entries)
   {
      regions->entries = (struct vtt_region_entry**)calloc(
            VTT_REGION_LIMIT / VTT_REGION_CHUNK, sizeof(*regions->entries));
      if (!regions->entries) return 0;
   }
   if (!regions->buckets)
   {
      regions->buckets = (uint32_t*)calloc(VTT_REGION_BUCKETS, sizeof(*regions->buckets));
      if (!regions->buckets) return 0;
   }
   if (regions->count == (size_t)regions->chunks * VTT_REGION_CHUNK)
   {
      struct vtt_region_entry *chunk = (struct vtt_region_entry*)malloc(
            VTT_REGION_CHUNK * sizeof(*chunk));
      if (!chunk) return 0;
      regions->entries[regions->chunks++] = chunk;
   }
   entry = vtt_region_at(regions, regions->count++);
   memset(entry, 0, sizeof(*entry));
   entry->view.identifier = "";
   entry->view.width = entry->view.anchor_y = entry->view.viewport_y = 100.0;
   entry->view.lines = 3;
   regions->input = input; regions->size = size; regions->position = 0;
   regions->active = 1; regions->in_token = 0;
   return 1;
}

static enum vtt_region_setting vtt_region_kind(const char *name, size_t size)
{
   if (vtt_setting_equal(name, size, "id")) return VTT_REGION_ID;
   if (vtt_setting_equal(name, size, "width")) return VTT_REGION_WIDTH;
   if (vtt_setting_equal(name, size, "lines")) return VTT_REGION_LINES;
   if (vtt_setting_equal(name, size, "regionanchor")) return VTT_REGION_ANCHOR;
   if (vtt_setting_equal(name, size, "viewportanchor")) return VTT_REGION_VIEWPORT;
   if (vtt_setting_equal(name, size, "scroll")) return VTT_REGION_SCROLL;
   return VTT_REGION_UNKNOWN;
}

static void vtt_region_number_reset(rsubtitle_vtt_regions_t *regions)
{
   regions->number = regions->decimal = 0.0; regions->place = 0.1;
   regions->digits = regions->fraction = regions->after_dot = regions->percent = 0;
}

static void vtt_region_number(rsubtitle_vtt_regions_t *regions, unsigned c)
{
   if (c == ',' && (regions->kind == VTT_REGION_ANCHOR || regions->kind == VTT_REGION_VIEWPORT))
   {
      if (regions->component || !regions->percent || regions->number > 100.0)
         regions->bad = 1;
      regions->first = regions->number; regions->component = 1;
      vtt_region_number_reset(regions);
   }
   else if (c >= '0' && c <= '9' && !regions->percent)
   {
      if (regions->fraction)
      {
         regions->decimal += (c - '0') * regions->place;
         regions->place *= 0.1; regions->after_dot = 1;
      }
      else
      {
         regions->number = regions->number * 10.0 + c - '0';
         if (regions->number > 101.0) regions->number = 101.0;
      }
      regions->digits = 1;
   }
   else if (c == '.' && regions->digits && !regions->fraction && !regions->percent)
      regions->fraction = 1;
   else if (c == '%' && regions->digits && !regions->percent
         && (!regions->fraction || regions->after_dot))
   {
      regions->number += regions->decimal < 1.0 ? regions->decimal : 1.0;
      regions->percent = 1;
   }
   else regions->bad = 1;
}

static void vtt_region_token(rsubtitle_vtt_regions_t *regions, size_t end)
{
   struct vtt_region_entry *entry = vtt_region_at(regions, regions->count - 1);
   rsubtitle_vtt_region_t *view = &entry->view;
   const char *value = regions->input + regions->value;
   size_t size = end - regions->value;
   if (regions->colon == (size_t)-1 || regions->colon == regions->token || !size) return;
   switch (regions->kind)
   {
      case VTT_REGION_ID:
         view->identifier = value; view->identifier_length = size; entry->hash = regions->hash;
         break;
      case VTT_REGION_LINES:
         if (!regions->bad) view->lines = regions->lines;
         break;
      case VTT_REGION_WIDTH:
         if (!regions->bad && regions->percent && regions->number <= 100.0)
            view->width = regions->number;
         break;
      case VTT_REGION_ANCHOR:
      case VTT_REGION_VIEWPORT:
         if (!regions->bad && regions->component && regions->percent && regions->number <= 100.0)
         {
            if (regions->kind == VTT_REGION_ANCHOR)
            {
               view->anchor_x = regions->first; view->anchor_y = regions->number;
            }
            else
            {
               view->viewport_x = regions->first; view->viewport_y = regions->number;
            }
         }
         break;
      case VTT_REGION_SCROLL:
         if (vtt_setting_equal(value, size, "up")) view->scroll_up = 1;
         break;
      default: break;
   }
}

int rsubtitle_vtt_regions_step(rsubtitle_vtt_regions_t *regions)
{
   unsigned c;
   if (!regions || !regions->active) return -1;
   if (regions->position == regions->size)
   {
      struct vtt_region_entry *entry = vtt_region_at(regions, regions->count - 1);
      if (regions->in_token) vtt_region_token(regions, regions->position);
      if (entry->view.identifier_length)
      {
         unsigned bucket = entry->hash & (VTT_REGION_BUCKETS - 1);
         entry->next = regions->buckets[bucket];
         regions->buckets[bucket] = (uint32_t)regions->count;
      }
      regions->active = 0;
      return 1;
   }
   c = (unsigned char)regions->input[regions->position++];
   if (vtt_text_space(c))
   {
      if (regions->in_token) vtt_region_token(regions, regions->position - 1);
      regions->in_token = 0;
      return 0;
   }
   if (!regions->in_token)
   {
      regions->in_token = 1; regions->token = regions->position - 1;
      regions->colon = (size_t)-1; regions->value = regions->position;
      regions->kind = VTT_REGION_UNKNOWN; regions->hash = UINT32_C(2166136261);
      regions->bad = 0; regions->lines = regions->component = 0;
      vtt_region_number_reset(regions);
   }
   if (regions->colon == (size_t)-1)
   {
      if (c == ':')
      {
         regions->colon = regions->position - 1; regions->value = regions->position;
         regions->kind = vtt_region_kind(regions->input + regions->token,
               regions->colon - regions->token);
      }
      return 0;
   }
   if (regions->kind == VTT_REGION_ID)
      regions->hash = (regions->hash ^ c) * UINT32_C(16777619);
   else if (regions->kind == VTT_REGION_LINES)
   {
      if (c < '0' || c > '9') regions->bad = 1;
      else if (regions->lines > (UINT_MAX - (c - '0')) / 10) regions->lines = UINT_MAX;
      else regions->lines = regions->lines * 10 + c - '0';
   }
   else if (regions->kind == VTT_REGION_WIDTH || regions->kind == VTT_REGION_ANCHOR
         || regions->kind == VTT_REGION_VIEWPORT)
      vtt_region_number(regions, c);
   return 0;
}

size_t rsubtitle_vtt_regions_first(const rsubtitle_vtt_regions_t *regions,
      const char *identifier, size_t size)
{
   size_t i;
   uint32_t hash = UINT32_C(2166136261);
   if (!regions || !regions->buckets || !identifier || !size) return 0;
   for (i = 0; i < size; i++) hash = (hash ^ (unsigned char)identifier[i]) * UINT32_C(16777619);
   return regions->buckets[hash & (VTT_REGION_BUCKETS - 1)];
}

int rsubtitle_vtt_regions_find_step(const rsubtitle_vtt_regions_t *regions,
      const char *identifier, size_t size, size_t *cursor, size_t *found)
{
   const struct vtt_region_entry *entry;
   if (!regions || !identifier || !*cursor || *cursor > regions->count)
   {
      *found = (size_t)-1;
      return 1;
   }
   entry = vtt_region_at(regions, *cursor - 1);
   if (entry->view.identifier_length == size && !memcmp(entry->view.identifier, identifier, size))
   {
      *found = *cursor - 1;
      return 1;
   }
   *cursor = entry->next;
   return 0;
}

static enum rsubtitle_vtt_node_kind vtt_text_kind(const char *name, size_t size)
{
   if (size == 1)
      switch (*name)
      {
         case 'c': return RSUBTITLE_VTT_CLASS;
         case 'b': return RSUBTITLE_VTT_BOLD;
         case 'i': return RSUBTITLE_VTT_ITALIC;
         case 'u': return RSUBTITLE_VTT_UNDERLINE;
         case 'v': return RSUBTITLE_VTT_VOICE;
      }
   if (size == 2 && !memcmp(name, "rt", 2)) return RSUBTITLE_VTT_RUBY_TEXT;
   if (size == 4 && !memcmp(name, "ruby", 4)) return RSUBTITLE_VTT_RUBY;
   if (size == 4 && !memcmp(name, "lang", 4)) return RSUBTITLE_VTT_LANGUAGE;
   return RSUBTITLE_VTT_ROOT;
}

static size_t vtt_text_add(rsubtitle_vtt_text_t *text,
      enum rsubtitle_vtt_node_kind kind)
{
   struct vtt_text_node *node, *parent = NULL;
   size_t index = text->count;
   unsigned depth = kind == RSUBTITLE_VTT_ROOT ? 0
      : vtt_text_at(text, text->base + text->current)->depth + 1;
   if (depth > 128 || index == VTT_TEXT_LIMIT) return RSUBTITLE_VTT_NO_NODE;
   if (!text->nodes)
   {
      text->nodes = (struct vtt_text_node**)calloc(VTT_TEXT_LIMIT / VTT_TEXT_CHUNK,
            sizeof(*text->nodes));
      if (!text->nodes) return RSUBTITLE_VTT_NO_NODE;
   }
   if (index == (size_t)text->node_chunks * VTT_TEXT_CHUNK)
   {
      struct vtt_text_node *chunk = (struct vtt_text_node*)malloc(VTT_TEXT_CHUNK * sizeof(*node));
      if (!chunk) return RSUBTITLE_VTT_NO_NODE;
      text->nodes[text->node_chunks++] = chunk;
   }
   node = vtt_text_at(text, index);
   memset(node, 0, sizeof(*node));
   node->raw = "";
   node->depth = depth;
   node->view.kind = kind;
   node->view.parent = kind == RSUBTITLE_VTT_ROOT ? RSUBTITLE_VTT_NO_NODE : text->current;
   node->view.first_child = node->view.next = node->last_child = RSUBTITLE_VTT_NO_NODE;
   if (kind != RSUBTITLE_VTT_ROOT)
   {
      parent = vtt_text_at(text, text->base + text->current);
      if (parent->last_child != RSUBTITLE_VTT_NO_NODE)
         vtt_text_at(text, parent->last_child)->view.next = index - text->base;
      else
         parent->view.first_child = index - text->base;
      parent->last_child = index;
   }
   text->count++;
   return index;
}

static int vtt_text_raw(rsubtitle_vtt_text_t *text, size_t start, size_t size)
{
   size_t index;
   if (!size) return 1;
   index = vtt_text_add(text, RSUBTITLE_VTT_TEXT);
   if (index == RSUBTITLE_VTT_NO_NODE) return 0;
   vtt_text_at(text, index)->raw = text->input + start;
   vtt_text_at(text, index)->view.value_length = size;
   return 1;
}

static int vtt_text_pool(rsubtitle_vtt_text_t *text, const char *bytes, size_t size)
{
   size_t offset, used;
   if (size > RSUBTITLE_SRT_MAX_INPUT - text->pool_size) return 0;
   if (!text->pool)
   {
      text->pool = (char**)calloc(RSUBTITLE_SRT_MAX_INPUT / VTT_POOL_CHUNK, sizeof(*text->pool));
      if (!text->pool) return 0;
   }
   offset = text->pool_size % VTT_POOL_CHUNK;
   used = text->pool_size - text->pool_mark;
   if (text->pool_size / VTT_POOL_CHUNK == text->pool_chunks
         || offset + size > VTT_POOL_CHUNK)
   {
      char *chunk;
      int move = offset + size > VTT_POOL_CHUNK
            || (text->pool_size / VTT_POOL_CHUNK == text->pool_chunks && used);
      if (text->pool_chunks == RSUBTITLE_SRT_MAX_INPUT / VTT_POOL_CHUNK
            || (move && used + size > VTT_POOL_CHUNK)) return 0;
      chunk = (char*)malloc(VTT_POOL_CHUNK);
      if (!chunk) return 0;
      if (move && used) memcpy(chunk, vtt_text_pool_at(text, text->pool_mark), used);
      text->pool[text->pool_chunks] = chunk;
      if (move)
      {
         text->pool_mark = (size_t)text->pool_chunks * VTT_POOL_CHUNK;
         text->pool_size = text->pool_mark + used;
      }
      text->pool_chunks++;
   }
   memcpy(vtt_text_pool_at(text, text->pool_size), bytes, size);
   text->pool_size += size;
   return 1;
}

static int vtt_text_annotation(rsubtitle_vtt_text_t *text,
      const char *bytes, size_t size)
{
   if (text->kind != RSUBTITLE_VTT_VOICE && text->kind != RSUBTITLE_VTT_LANGUAGE)
      return 1;
   if (size == 1 && vtt_text_space((unsigned char)*bytes))
   {
      text->annotation_space = text->pool_size > text->pool_mark;
      return 1;
   }
   if (text->annotation_space && !vtt_text_pool(text, " ", 1)) return 0;
   text->annotation_space = 0;
   return vtt_text_pool(text, bytes, size);
}

static int vtt_text_add_class(rsubtitle_vtt_text_t *text, size_t end)
{
   struct vtt_text_class *entry;
   if (end == text->class_start || text->kind == RSUBTITLE_VTT_ROOT) return 1;
   if (text->class_count == VTT_TEXT_LIMIT) return 0;
   if (!text->classes)
   {
      text->classes = (struct vtt_text_class**)calloc(VTT_TEXT_LIMIT / VTT_TEXT_CHUNK,
            sizeof(*text->classes));
      if (!text->classes) return 0;
   }
   if (text->class_count == (size_t)text->class_chunks * VTT_TEXT_CHUNK)
   {
      struct vtt_text_class *chunk = (struct vtt_text_class*)malloc(VTT_TEXT_CHUNK * sizeof(*entry));
      if (!chunk) return 0;
      text->classes[text->class_chunks++] = chunk;
   }
   entry = vtt_text_class_at(text, text->class_count++);
   entry->text = text->input + text->class_start;
   entry->size = end - text->class_start;
   return 1;
}

static int vtt_text_digits(const char **position, const char *end,
      unsigned maximum, uint64_t limit, uint64_t *value, unsigned *digits)
{
   uint64_t number = 0;
   unsigned count = 0;
   const char *p = *position;
   while (p < end && *p >= '0' && *p <= '9')
   {
      unsigned digit = (unsigned)(*p - '0');
      if (count == maximum || number > limit / 10
            || (number == limit / 10 && digit > limit % 10)) return 0;
      number = number * 10 + digit;
      count++; p++;
   }
   if (!count) return 0;
   *value = number; *digits = count; *position = p;
   return 1;
}

static int vtt_text_timestamp(const char *input, size_t size, int64_t *value)
{
   const char *p = input, *end = input + size;
   uint64_t a, b, c, fraction, milliseconds;
   uint64_t limit = (((uint64_t)-1) >> 1) / 1000;
   unsigned digits;
   if (!vtt_text_digits(&p, end, 10, limit / 3600000, &a, &digits)
         || p == end || *p++ != ':') return 0;
   if (!vtt_text_digits(&p, end, 2, 59, &b, &digits) || digits != 2) return 0;
   if ((size_t)(p - input) != 5 || a > 59 || (p < end && *p == ':'))
   {
      if (p == end || *p++ != ':'
            || !vtt_text_digits(&p, end, 2, 59, &c, &digits) || digits != 2) return 0;
   }
   else
   {
      c = b; b = a; a = 0;
   }
   if (p == end || *p++ != '.'
         || !vtt_text_digits(&p, end, 3, 999, &fraction, &digits)
         || digits != 3 || p != end) return 0;
   milliseconds = ((a * 60 + b) * 60 + c) * 1000 + fraction;
   if (milliseconds > limit) return 0;
   *value = (int64_t)milliseconds * 1000;
   return 1;
}

static int vtt_text_finish_tag(rsubtitle_vtt_text_t *text, size_t end)
{
   enum vtt_text_state state = text->state;
   enum rsubtitle_vtt_node_kind kind = text->kind;
   struct vtt_text_node *node;
   size_t index;
   int64_t timestamp, mapped;
   if (state == VTT_TEXT_CLASS_NAME && !vtt_text_add_class(text, end)) return 0;
   if (state == VTT_TEXT_NAME || state == VTT_TEXT_END)
      kind = vtt_text_kind(text->input + text->name_start, end - text->name_start);
   if (state == VTT_TEXT_END)
   {
      node = vtt_text_at(text, text->base + text->current);
      if (kind != RSUBTITLE_VTT_ROOT && node->view.kind == kind)
         text->current = node->view.parent;
      else if (kind == RSUBTITLE_VTT_RUBY && node->view.kind == RSUBTITLE_VTT_RUBY_TEXT)
         text->current = vtt_text_at(text, text->base + node->view.parent)->view.parent;
   }
   else if (state == VTT_TEXT_TIME)
   {
      if (vtt_text_timestamp(text->input + text->name_start, end - text->name_start, &timestamp)
            && rsubtitle_vtt_timestamp_us(&text->cue, timestamp, &mapped))
      {
         index = vtt_text_add(text, RSUBTITLE_VTT_TIMESTAMP);
         if (index == RSUBTITLE_VTT_NO_NODE) return 0;
         vtt_text_at(text, index)->view.timestamp_us = mapped;
      }
   }
   else if (kind != RSUBTITLE_VTT_ROOT
         && (kind != RSUBTITLE_VTT_RUBY_TEXT
            || vtt_text_at(text, text->base + text->current)->view.kind == RSUBTITLE_VTT_RUBY))
   {
      index = vtt_text_add(text, kind);
      if (index == RSUBTITLE_VTT_NO_NODE) return 0;
      node = vtt_text_at(text, index);
      node->classes = text->class_mark;
      node->view.class_count = text->class_count - text->class_mark;
      if (kind == RSUBTITLE_VTT_VOICE || kind == RSUBTITLE_VTT_LANGUAGE)
      {
         size_t length = text->pool_size - text->pool_mark;
         node->storage = 2;
         if (!vtt_text_pool(text, "", 1)) return 0;
         node->offset = text->pool_mark;
         node->view.value_length = length;
      }
      text->current = index - text->base;
   }
   else
   {
      text->class_count = text->class_mark;
      text->pool_size = text->pool_mark;
   }
   text->state = VTT_TEXT_DATA;
   text->raw_start = text->position;
   return 1;
}

static size_t vtt_text_entity(const char *name)
{
   size_t low = 0, high = sizeof(vtt_entities) / sizeof(vtt_entities[0]);
   while (low < high)
   {
      size_t mid = low + (high - low) / 2;
      int order = strcmp(name, vtt_entity_names + vtt_entities[mid].name);
      if (!order) return mid;
      if (order < 0) high = mid;
      else low = mid + 1;
   }
   return RSUBTITLE_VTT_NO_NODE;
}

static unsigned vtt_text_utf8(uint32_t point, char *out)
{
   if (point < 0x80) { out[0] = (char)point; return 1; }
   if (point < 0x800)
   {
      out[0] = (char)(0xc0 | (point >> 6)); out[1] = (char)(0x80 | (point & 63)); return 2;
   }
   if (point < 0x10000)
   {
      out[0] = (char)(0xe0 | (point >> 12)); out[1] = (char)(0x80 | ((point >> 6) & 63));
      out[2] = (char)(0x80 | (point & 63)); return 3;
   }
   out[0] = (char)(0xf0 | (point >> 18)); out[1] = (char)(0x80 | ((point >> 12) & 63));
   out[2] = (char)(0x80 | ((point >> 6) & 63)); out[3] = (char)(0x80 | (point & 63)); return 4;
}

static uint32_t vtt_text_number(uint32_t point)
{
   static const uint32_t c1[32] = {
      0x20ac,0x81,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,
      0x2c6,0x2030,0x160,0x2039,0x152,0x8d,0x17d,0x8f,
      0x90,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
      0x2dc,0x2122,0x161,0x203a,0x153,0x9d,0x17e,0x178
   };
   if (!point || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) return 0xfffd;
   return point >= 0x80 && point <= 0x9f ? c1[point - 0x80] : point;
}

static int vtt_text_reference_finish(rsubtitle_vtt_text_t *text, int numeric)
{
   if ((numeric && !text->number_digits) || (!numeric && text->match == RSUBTITLE_VTT_NO_NODE))
   {
      text->position = text->reference_start + 1;
      if (text->return_state == VTT_TEXT_DATA)
      {
         if (!vtt_text_raw(text, text->reference_start, 1)) return 0;
      }
      else if (!vtt_text_annotation(text, "&", 1)) return 0;
      text->state = text->return_state;
      text->raw_start = text->position;
      return 1;
   }
   text->pending_index = 0;
   if (numeric)
   {
      text->pending_count = 1;
      text->pending[0] = vtt_text_number(text->number);
   }
   else
   {
      text->position = text->match_end;
      text->pending[0] = vtt_entities[text->match].first;
      text->pending[1] = vtt_entities[text->match].second;
      text->pending_count = text->pending[1] ? 2 : 1;
   }
   text->state = VTT_TEXT_PENDING;
   return 1;
}

rsubtitle_vtt_text_t *rsubtitle_vtt_text_new(void)
{
   return (rsubtitle_vtt_text_t*)calloc(1, sizeof(rsubtitle_vtt_text_t));
}

void rsubtitle_vtt_text_free(rsubtitle_vtt_text_t *text)
{
   unsigned i;
   if (!text) return;
   rsubtitle_vtt_normalize_free(text->language_normal);
   for (i = 0; i < text->language_count; i++) free(vtt_text_language_at(text, i)->key.owned);
   for (i = 0; i < text->language_chunks; i++) free(text->languages[i]);
   for (i = 0; i < text->node_chunks; i++) free(text->nodes[i]);
   for (i = 0; i < text->class_chunks; i++) free(text->classes[i]);
   for (i = 0; i < text->pool_chunks; i++) free(text->pool[i]);
   free(text->language_buckets); free(text->languages);
   free(text->nodes); free(text->classes); free(text->pool); free(text);
}

size_t rsubtitle_vtt_text_count(const rsubtitle_vtt_text_t *text)
{
   return text ? text->count : 0;
}

int rsubtitle_vtt_text_begin(rsubtitle_vtt_text_t *text, const char *input,
      size_t size, const rsubtitle_vtt_cue_t *cue)
{
   if (!text || !input || !cue || text->active || text->sealed || size > 65536) return 0;
   text->input = input; text->size = size; text->position = text->raw_start = 0;
   text->base = text->count; text->current = 0; text->cue = *cue;
   text->state = VTT_TEXT_DATA; text->active = 1;
   return vtt_text_add(text, RSUBTITLE_VTT_ROOT) != RSUBTITLE_VTT_NO_NODE;
}

static int vtt_text_reference_step(rsubtitle_vtt_text_t *text, int c)
{
   switch (text->state)
   {
      case VTT_TEXT_REFERENCE:
         if (!text->name_length && c == '#')
         {
            text->position++; text->base_number = 10; text->number_digits = 0;
            text->number = 0; text->state = VTT_TEXT_NUMBER_START;
         }
         else if (c >= 0 && text->name_length < 32
               && (vtt_text_alnum((unsigned)c) || c == ';'))
         {
            size_t match;
            text->name[text->name_length++] = (char)c; text->name[text->name_length] = 0;
            text->position++; match = vtt_text_entity(text->name);
            if (match != RSUBTITLE_VTT_NO_NODE) { text->match = match; text->match_end = text->position; }
            if (c == ';' && !vtt_text_reference_finish(text, 0)) return -1;
         }
         else if (!vtt_text_reference_finish(text, 0)) return -1;
         break;
      case VTT_TEXT_NUMBER_START:
         if (c == 'x' || c == 'X') { text->base_number = 16; text->position++; }
         text->state = VTT_TEXT_NUMBER;
         break;
      case VTT_TEXT_NUMBER:
      {
         unsigned digit = c >= '0' && c <= '9' ? (unsigned)(c - '0')
            : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
            : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 16;
         if (digit < text->base_number)
         {
            if (text->number > 0x110000 / text->base_number) text->number = 0x110000;
            else text->number = text->number * text->base_number + digit;
            text->number_digits++; text->position++;
         }
         else
         {
            if (c == ';' && text->number_digits) text->position++;
            if (!vtt_text_reference_finish(text, 1)) return -1;
         }
         break;
      }
      case VTT_TEXT_PENDING:
      {
         char bytes[4];
         unsigned size = vtt_text_utf8(text->pending[text->pending_index], bytes);
         if (text->return_state == VTT_TEXT_ANNOTATION)
         {
            if (!vtt_text_annotation(text, bytes, size)) return -1;
         }
         else
         {
            struct vtt_text_node *node;
            if (!text->pending_index)
            {
               text->entity_node = vtt_text_add(text, RSUBTITLE_VTT_TEXT);
               if (text->entity_node == RSUBTITLE_VTT_NO_NODE) return -1;
               vtt_text_at(text, text->entity_node)->storage = 1;
            }
            node = vtt_text_at(text, text->entity_node);
            memcpy(node->bytes + node->view.value_length, bytes, size);
            node->view.value_length += size;
         }
         if (++text->pending_index == text->pending_count)
         {
            text->state = text->return_state;
            text->raw_start = text->position;
         }
         break;
      }
      default: return -1;
   }
   return 0;
}

int rsubtitle_vtt_text_step(rsubtitle_vtt_text_t *text)
{
   int c;
   if (!text || text->sealed) return -1;
   if (!text->active) return 1;
   c = text->position < text->size ? (unsigned char)text->input[text->position] : -1;
   if (text->state >= VTT_TEXT_REFERENCE) return vtt_text_reference_step(text, c);
   switch (text->state)
   {
      case VTT_TEXT_DATA:
         if (c < 0 || c == '<' || c == '&')
         {
            if (text->position != text->raw_start)
            {
               if (!vtt_text_raw(text, text->raw_start, text->position - text->raw_start)) return -1;
               text->raw_start = text->position;
               break;
            }
            if (c < 0) { text->active = 0; return 1; }
            if (c == '&')
            {
               text->reference_start = text->position++;
               text->return_state = VTT_TEXT_DATA;
               text->state = VTT_TEXT_REFERENCE;
               text->name_length = 0; text->match = RSUBTITLE_VTT_NO_NODE;
               break;
            }
            text->position++;
            text->state = VTT_TEXT_TAG; text->kind = RSUBTITLE_VTT_ROOT;
            text->class_mark = text->class_count; text->pool_mark = text->pool_size;
            text->annotation_space = 0; text->name_start = text->position;
         }
         else text->position++;
         break;
      case VTT_TEXT_TAG:
         if (c < 0 || c == '>')
         {
            size_t end = text->position;
            if (c == '>') text->position++;
            if (!vtt_text_finish_tag(text, end)) return -1;
         }
         else if (c == '/') { text->name_start = ++text->position; text->state = VTT_TEXT_END; }
         else if (c >= '0' && c <= '9') { text->position++; text->state = VTT_TEXT_TIME; }
         else if (vtt_text_space((unsigned)c)) { text->position++; text->state = VTT_TEXT_ANNOTATION; }
         else if (c == '.') { text->class_start = ++text->position; text->state = VTT_TEXT_CLASS_NAME; }
         else { text->position++; text->state = VTT_TEXT_NAME; }
         break;
      case VTT_TEXT_NAME:
         if (c < 0 || c == '>')
         {
            size_t end = text->position;
            if (c == '>') text->position++;
            if (!vtt_text_finish_tag(text, end)) return -1;
         }
         else if (c == '.' || vtt_text_space((unsigned)c))
         {
            text->kind = vtt_text_kind(text->input + text->name_start, text->position - text->name_start);
            text->position++;
            text->class_start = text->position;
            text->state = c == '.' ? VTT_TEXT_CLASS_NAME : VTT_TEXT_ANNOTATION;
         }
         else text->position++;
         break;
      case VTT_TEXT_CLASS_NAME:
         if (c < 0 || c == '>')
         {
            size_t end = text->position;
            if (c == '>') text->position++;
            if (!vtt_text_finish_tag(text, end)) return -1;
         }
         else if (c == '.' || vtt_text_space((unsigned)c))
         {
            if (!vtt_text_add_class(text, text->position)) return -1;
            text->position++; text->class_start = text->position;
            if (c != '.') text->state = VTT_TEXT_ANNOTATION;
         }
         else text->position++;
         break;
      case VTT_TEXT_ANNOTATION:
         if (c < 0 || c == '>')
         {
            size_t end = text->position;
            if (c == '>') text->position++;
            if (!vtt_text_finish_tag(text, end)) return -1;
         }
         else if (c == '&')
         {
            text->reference_start = text->position++;
            text->return_state = VTT_TEXT_ANNOTATION; text->state = VTT_TEXT_REFERENCE;
            text->name_length = 0; text->match = RSUBTITLE_VTT_NO_NODE;
         }
         else
         {
            if (!vtt_text_annotation(text, text->input + text->position, 1)) return -1;
            text->position++;
         }
         break;
      case VTT_TEXT_END:
      case VTT_TEXT_TIME:
         if (c < 0 || c == '>')
         {
            size_t end = text->position;
            if (c == '>') text->position++;
            if (!vtt_text_finish_tag(text, end)) return -1;
         }
         else text->position++;
         break;
      default: return -1;
   }
   return 0;
}

static void vtt_text_color_hint(rsubtitle_vtt_hints_t *hints,
      const char *name, size_t size)
{
   static const struct
   {
      const char *name;
      size_t size;
      uint32_t color;
   } colors[] = {
      {"white", 5, UINT32_C(0xffffffff)},
      {"lime", 4, UINT32_C(0x00ff00ff)},
      {"cyan", 4, UINT32_C(0x00ffffff)},
      {"red", 3, UINT32_C(0xff0000ff)},
      {"yellow", 6, UINT32_C(0xffff00ff)},
      {"magenta", 7, UINT32_C(0xff00ffff)},
      {"blue", 4, UINT32_C(0x0000ffff)},
      {"black", 5, UINT32_C(0x000000ff)}
   };
   size_t i;
   int background = size > 3 && !memcmp(name, "bg_", 3);
   if (background) { name += 3; size -= 3; }
   if (size < 3 || size > 7) return;
   for (i = 0; i < sizeof(colors) / sizeof(colors[0]); i++)
      if (size == colors[i].size && !memcmp(name, colors[i].name, size))
      {
         if (background)
         {
            hints->background = colors[i].color;
            hints->flags |= RSUBTITLE_VTT_HINT_BACKGROUND;
         }
         else
         {
            hints->color = colors[i].color;
            hints->flags |= RSUBTITLE_VTT_HINT_COLOR;
         }
         return;
      }
}

static int vtt_text_language_store(rsubtitle_vtt_text_t *text,
      const rsubtitle_vtt_node_t *node, const rsubtitle_vtt_language_key_t *key)
{
   struct vtt_text_language *entry;
   if (!text->language_buckets)
   {
      text->language_buckets = (uint32_t*)calloc(VTT_LANGUAGE_BUCKETS,
            sizeof(*text->language_buckets));
      if (!text->language_buckets) return 0;
   }
   if (!text->languages)
   {
      text->languages = (struct vtt_text_language**)calloc(VTT_TEXT_LIMIT / VTT_TEXT_CHUNK,
            sizeof(*text->languages));
      if (!text->languages) return 0;
   }
   if (text->language_count == (size_t)text->language_chunks * VTT_TEXT_CHUNK)
   {
      struct vtt_text_language *chunk = (struct vtt_text_language*)malloc(
            VTT_TEXT_CHUNK * sizeof(*chunk));
      if (!chunk) return 0;
      text->languages[text->language_chunks++] = chunk;
   }
   entry = vtt_text_language_at(text, text->language_count++);
   entry->raw = node->value;
   entry->raw_length = node->value_length;
   entry->key = *key;
   entry->hash = text->language_hash;
   entry->next = text->language_buckets[text->language_hash % VTT_LANGUAGE_BUCKETS];
   text->language_buckets[text->language_hash % VTT_LANGUAGE_BUCKETS] = (uint32_t)text->language_count;
   return 1;
}

static int vtt_text_language_step(rsubtitle_vtt_text_t *text, struct vtt_text_node *node)
{
   rsubtitle_vtt_language_key_t key;
   const struct vtt_text_language *entry;
   int status;
   switch (text->language_state)
   {
      case VTT_LANGUAGE_NONE:
         if (!node->view.value_length)
         {
            node->storage = 0;
            return 1;
         }
         text->language_hash = 2166136261U;
         text->language_position = 0;
         text->language_state = VTT_LANGUAGE_HASH;
         break;
      case VTT_LANGUAGE_HASH:
         if (text->language_position < node->view.value_length)
         {
            text->language_hash ^= (unsigned char)node->view.value[text->language_position++];
            text->language_hash *= 16777619U;
         }
         else
         {
            text->language_lookup = text->language_buckets
               ? text->language_buckets[text->language_hash % VTT_LANGUAGE_BUCKETS] : 0;
            text->language_state = VTT_LANGUAGE_LOOKUP;
         }
         break;
      case VTT_LANGUAGE_LOOKUP:
         if (!text->language_lookup)
         {
            if (!text->language_normal)
            {
               text->language_normal = rsubtitle_vtt_normalize_new();
               if (!text->language_normal) return -1;
            }
            if (!rsubtitle_vtt_normalize_begin(text->language_normal, node->view.value,
                     node->view.value_length, RSUBTITLE_NORMALIZE_EXTLANG)) return -1;
            text->language_state = VTT_LANGUAGE_NORMALIZE;
         }
         else
         {
            entry = vtt_text_language_at(text, text->language_lookup - 1);
            if (entry->hash == text->language_hash && entry->raw_length == node->view.value_length)
            {
               text->language_position = 0;
               text->language_state = VTT_LANGUAGE_COMPARE;
            }
            else
               text->language_lookup = entry->next;
         }
         break;
      case VTT_LANGUAGE_COMPARE:
         entry = vtt_text_language_at(text, text->language_lookup - 1);
         if (text->language_position == node->view.value_length)
         {
            node->storage = entry->key.owned ? text->language_lookup : 0;
            text->language_state = VTT_LANGUAGE_NONE;
            return 1;
         }
         if (entry->raw[text->language_position] != node->view.value[text->language_position])
         {
            text->language_lookup = entry->next;
            text->language_state = VTT_LANGUAGE_LOOKUP;
         }
         else
            text->language_position++;
         break;
      case VTT_LANGUAGE_NORMALIZE:
         status = rsubtitle_vtt_normalize_step(text->language_normal);
         if (status <= 0) return status;
         key.text = node->view.value;
         key.length = node->view.value_length;
         key.owned = NULL;
         if (status == 1 && !rsubtitle_vtt_normalize_take(text->language_normal, &key)) return -1;
         if (!vtt_text_language_store(text, &node->view, &key))
         {
            free(key.owned);
            return -1;
         }
         node->storage = key.owned ? (unsigned)text->language_count : 0;
         text->language_state = VTT_LANGUAGE_NONE;
         return 1;
   }
   return 0;
}

int rsubtitle_vtt_text_seal(rsubtitle_vtt_text_t *text)
{
   struct vtt_text_node *node;
   if (!text || text->active) return -1;
   if (text->seal_stage == VTT_SEAL_SUFFIX)
   {
      uint32_t after, suffix;
      if (!text->seal)
      {
         text->seal_stage = VTT_SEAL_RELATIVE;
         return 0;
      }
      node = vtt_text_at(text, --text->seal);
      after = node->last_child == RSUBTITLE_VTT_NO_NODE
         ? (uint32_t)(text->seal + 1)
         : vtt_text_at(text, node->last_child)->subtree_end;
      node->subtree_end = after;
      if (after < text->count && vtt_text_at(text, after)->view.kind != RSUBTITLE_VTT_ROOT)
         node->view.past_timestamp = vtt_text_at(text, after)->suffix_timestamp;
      suffix = text->seal + 1 < text->count
            && vtt_text_at(text, text->seal + 1)->view.kind != RSUBTITLE_VTT_ROOT
         ? vtt_text_at(text, text->seal + 1)->suffix_timestamp : 0;
      if (node->view.kind == RSUBTITLE_VTT_TIMESTAMP && (!suffix
               || node->view.timestamp_us < vtt_text_at(text, suffix - 1)->view.timestamp_us))
         suffix = (uint32_t)(text->seal + 1);
      node->suffix_timestamp = suffix;
      return 0;
   }
   if (text->seal == text->count)
   {
      if (text->seal_stage == VTT_SEAL_HINTS)
      {
         text->seal_stage = VTT_SEAL_SUFFIX;
         return 0;
      }
      rsubtitle_vtt_normalize_free(text->language_normal);
      text->language_normal = NULL;
      text->sealed = 1;
      return 1;
   }
   node = vtt_text_at(text, text->seal);
   if (text->seal_stage == VTT_SEAL_RELATIVE)
   {
      if (node->view.kind == RSUBTITLE_VTT_LANGUAGE)
      {
         int status = vtt_text_language_step(text, node);
         if (status <= 0) return status;
      }
      if (node->view.kind == RSUBTITLE_VTT_ROOT) text->base = text->seal;
      if (node->view.kind == RSUBTITLE_VTT_LANGUAGE)
         node->view.language_node = (uint32_t)(text->seal - text->base + 1);
      else if (node->view.parent != RSUBTITLE_VTT_NO_NODE)
         node->view.language_node = vtt_text_at(text,
               text->base + node->view.parent)->view.language_node;
      if (node->view.past_timestamp) node->view.past_timestamp -= (uint32_t)text->base;
      if (node->view.future_timestamp) node->view.future_timestamp -= (uint32_t)text->base;
      text->seal++;
      return 0;
   }
   if (!text->seal_class)
      switch (node->view.kind)
      {
         case RSUBTITLE_VTT_BOLD: node->view.hints.flags |= RSUBTITLE_VTT_HINT_BOLD; break;
         case RSUBTITLE_VTT_ITALIC: node->view.hints.flags |= RSUBTITLE_VTT_HINT_ITALIC; break;
         case RSUBTITLE_VTT_UNDERLINE: node->view.hints.flags |= RSUBTITLE_VTT_HINT_UNDERLINE; break;
         default: break;
      }
   if (text->seal_class < node->view.class_count)
   {
      const struct vtt_text_class *entry = vtt_text_class_at(text,
            node->classes + text->seal_class++);
      vtt_text_color_hint(&node->view.hints, entry->text, entry->size);
      return 0;
   }
   node->view.value = node->storage == 1 ? node->bytes
      : node->storage == 2 ? vtt_text_pool_at(text, node->offset) : node->raw;
   if (node->view.kind == RSUBTITLE_VTT_ROOT) text->before_timestamp = 0;
   node->view.future_timestamp = text->before_timestamp;
   if (node->view.kind == RSUBTITLE_VTT_TIMESTAMP && (!text->before_timestamp
            || node->view.timestamp_us > vtt_text_at(text, text->before_timestamp - 1)->view.timestamp_us))
      text->before_timestamp = (uint32_t)(text->seal + 1);
   text->seal++;
   text->seal_class = 0;
   return 0;
}

const rsubtitle_vtt_node_t *rsubtitle_vtt_text_node(
      const rsubtitle_vtt_text_t *text, size_t index)
{
   return text && text->sealed && index < text->count ? &vtt_text_at(text, index)->view : NULL;
}

const char *rsubtitle_vtt_text_language_key(const rsubtitle_vtt_text_t *text,
      size_t index, size_t *length)
{
   const struct vtt_text_node *node;
   if (length) *length = 0;
   if (!text || !text->sealed || index >= text->count) return NULL;
   node = vtt_text_at(text, index);
   if (node->view.kind != RSUBTITLE_VTT_LANGUAGE) return NULL;
   if (node->storage)
   {
      const struct vtt_text_language *entry;
      if (node->storage > text->language_count) return NULL;
      entry = vtt_text_language_at(text, node->storage - 1);
      if (length) *length = entry->key.length;
      return entry->key.text;
   }
   if (length) *length = node->view.value_length;
   return node->view.value;
}

const char *rsubtitle_vtt_text_class(const rsubtitle_vtt_text_t *text,
      size_t node, size_t index, size_t *length)
{
   const struct vtt_text_class *entry;
   if (length) *length = 0;
   if (!text || !text->sealed || node >= text->count
         || index >= vtt_text_at(text, node)->view.class_count) return NULL;
   entry = vtt_text_class_at(text, vtt_text_at(text, node)->classes + index);
   if (length) *length = entry->size;
   return entry->text;
}
