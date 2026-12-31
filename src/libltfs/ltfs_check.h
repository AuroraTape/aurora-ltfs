/*
**
**  OA_Copyright_BEGIN
**
**
**  Copyright 2010, 2022 IBM Corp. All rights reserved.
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
**  OA_Copyright_END
**
*************************************************************************************
**
** FILE NAME:       ltfs_check.h
**
** DESCRIPTION:     Check, roll back and list the rollback points of an LTFS volume
**                  (see ltfs_check.c).
**
*************************************************************************************
*/

#ifndef __ltfs_check_h__
#define __ltfs_check_h__

#include <stdbool.h>

#include "ltfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** How the volume was found, or left */
enum ltfs_check_verdict {
	LTFS_CHECK_CONSISTENT = 0,  /**< Nothing was written to the medium */
	LTFS_CHECK_CORRECTED,       /**< The operation wrote to the medium and the volume is consistent */
	LTFS_CHECK_FAILED,          /**< The operation did not end; ltfs_check_result.stage says where */
};

/** Where an operation stopped. The return code of the function says why. */
enum ltfs_check_stage {
	LTFS_CHECK_DONE = 0,        /**< It did not stop */
	LTFS_CHECK_LABELS,          /**< Reading the labels */
	LTFS_CHECK_WORM_STATUS,     /**< Asking the drive whether the cartridge is WORM */
	LTFS_CHECK_WORM,            /**< Refused for the kind of the cartridge: WORM, or not WORM for a salvage */
	LTFS_CHECK_EOD_RECOVERY,    /**< Recovering a missing EOD */
	LTFS_CHECK_MOUNT,           /**< Mounting the volume */
	LTFS_CHECK_EOD_PRESENT,     /**< Refused: a salvage is for a cartridge that lost an EOD */
	LTFS_CHECK_CAPTURE,         /**< Preparing the capture of the indexes */
	LTFS_CHECK_TRAVERSE_IP,     /**< Listing the indexes of the index partition */
	LTFS_CHECK_TRAVERSE_DP,     /**< Listing the indexes of the data partition */
	LTFS_CHECK_FIND_IP,         /**< Looking for the rollback point from the index partition */
	LTFS_CHECK_FIND_DP,         /**< Looking for the rollback point on the data partition */
	LTFS_CHECK_NO_POINT,        /**< No index of the generation that was asked for */
	LTFS_CHECK_MANY_POINTS,     /**< More than one index of the generation that was asked for */
	LTFS_CHECK_READONLY,        /**< A partition cannot be written */
	LTFS_CHECK_APPEND_POSITION, /**< Setting where the index partition is written */
	LTFS_CHECK_ROLLBACK_DP,     /**< Writing the data partition of the rollback */
	LTFS_CHECK_ROLLBACK_IP,     /**< Writing the index partition of the rollback */
	LTFS_CHECK_BAD_POINT,       /**< The rollback point is on neither partition of the volume */
	LTFS_CHECK_REMOUNT,         /**< Mounting the volume after the rollback */
};

/** What an operation tells while it runs, through ltfs_check_opts.step */
enum ltfs_check_step {
	LTFS_CHECK_STEP_LABELS_READ,    /**< The labels are read. No detail. */
	LTFS_CHECK_STEP_LOCKED,         /**< The volume is locked, so no EOD is recovered. Detail: const int *, the lock */
	LTFS_CHECK_STEP_MOUNTED,        /**< A check has mounted the volume. No detail. */
	LTFS_CHECK_STEP_EOD_MISSING,    /**< A list goes on although both EODs are missing. No detail. */
	LTFS_CHECK_STEP_POINTS_BEGIN,   /**< The rollback points follow. No detail. */
	LTFS_CHECK_STEP_POINT,          /**< A rollback point. Detail: const struct ltfs_index_info * */
	LTFS_CHECK_STEP_WRONG_VERSION,  /**< An index of a version that is not supported stops the search. No detail. */
	LTFS_CHECK_STEP_SAVE_CURRENT,   /**< The latest index goes to the data partition, to keep the history. No detail. */
	LTFS_CHECK_STEP_TARGET,         /**< The rollback point is found. Detail: const struct ltfs_index_info * */
	LTFS_CHECK_STEP_FROM_IP,        /**< The rollback point is on the index partition. No detail. */
	LTFS_CHECK_STEP_FROM_DP,        /**< The rollback point is on the data partition. No detail. */
};

