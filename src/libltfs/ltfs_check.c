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
** FILE NAME:       ltfs_check.c
**
** DESCRIPTION:     Check, roll back and list the rollback points of an LTFS volume.
**                  The body of altfsck, for any program that holds a volume: the
**                  functions return libaltfs error codes and a result, and print
**                  nothing but log messages.
**
*************************************************************************************
*/

#include <fcntl.h>
#include <sys/stat.h>

#include "ltfs.h"
#include "ltfs_internal.h"
#include "ltfs_check.h"
#include "tape.h"
#include "arch/time_internal.h"

/** What the callback of a traverse works with */
struct traverse_ctx {
	const struct ltfs_check_opts *opts;
	struct ltfs_check_result *result;
	struct ltfs_index_info **tail;      /**< Where the next rollback point of a list goes */
};

static void _step(const struct ltfs_check_opts *opts, enum ltfs_check_step step, struct ltfs_volume *vol,
				  const void *detail)
{
	if (opts->step)
		opts->step(step, vol, detail, opts->priv);
}

static void _result_init(struct ltfs_check_result *result)
{
	memset(result, 0, sizeof(*result));
	result->verdict = LTFS_CHECK_FAILED;
	result->volume_lock = UNLOCKED_MAM;
	result->eod_ip = result->eod_dp = EOD_UNKNOWN;
	result->readonly_ip = result->readonly_dp = 1;
}

/* The operation stops here. ret goes to the caller as it is. */
static int _stop(struct ltfs_check_result *result, enum ltfs_check_stage stage, int ret)
{
	result->verdict = LTFS_CHECK_FAILED;
	result->stage = stage;
	return ret;
}

/* What the volume is like now that the operation has ended */
static void _result_end(struct ltfs_check_result *result, struct ltfs_volume *vol)
{
	bool was_missing = (result->eod_ip == EOD_MISSING || result->eod_dp == EOD_MISSING);

	if (vol->index)
		result->generation_after = vol->index->generation;
	result->readonly_ip = ltfs_get_partition_readonly(ltfs_ip_id(vol), vol);
	result->readonly_dp = ltfs_get_partition_readonly(ltfs_dp_id(vol), vol);
	if (was_missing)
		result->eod_recovered =
			tape_check_eod_status(vol->device, ltfs_part_id2num(ltfs_ip_id(vol), vol)) == EOD_GOOD &&
			tape_check_eod_status(vol->device, ltfs_part_id2num(ltfs_dp_id(vol), vol)) == EOD_GOOD;
}

/* Load tape and read labels */
static int _read_labels(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
						struct ltfs_volume *vol)
{
	int ret;

	ret = ltfs_start_mount(false, vol);
	if (ret < 0) {
		/* ltfs_start_mount() already generated an appropriate error message */
		return ret;
	}

	result->labels_read = true;
	result->eod_ip = tape_check_eod_status(vol->device, ltfs_part_id2num(ltfs_ip_id(vol), vol));
	result->eod_dp = tape_check_eod_status(vol->device, ltfs_part_id2num(ltfs_dp_id(vol), vol));
	_step(opts, LTFS_CHECK_STEP_LABELS_READ, vol, NULL);

	return 0;
}

void ltfs_index_info_free(struct ltfs_index_info *list)
{
	struct ltfs_index_info *next, *cur;

	cur = list;

	while (cur) {
		next = cur->next;
		if (cur->commit_message)
			free(cur->commit_message);
		if (cur->creator)
			free(cur->creator);
		if (cur->volume_name)
			free(cur->volume_name);
		free(cur);
		cur = next;
	}

	return;
}

void ltfs_check_result_free(struct ltfs_check_result *result)
{
	if (! result)
		return;
	ltfs_index_info_free(result->point);
	ltfs_index_info_free(result->points);
	result->point = result->points = NULL;
	result->n_points = 0;
}

static struct ltfs_index_info* _add_list(struct ltfs_index_info *new, struct ltfs_index_info *list)
{
	struct ltfs_index_info *ret, *cur;

	if(!(list)) {
		ret = new;
	} else {
		cur = list;
		if (cur->generation > new->generation) {
			new->next = cur;
			ret = new;
		} else {
			while(cur->next != NULL) {
				if(cur->next->generation > new-> generation)
					break;
				cur = cur->next;
			}
			new->next = cur->next;
			cur->next = new;
			ret = list;
		}
	}

