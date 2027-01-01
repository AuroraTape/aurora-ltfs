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
** FILE NAME:       libaltfschanger/tapelib_state.h
**
** DESCRIPTION:     What tapelib_state.c gives the other files of the tape library: the state of
**                  the library, of a drive and of a cartridge from one snapshot of the tables.
**
*************************************************************************************
*/

#ifndef __tapelib_state_h__
#define __tapelib_state_h__

#include "libaltfschanger/tapelib_internal.h"

void tl_library_state(struct tapelib *tl, const struct changer_inventory *inv, struct tapelib_library_state *s);
void tl_drive_state(struct tapelib *tl, const struct changer_drive *d, const struct changer_inventory *inv,
					struct tapelib_drive_state *s);
void tl_tape_state(struct tapelib *tl, const struct changer_tape *tape, const struct changer_inventory *inv,
				   struct tapelib_tape_state *s);
int tl_state_read(struct tapelib *tl, int (*fill)(struct tapelib *, const struct changer_inventory *, void *),
				  void *arg);

#endif /* __tapelib_state_h__ */
