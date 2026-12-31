/*
**
**  AA_Copyright_BEGIN
**
**
**  Copyright 2026,      Aurora Tape Project contributors. All rights reserved.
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
** FILE NAME:       condition.h
**
** DESCRIPTION:     The condition record of a cartridge: what was learned about the medium and
**                  about the LTFS format on it while it was in a drive (see condition.c).
**
*************************************************************************************
*/

#ifndef __condition_h__
#define __condition_h__

#include <stdbool.h>
#include <stdint.h>

#include "ltfs.h"

#define CONDITION_SCHEMA 1

/** Space left on a partition, as libaltfs judges it */
enum condition_space {
	CONDITION_SPACE_OK,
	CONDITION_SPACE_LESS,   /**< Past the programmable early warning: no room for new data */
	CONDITION_SPACE_NONE,   /**< Past the early warning */
};

/**
 * The record. The values are those of their sources, without a judgment on them: what they
 * mean for the user is worked out by whoever shows the cartridge.
 */
struct ltfs_condition {
	/* "ltfsformat": the LTFS format on the tape, from libaltfs. Not observed when the
	 * time is zero. */
	struct ltfs_timespec format_observed;
	int      mount_result;      /**< Of the last ltfs_mount(): 0 or a libaltfs error code */
	int      lock;              /**< Volume lock, a mam_lockval_t */
	enum condition_space dp_space, ip_space;
	int      write_failed;      /**< Error code of a write or an index that failed and was not a write perm:
	                                 the index in memory is ahead of the tape and cannot be written */
	bool     in_service;        /**< Between the end of ltfs_mount() and the end of ltfs_unmount() */
	bool     unmounted;         /**< unmount_result is of the mount the record describes */
	int      unmount_result;    /**< Of ltfs_unmount(): 0 or a libaltfs error code */
	char     label_barcode[8];  /**< Volume serial of the LTFS label */
	char     volume_uuid[40];
	uint64_t generation;        /**< Of the index the volume has */
	uint64_t valid_blocks;

	/* "media": the medium, from the tape backend. Not observed when the time is zero. */
	struct ltfs_timespec media_observed;
	unsigned cart_type, density;
	int      encrypted;         /**< 1 encrypted, -1 plain, 0 unknown */
	bool     worm;
	unsigned write_protect;     /**< Bits of enum volumelock_status that are of the medium */
	bool     capacity_known;
	uint64_t total_dp, remaining_dp, total_ip, remaining_ip;   /**< MiB, as the backend returns them */
	uint64_t tape_alert;        /**< Every flag seen since the record began */
	char     mam_barcode[TC_MAM_BARCODE_SIZE + 1];  /**< The barcode attribute of the cartridge memory
	                                 (0x0806), which a format writes; "" when there is none */
	unsigned read_errors;       /**< Reads that ended with a medium error. Never reset here. */
	struct ltfs_timespec last_read_error;
};

/**
 * The record of a drive: what went wrong in it, whatever cartridge it held. It is a file of
 * its own, written by the process that holds the drive, so that an error that happens while
 * a volume is served reaches whoever shows the drive.
 */
struct ltfs_drive_condition {
	int      error;             /**< Error code of the last operation that failed because of the drive itself */
	struct ltfs_timespec error_time;
	unsigned read_errors;       /**< Reads in this drive that ended with a medium error */
	struct ltfs_timespec last_read_error;
};

/* For the holder of the drive */
int  ltfs_set_condition_file(const char *path, struct ltfs_volume *vol);
int  ltfs_set_drive_condition_file(const char *path, struct ltfs_volume *vol);

/* For the reader of a record */
int  ltfs_condition_read(const char *path, struct ltfs_condition *cond);
const char *ltfs_condition_lock_name(int lock);
const char *ltfs_condition_space_name(enum condition_space space);
const char *ltfs_condition_write_protect_name(unsigned write_protect);
int  ltfs_condition_print(char *buf, size_t size, const struct ltfs_condition *cond);
bool ltfs_condition_is_device_error(int code);
int  ltfs_drive_condition_read(const char *path, struct ltfs_drive_condition *cond);
int  ltfs_drive_condition_write(const char *path, const struct ltfs_drive_condition *cond);

/* Called by libaltfs where the values change */
void condition_loaded(struct ltfs_volume *vol);
void condition_formatted(struct ltfs_volume *vol);
void condition_mounted(int ret, struct ltfs_volume *vol);
void condition_unmounted(int ret, struct ltfs_volume *vol);
void condition_index_result(int ret, struct ltfs_volume *vol);
void condition_space_check(struct ltfs_volume *vol);
void condition_read_error(struct ltfs_volume *vol);
void condition_device_error(int ret, struct ltfs_volume *vol);

#endif /* __condition_h__ */