	return ret;
}

static struct ltfs_index_info * _make_new_index(struct ltfs_volume *vol)
{
	int ret;
	struct ltfs_index_info *new;

	new = calloc(1, sizeof(struct ltfs_index_info));
	if (!new) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return NULL;
	}

	new->next = NULL;
	new->generation     = ltfs_get_index_generation(vol);
	new->mod_time       = ltfs_get_index_time(vol);
	new->selfptr        = ltfs_get_index_selfpointer(vol);
	new->backptr        = ltfs_get_index_backpointer(vol);
	new->criteria = ltfs_get_index_criteria(vol);
	new->criteria_allow_update = ltfs_get_criteria_allow_update(vol);

	new->version = ltfs_get_index_version(vol);
	ret = ltfs_get_index_creator(&new->creator, vol);
	if (ret < 0) {
		ltfs_index_info_free(new);
		return NULL;
	}
	ret = ltfs_get_index_commit_message(&new->commit_message, vol);
	if (ret < 0) {
		ltfs_index_info_free(new);
		return NULL;
	}
	ret = ltfs_get_volume_name(&new->volume_name, vol);
	if (ret < 0) {
		ltfs_index_info_free(new);
		return NULL;
	}

	return new;
}

static int _num_of_index(struct ltfs_index_info *index)
{
	int num = 0;
	struct ltfs_index_info *cur = index;

	while (cur) {
		++num;
		cur = cur->next;
	}

	return num;
}

/**
 * Check a volume and repair what a mount with every recovery can repair.
 * The volume is loaded and its device is set up; it is not mounted when the function returns.
 * @param opts deep_recovery and recover_blocks, and the step callback
 * @param result filled in any case
 * @param vol the volume
 * @return 0, or a negative value with result->stage telling where the check stopped
 */
int ltfs_check_volume(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
					  struct ltfs_volume *vol)
{
	int ret;
	int vollock = UNLOCKED_MAM;