/** An index on the tape */
struct ltfs_index_info {
	unsigned int generation;        /**< Generation number written to tape, (unsigned int) -1 for a version
	                                     that is not supported */
	tape_position position;         /**< tape position of the index including partition */
	struct ltfs_timespec mod_time;  /**< time of last modification */
	struct tape_offset selfptr;     /**< self-pointer (where this index was recovered from tape) */
	struct tape_offset backptr;     /**< back pointer (to prior generation on data partition) */
	char *commit_message;           /**< commit message */
	struct ltfs_index_info *next;   /**< link to the next entry */
	int version;                    /**< version number of XML */
	char *creator;                  /**< creator string */
	char *volume_name;              /**< volume name */
	bool criteria_allow_update;     /**< criteria mutable? */
	const struct index_criteria *criteria; /**< index criteria. They belong to the index that the volume holds:
	                                     valid in the step callback, NULL in a list of a result */
};

struct ltfs_check_opts {
	bool deep_recovery;         /**< Check: recover a missing EOD */
	bool recover_blocks;        /**< Check: keep the blocks after the last index in _ltfs_lostandfound */
	unsigned int generation;    /**< Rollback: the generation to go back to. List: where the list ends, 0 for all */
	bool erase_history;         /**< Rollback: drop the indexes after the rollback point */
	bool dry_run;               /**< Rollback: find the rollback point and do not write it */
	int  traverse_mode;         /**< List: TRAVERSE_FORWARD or TRAVERSE_BACKWARD */
	bool salvage_points;        /**< List: from a WORM cartridge that lost an EOD */
	const char *capture_dir;    /**< List: write every index into this directory. NULL for no capture. */

	/** Called at the steps of an operation, by the thread that runs it. May be NULL. */
	void (*step)(enum ltfs_check_step step, struct ltfs_volume *vol, const void *detail, void *priv);
	void *priv;
};

/** Filled by every operation, whether it ends or not. To be released with ltfs_check_result_free(). */
struct ltfs_check_result {
	enum ltfs_check_verdict verdict;
	enum ltfs_check_stage   stage;
	bool labels_read;
	int  volume_lock;               /**< Lock of the volume, a mam_lockval_t */
	int  eod_ip, eod_dp;            /**< EOD_GOOD, EOD_MISSING or EOD_UNKNOWN before the operation */
	bool eod_recovered;             /**< An EOD that was missing was recovered */
	unsigned int generation_before; /**< Generation of the index that the first mount found, 0 when none was */
	unsigned int generation_after;  /**< Generation of the index that the volume has now, 0 when not known */
	bool current;                   /**< Rollback: the volume is at the generation that was asked for */
	int  readonly_ip, readonly_dp;  /**< 0 or the libaltfs error of ltfs_get_partition_readonly() after the
	                                     operation; 1 when not asked */
	struct ltfs_index_info *point;  /**< Rollback: the rollback point, with its commit message */
	struct ltfs_index_info *points; /**< List: the rollback points, in the order they were found */
	unsigned int n_points;
};

int  ltfs_check_volume(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
					   struct ltfs_volume *vol);
int  ltfs_rollback(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
				   struct ltfs_volume *vol);
int  ltfs_erase_history(const struct tape_offset *position, struct ltfs_volume *vol);
int  ltfs_list_rollback_points(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
							   struct ltfs_volume *vol);
void ltfs_check_result_free(struct ltfs_check_result *result);
void ltfs_index_info_free(struct ltfs_index_info *list);

#ifdef __cplusplus
}
#endif

#endif /* __ltfs_check_h__ */
