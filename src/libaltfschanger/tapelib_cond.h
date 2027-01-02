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
** FILE NAME:       libaltfschanger/tapelib_cond.h
**
** DESCRIPTION:     What tapelib_cond.c gives the other files of the tape library: the records of
**                  the cartridges and the drives, the kept decisions and the overall status.
**
*************************************************************************************
*/

#ifndef __tapelib_cond_h__
#define __tapelib_cond_h__

#include "libaltfschanger/tapelib_internal.h"

bool tl_condition_path(struct tapelib *tl, const char *barcode, char *path, size_t size);
bool tl_drive_condition_path(struct tapelib *tl, const char *serial, char *path, size_t size);
void tl_drive_record_read(struct tapelib *tl, const char *serial);
void tl_drives_records_read(struct tapelib *tl);
struct tape_rec *tl_tape_record(struct tapelib *tl, const char *barcode);
bool tl_tape_fits_drive(struct tapelib *tl, const struct drive *d, const char *barcode);
void tl_tape_judge_all(struct tapelib *tl);
bool tl_tape_judge_again(struct tapelib *tl, const char *barcode, struct ltfs_volume *vol);
bool tl_tape_is_unsupported(struct tapelib *tl, const char *barcode, bool *by_drive);
bool tl_tape_kind(struct tapelib *tl, const char *barcode, unsigned *cart_type, unsigned *density);
bool tl_tape_is_out(struct tapelib *tl, const char *barcode);
bool tl_tape_is_left_out(struct tapelib *tl, const char *barcode);
bool tl_tape_is_excluded(struct tapelib *tl, const struct changer_tape *tape);
int tl_tape_exclude(struct tapelib *tl, const char *barcode);
int tl_tape_use(struct tapelib *tl, const char *barcode);
void tl_drive_observe(struct tapelib *tl, struct drive *d, int result);
int tl_library_can_move(const struct changer_inventory *inv);
int tl_library_can_move_now(struct tapelib *tl);
enum tapelib_library_status tl_library_overall(struct tapelib *tl, const struct changer_inventory *inv);
enum tapelib_drive_status tl_drive_overall(const struct changer_drive *d, const struct drive *rec,
									const struct changer_inventory *inv);
bool tl_is_cleaning(const struct changer_tape *tape);
enum tapelib_tape_status tl_tape_overall(const struct changer_tape *tape, const struct ltfs_condition *c,
								   bool unsupported);
const char *tl_format_of_medium(unsigned cart_type, unsigned density);
const char *tl_format_of_barcode(const char *barcode);
void tl_tape_condition(struct tapelib *tl, const char *barcode, enum tapelib_volume volume, struct ltfs_condition *cond);
void tl_records_sweep(struct tapelib *tl);
void tl_decisions_save(struct tapelib *tl);
void tl_decisions_load(struct tapelib *tl);

#endif /* __tapelib_cond_h__ */