	CHECK_ARG_NULL(opts, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(result, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);
	_result_init(result);
	/* The verdict tells what this check wrote. The device may have been open, and
	 * written through, before: a drive of a tape library mount stays open. */
	tape_reset_medium_modified(vol->device);

	/* Load tape and read labels */
	ret = _read_labels(opts, result, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_LABELS, ret);

	ret = tape_get_cart_volume_lock_status(vol->device, &vollock);
	result->volume_lock = vollock;
	if (vollock != UNLOCKED_MAM) {
		_step(opts, LTFS_CHECK_STEP_LOCKED, vol, &vollock);
	} else if (opts->deep_recovery) {
		/* Performe EOD recovery, if deep_recovery option is set */
		bool is_worm;
		ret = tape_get_worm_status(vol->device, &is_worm);
		if (ret < 0)
			return _stop(result, LTFS_CHECK_WORM_STATUS, ret);

		if (is_worm)
			return _stop(result, LTFS_CHECK_WORM, -LTFS_WORM_DEEP_RECOVERY);

		/* Performe EOD simple recovery first */
		ltfs_recover_eod_simple(vol);
		/*
		 * Performe normal EOD recover procedure
		 * if EOD was recoverd in simple recovery this function does nothing.
		 */
		ret = ltfs_recover_eod(vol);
		if (ret < 0)
			return _stop(result, LTFS_CHECK_EOD_RECOVERY, ret);
		vol->ignore_wrong_version = true;
	}

	ret = ltfs_mount(true, true, opts->recover_blocks, true, 0, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_MOUNT, ret);

	result->generation_before = ltfs_get_index_generation(vol);
	_step(opts, LTFS_CHECK_STEP_MOUNTED, vol, NULL);
	ltfs_set_commit_message_reason(SYNC_CHECK, vol);
	ltfs_unmount(SYNC_CHECK, vol);

	_result_end(result, vol);
	/* Corrected only when the check wrote to the medium (an index, a recovered EOD) */
	result->verdict = tape_medium_modified(vol->device) ? LTFS_CHECK_CORRECTED : LTFS_CHECK_CONSISTENT;
	return 0;
}

static int _search_index_by_gen(struct ltfs_volume *vol, unsigned int target, void **list, void *priv)
{
	struct ltfs_index_info *new;
	const struct ltfs_check_opts *opts = priv;

	if (vol->index->generation == (unsigned int)-1) {
		_step(opts, LTFS_CHECK_STEP_WRONG_VERSION, vol, NULL);
		return -LTFS_UNSUPPORTED_INDEX_VERSION;
	}

	if(target == ltfs_get_index_generation(vol)) {
		new = _make_new_index(vol);
		if (!new)
			return -ENOMEM;

		*list = _add_list(new, *list);
		return 1; /* return 1 to stop searcing */
	}

	return 0;
}

/**
 * Drop the history after an index: put a file mark after it, where the rest of the partition
 * is then written over.
 * @param position where the index is
 * @param vol the volume
 * @return 0 or a negative value
 */
int ltfs_erase_history(const struct tape_offset *position, struct ltfs_volume *vol)
{
	int ret;
	struct tc_position pos;

	CHECK_ARG_NULL(position, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	ltfsmsg(ALB0292D, (int)position->partition, (unsigned long long)position->block);

	pos.partition = ltfs_part_id2num(position->partition, vol);
	pos.block = position->block;

	ret = tape_seek(vol->device, &pos);
	if (ret < 0)
		return ret;

	ltfsmsg(ALB0294D);
	ret = tape_spacefm(vol->device, 1);
	if (ret < 0) {
		ltfsmsg(ALB0295E, ret);
		return ret;
	}

	ltfsmsg(ALB0296D);
	ret = tape_spacefm(vol->device, -1);
	if (ret < 0) {
		ltfsmsg(ALB0297E, ret);
		return ret;
	}

	ret = tape_write_filemark(vol->device, 1, true, true, false);
	if (ret < 0) {
		ltfsmsg(ALB0298E, ret);
		return ret;
	}

	return 0;
}

static int _rollback_ip(struct ltfs_volume *vol, const struct ltfs_check_opts *opts, struct tape_offset *position)
{
	int ret;

	if (position)
		ltfsmsg(ALB0293D, "IP", (int)position->partition, (unsigned long long)position->block);

	if(opts->erase_history && position) {
		ret = ltfs_erase_history(position, vol);
		if (ret < 0)
			ltfsmsg(ALB0301E, ret);
	} else {
		ret = ltfs_write_index(ltfs_ip_id(vol), SYNC_ROLLBACK, LTFS_FULL_INDEX, vol);
		if (ret < 0)
			ltfsmsg(ALB0302E, ret);
	}

	return ret;
}

static int _rollback_dp(struct ltfs_volume *vol, const struct ltfs_check_opts *opts, struct tape_offset *position)
{
	int ret;

	ltfsmsg(ALB0293D, "DP", (int)position->partition, (unsigned long long)position->block);

	if(opts->erase_history && position) {
		ret = ltfs_erase_history(position, vol);
		if (ret < 0)
			ltfsmsg(ALB0299E, ret);
	} else {
		ltfs_set_commit_message_reason(SYNC_ROLLBACK, vol);
		ret = ltfs_write_index(ltfs_dp_id(vol), SYNC_ROLLBACK, LTFS_FULL_INDEX, vol);
		if (ret < 0)
			ltfsmsg(ALB0300E, ret);
	}

	return ret;
}

/* A partition that cannot be written stops a rollback; one that is short of space does not */
static int _rollback_writable(struct ltfs_volume *vol)
{
	int ret;

	ret = ltfs_get_partition_readonly(ltfs_ip_id(vol), vol);
	if (! ret || ret == -LTFS_NO_SPACE || ret == -LTFS_LESS_SPACE)
		ret = ltfs_get_partition_readonly(ltfs_dp_id(vol), vol);
	if (ret < 0 && ret != -LTFS_NO_SPACE && ret != -LTFS_LESS_SPACE) /* Try to roll back even in low space condition. */
		return ret;
	return 0;
}

/**
 * Take a volume back to an older generation of its index.
 * The volume is loaded and its device is set up. It is mounted when the function returns 0,
 * unless it was at the generation already (result->current).
 * @param opts generation, erase_history and dry_run, and the step callback
 * @param result filled in any case; result->point is the rollback point
 * @param vol the volume
 * @return 0, or another value with result->stage telling where the rollback stopped
 */
int ltfs_rollback(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
				  struct ltfs_volume *vol)
{
	int ret;
	struct ltfs_index *current, *target;
	struct tape_offset current_pos;
	bool is_worm;

	CHECK_ARG_NULL(opts, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(result, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);
	_result_init(result);

	/* Load tape and read labels */
	ret = _read_labels(opts, result, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_LABELS, ret);

	ret = tape_get_worm_status(vol->device, &is_worm);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_WORM_STATUS, ret);

	if (is_worm && ! opts->dry_run)
		return _stop(result, LTFS_CHECK_WORM, -LTFS_WORM_ROLLBACK);

	/* Attempt to mount a medium to confirm the consistency */
	ret = ltfs_mount(false, false, false, false, 0, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_MOUNT, ret);

	current = vol->index;
	current_pos = ltfs_get_index_selfpointer(vol);
	result->generation_before = current->generation;
	ltfsmsg(ALB0303D, ltfs_get_index_generation(vol),
			(int)current_pos.partition, (unsigned long long)current_pos.block);
	ltfs_set_commit_message_reason(SYNC_ROLLBACK, vol);
	ltfs_unmount(SYNC_ROLLBACK, vol);
	vol->index = NULL;

	/* Cartridge is concistent and genaration is latest. No operation is needed */
	if (opts->generation == current->generation) {
		result->current = true;
		result->generation_after = current->generation;
		result->verdict = LTFS_CHECK_CONSISTENT;
		return 0;
	}

	/* Find target index */
	ret = ltfs_traverse_index_backward(vol, ltfs_ip_id(vol), opts->generation, false,
									   _search_index_by_gen, (void *)(&(result->point)), (void *)opts);
	if (ret == -LTFS_NO_INDEX) {
		if (opts->erase_history) {
			ret = ltfs_traverse_index_forward(vol, ltfs_dp_id(vol), opts->generation, false,
											  _search_index_by_gen, (void *)(&(result->point)), (void *)opts);
			if (ret < 0)
				return _stop(result, LTFS_CHECK_FIND_DP, ret);
		} else {
			ret = ltfs_traverse_index_backward(vol, ltfs_dp_id(vol), opts->generation, false,
											   _search_index_by_gen, (void *)(&(result->point)), (void *)opts);
			if (ret != 0)
				return _stop(result, LTFS_CHECK_FIND_DP, ret);
		}
	} else if ( ret < 0)
		return _stop(result, LTFS_CHECK_FIND_IP, ret);

	/* Copy current index to data partition */
	target = vol->index;
	if (! opts->dry_run && !opts->erase_history) {
		struct tape_offset selfptr = ltfs_get_index_selfpointer(vol);
		_step(opts, LTFS_CHECK_STEP_SAVE_CURRENT, vol, NULL);
		ret = _rollback_writable(vol);
		if (ret < 0)
			return _stop(result, LTFS_CHECK_READONLY, ret);
		vol->index = current;
		ltfs_set_index_dirty(true, false, vol->index);
		/* The rollback goes on when this fails: the history is what is lost */
		_rollback_dp(vol, opts, &selfptr);
	}

	/* Roll back */
	if (! result->point)
		return _stop(result, LTFS_CHECK_NO_POINT, -LTFS_NO_INDEX);
	if (_num_of_index(result->point) != 1)
		return _stop(result, LTFS_CHECK_MANY_POINTS, -LTFS_MANY_INDEXES);

	_step(opts, LTFS_CHECK_STEP_TARGET, vol, result->point);

	if (! opts->dry_run) {
		ret = _rollback_writable(vol);
		if (ret < 0)
			return _stop(result, LTFS_CHECK_READONLY, ret);

		/* Set target index and append position */
		vol->index = target;
		if (! opts->erase_history)
			vol->index->generation = current->generation;
		ltfs_set_index_dirty(true, false, vol->index);

		/* no need to call set_ip_append_position becuase WORM cart cannot be rollbacked */
		ret = tape_set_append_position(
			vol->device, ltfs_part_id2num(ltfs_ip_id(vol), vol), current_pos.block - 1);
		if (ret < 0)
			return _stop(result, LTFS_CHECK_APPEND_POSITION, ret);

		if (result->point->selfptr.partition == ltfs_ip_id(vol)) {
			/* Recover from an index on index partition */
			_step(opts, LTFS_CHECK_STEP_FROM_IP, vol, NULL);
			ret = _rollback_dp(vol, opts, &(target->backptr));
			if (ret != 0)
				return _stop(result, LTFS_CHECK_ROLLBACK_DP, ret);
			ret = _rollback_ip(vol, opts, &(target->selfptr));
			if (ret != 0)
				return _stop(result, LTFS_CHECK_ROLLBACK_IP, ret);
		} else if (result->point->selfptr.partition == ltfs_dp_id(vol)) {
			/* Recover from an index on data partition */
			_step(opts, LTFS_CHECK_STEP_FROM_DP, vol, NULL);
			ret = _rollback_dp(vol, opts, &target->selfptr);
			if (ret != 0)
				return _stop(result, LTFS_CHECK_ROLLBACK_DP, ret);
			ret = _rollback_ip(vol, opts, NULL);
			if (ret != 0)
				return _stop(result, LTFS_CHECK_ROLLBACK_IP, ret);
		} else
			return _stop(result, LTFS_CHECK_BAD_POINT, -LTFS_UNEXPECTED_VALUE);
	}

	/* Check consistency after roll back and recovery if nessesary */
	ret = ltfs_mount(true, true, false, false, 0, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_REMOUNT, ret);

	_result_end(result, vol);
	result->verdict = LTFS_CHECK_CORRECTED;
	return 0;
}

/* A rollback point of a list: tell it, keep its index when they are captured, and remember it */
static int _point_found(struct ltfs_volume *vol, unsigned int target, void **list, void *priv)
{
	struct traverse_ctx *ctx = priv;
	struct ltfs_index_info *new;
	char *new_path = NULL;
	int ret;
	(void) target;
	(void) list;

	CHECK_ARG_NULL(priv, -LTFS_NULL_ARG);

	new = _make_new_index(vol);
	if (!new)
		return -ENOMEM;

	_step(ctx->opts, LTFS_CHECK_STEP_POINT, vol, new);

	/* Rename reading xml to official name */
	if (vol->index_cache_path_r && ctx->opts->capture_dir) {
		if (HAVE_BARCODE(vol))
			ret = asprintf(&new_path, "%s/%s-%d-%c.index.xml", ctx->opts->capture_dir, vol->label->barcode,
						   vol->index->generation, new->selfptr.partition);
		else
			ret = asprintf(&new_path, "%s/%s-%d-%c.index.xml", ctx->opts->capture_dir, vol->label->vol_uuid,
						   vol->index->generation, new->selfptr.partition);

		if (ret < 0) {
			ltfsmsg(ALC0002E, "ltfs_list_rollback_points: path");
		} else {
			ret = rename(vol->index_cache_path_r, new_path);
			if (ret < 0) {
				ltfsmsg(ALB0304W, vol->index_cache_path_r, new_path, errno);
			}
			free(new_path);
		}
	}

	/* The criteria belong to the index that the volume holds now, and the next one replaces it */
	new->criteria = NULL;
	*ctx->tail = new;
	ctx->tail = &new->next;
	ctx->result->n_points++;

	return 0;
}

static int _list_rollback_points_normal(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
										struct ltfs_volume *vol)
{
	struct traverse_ctx ctx = { opts, result, &result->points };
	int ret, fd = -1;

	/* Load tape and read labels */
	ret = _read_labels(opts, result, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_LABELS, ret);

	/* Attempt to mount a medium to confirm the consistency */
	ret = ltfs_mount(false, false, false, false, 0, vol);
	if (ret < 0) {
		if(ret == -LTFS_BOTH_EOD_MISSING)
			_step(opts, LTFS_CHECK_STEP_EOD_MISSING, vol, NULL);
		else
			return _stop(result, LTFS_CHECK_MOUNT, ret);
	} else
		result->generation_before = result->generation_after = ltfs_get_index_generation(vol);

	/* Configure index capturing */
	if (opts->capture_dir) {
		/* Confirm the directory and construct read cache path */
		ret = asprintf(&vol->index_cache_path_r, "%s/reading_index.xml", opts->capture_dir);

		if (ret > 0) {
			fd = open(vol->index_cache_path_r, O_WRONLY | O_BINARY | O_CREAT,
					  S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP);
			if (fd < 0) {
				ltfsmsg(ALB0305W, opts->capture_dir, errno);
				free(vol->index_cache_path_r);
				vol->index_cache_path_r = NULL;
			} else {
				ltfsmsg(ALB0306I, opts->capture_dir);
				close(fd);
				fd = -1;
			}
		} else {
			ltfsmsg(ALC0002E, "capture_dir");
			vol->index_cache_path_r = NULL;
			return _stop(result, LTFS_CHECK_CAPTURE, -LTFS_NO_MEMORY);
		}
	} else {
		ltfsmsg(ALB0307I);
	}

	_step(opts, LTFS_CHECK_STEP_POINTS_BEGIN, vol, NULL);

	/* read index from the index partition */
	if(opts->traverse_mode == TRAVERSE_FORWARD)
		ret = ltfs_traverse_index_forward(vol, ltfs_ip_id(vol), opts->generation, true,
										  _point_found, NULL, (void *)&ctx);
	else
		ret = ltfs_traverse_index_backward(vol, ltfs_ip_id(vol), opts->generation, true,
										   _point_found, NULL, (void *)&ctx);
	if (ret != 0)
		return _stop(result, LTFS_CHECK_TRAVERSE_IP, ret);

	/* read index from the data partition */
	if(opts->traverse_mode == TRAVERSE_FORWARD)
		ret = ltfs_traverse_index_forward(vol, ltfs_dp_id(vol), opts->generation, true,
										  _point_found, NULL, (void *)&ctx);
	else
		ret = ltfs_traverse_index_backward(vol, ltfs_dp_id(vol), opts->generation, true,
										   _point_found, NULL, (void *)&ctx);
	if (ret != 0)
		return _stop(result, LTFS_CHECK_TRAVERSE_DP, ret);

	result->verdict = LTFS_CHECK_CONSISTENT;
	return 0;
}

static int _list_rollback_points_no_eod(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
										struct ltfs_volume *vol)
{
	struct traverse_ctx ctx = { opts, result, &result->points };
	int ret;
	bool is_worm;

	/* Load tape and read labels */
	ret = _read_labels(opts, result, vol);
	if (ret < 0)
		return _stop(result, LTFS_CHECK_LABELS, ret);

	ret = tape_get_worm_status(vol->device, &is_worm);
	if (ret < 0 || !is_worm)
		return _stop(result, LTFS_CHECK_WORM, -LTFS_NONWORM_SALVAGE);

	/* Check EOD status to reject normal tape. */
	ret = ltfs_check_eod_status(vol);
	if (ret == 0)
		return _stop(result, LTFS_CHECK_EOD_PRESENT, -LTFS_SALVAGE_NOT_NEEDED);

	/* Read index from the data partition */
	/* We don't need to read IP because index in DP is always newer (or same) than IP in case of WORM */
	ret = ltfs_traverse_index_no_eod(vol, ltfs_dp_id(vol), opts->generation, true,
									  _point_found, NULL, (void *)&ctx);
	if (ret != 0)
		return _stop(result, LTFS_CHECK_TRAVERSE_DP, ret);

	result->verdict = LTFS_CHECK_CONSISTENT;
	return 0;
}

/**
 * List the indexes that a volume can be rolled back to, and capture them if asked.
 * The volume is loaded and its device is set up. Every rollback point is told through the
 * step callback when it is found, and the list of them is in result->points.
 * @param opts generation, traverse_mode, salvage_points and capture_dir, and the step callback
 * @param result filled in any case
 * @param vol the volume
 * @return 0, or another value with result->stage telling where the list stopped
 */
int ltfs_list_rollback_points(const struct ltfs_check_opts *opts, struct ltfs_check_result *result,
							  struct ltfs_volume *vol)
{
	CHECK_ARG_NULL(opts, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(result, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);
	_result_init(result);

	if (opts->salvage_points)
		return _list_rollback_points_no_eod(opts, result, vol);
	return _list_rollback_points_normal(opts, result, vol);
}
