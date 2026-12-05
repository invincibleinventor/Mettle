/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef AIR_BITCODE_H
#define AIR_BITCODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum air_abbrev_op_kind {
   AIR_ABBREV_LITERAL,
   AIR_ABBREV_FIXED,
   AIR_ABBREV_VBR,
   AIR_ABBREV_ARRAY,
   AIR_ABBREV_CHAR6,
   AIR_ABBREV_BLOB,
};

struct air_abbrev_op {
   enum air_abbrev_op_kind kind;
   uint64_t value;
};

struct air_abbrev {
   unsigned num_ops;
   struct air_abbrev_op *ops;
};

struct air_abbrev_list {
   unsigned num, cap;
   struct air_abbrev **abbrevs;
};

struct air_bs_scope {
   unsigned block_id;
   unsigned abbrev_width;
   uint64_t end_bit;
   struct air_abbrev_list abbrevs;
};

enum air_bs_entry_kind {
   AIR_BS_ERROR,
   AIR_BS_END,
   AIR_BS_ENTER_BLOCK,
   AIR_BS_END_BLOCK,
   AIR_BS_RECORD,
};

struct air_bs_entry {
   enum air_bs_entry_kind kind;
   unsigned id;
   unsigned num_ops;
   const uint64_t *ops;
   const uint8_t *blob;
   size_t blob_size;
};

struct air_bitstream {
   void *mem_ctx;
   const uint8_t *data;
   uint64_t size_bits;
   uint64_t pos;

   unsigned depth, scope_cap;
   struct air_bs_scope *scopes;

   unsigned num_blockinfo;
   struct {
      unsigned block_id;
      struct air_abbrev_list abbrevs;
   } *blockinfo;

   unsigned pending_width;
   uint64_t pending_end;

   unsigned ops_cap;
   uint64_t *ops;

   char error[160];
};

bool air_bs_init(struct air_bitstream *bs, void *mem_ctx,
                 const void *data, size_t size);

struct air_bs_entry air_bs_next(struct air_bitstream *bs);
bool air_bs_enter(struct air_bitstream *bs, unsigned block_id);
bool air_bs_skip_block(struct air_bitstream *bs);

static inline uint64_t
air_bs_word_offset(const struct air_bitstream *bs)
{
   return bs->pos / 32;
}

char *air_bs_ops_to_string(void *mem_ctx, const uint64_t *ops, unsigned n);

#ifdef __cplusplus
}
#endif

#endif
