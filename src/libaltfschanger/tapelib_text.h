/*
**
**  AA_Copyright_BEGIN
**
**
**  Copyright 2026, 2027 Aurora Tape Project contributors. All rights reserved.
**
**  Redistribution and use in source and binary forms, with or without
**   modification, are permitted provided that the following conditions
**  are met:
**  1. Redistributions of source code must retain the above copyright
**     notice, this list of conditions and the following disclaimer.
**  2. Redistributions in binary form must reproduce the above copyright
**     notice, this list of conditions and the following disclaimer in the
**  documentation and/or other materials provided with the distribution.
**  3. Neither the name of the copyright holder nor the names of its
**     contributors may be used to endorse or promote products derived from
**     this software without specific prior written permission.
**
**  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
**  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
**  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
**  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
**  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
**  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
**  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
**  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
**  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
**  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
**  POSSIBILITY OF SUCH DAMAGE.
**
**
**  AA_Copyright_END
**
*************************************************************************************
**
** FILE NAME:       libaltfschanger/tapelib_text.h
**
** DESCRIPTION:     What tapelib_text.c gives the other files of the tape library: the texts of the
**                  tree and the reading of a request.
**
*************************************************************************************
*/

#ifndef __tapelib_text_h__
#define __tapelib_text_h__

#include "libaltfschanger/tapelib_internal.h"

const char *tl_volume_name(enum volume volume);
const char *tl_action_name(enum action action);
void tl_text_add(struct text *t, const char *fmt, ...);
void tl_json_open(struct text *t, const char *key);
void tl_json_close(struct text *t);
void tl_json_str(struct text *t, const char *key, const char *value);
void tl_json_int(struct text *t, const char *key, long long value);
void tl_json_null(struct text *t, const char *key);
void tl_json_time(struct text *t, const char *key, const struct ltfs_timespec *ts);
int tl_make_text(struct tapelib *tl, const struct where *w, struct text *t);
int tl_format_parse(const char *p, bool unformat, char *tape, size_t tape_size, struct format_opts *o);
int tl_check_parse(const char *p, bool rollback, char *tape, size_t tape_size, struct check_opts *o);

#endif /* __tapelib_text_h__ */
