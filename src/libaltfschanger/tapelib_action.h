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
** FILE NAME:       libaltfschanger/tapelib_action.h
**
** DESCRIPTION:     What tapelib_action.c gives the other files of the tape library: the actions on
**                  a drive and the checks before them.
**
*************************************************************************************
*/

#ifndef __tapelib_action_h__
#define __tapelib_action_h__

#include "libaltfschanger/tapelib_internal.h"

int tl_copy_args(const struct fuse_args *from, struct fuse_args *to);
int tl_drive_open(struct tapelib *tl, struct drive *d);
int tl_drive_close(struct tapelib *tl, struct drive *d);
bool tl_drive_action_has(const struct drive *d, const char *barcode);
bool tl_action_possible(struct tapelib *tl, const char *serial, enum tapelib_action action, const char *tape);
int tl_action_start(struct tapelib *tl, const char *serial, enum tapelib_action action, const char *tape);
int tl_check_into_drive(const struct changer_tape *tape, const struct changer_drive *drive,
							bool mount, int can_move);
int tl_check_request(struct tapelib *tl, const char *serial, bool rollback, const char *text);
int tl_format_request(struct tapelib *tl, const char *serial, bool unformat, const char *text);

#endif /* __tapelib_action_h__ */
