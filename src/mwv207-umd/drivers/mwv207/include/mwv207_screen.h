/*
* Copyright (c) 2020 ChangSha JingJiaMicro Electronics Co., Ltd.
* All rights reserved.
*
* Author:
*      shanjinkui <shanjinkui@jingjiamicro.com>
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice (including the next
* paragraph) shall be included in all copies or substantial portions of the
* Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* ChangSha JingJiaMicro Electronics Co., Ltd. AND/OR ITS SUPPLIERS BE LIABLE
* FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
* OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/
#ifndef MWV207_SCREEN_H
#define MWV207_SCREEN_H

#include "pipe/p_screen.h"
#include "util/slab.h"

#define RET(x) do {                  \
   if (ret)                         \
      memcpy(ret, x, sizeof(x));    \
   return sizeof(x);                \
} while (0)

struct mwv207_screen {
   struct pipe_screen base;

   struct mwv207_winsys *ws;

   /* FIX(jm9100-oss): KMD 上报的真实显存大小 (MB)。 */
   uint32_t vram_mb;

   struct slab_parent_pool transfer_pool;
};

static inline struct mwv207_screen *
mwv207_screen(struct pipe_screen *pipe)
{
   return (struct mwv207_screen *)pipe;
}

struct pipe_screen *
mwv207_create_screen(struct mwv207_winsys *winsys);

#endif
