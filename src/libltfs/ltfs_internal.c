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
** COMPONENT NAME:  IBM Linear Tape File System
**
** FILE NAME:       ltfs_internal.c
**
** DESCRIPTION:     Implements private core libltfs functions.
**
** AUTHORS:         Brian Biskeborn
**                  IBM Almaden Research Center
**                  bbiskebo@us.ibm.com
**
**                  Atsushi Abe
**                  IBM Tokyo Lab., Japan
**                  piste@jp.ibm.com
**
*************************************************************************************
*/

#include "ltfs.h"
#include "ltfs_internal.h"
#include "libltfs/ltfslogging.h"
#include "tape.h"
#include "fs.h"
#include "xml_libltfs.h"
#include "label.h"
#include "dcache.h"
#include "index_criteria.h"
#include "arch/time_internal.h"
#include "libltfs/arch/osx/osx_string.h"
#include "iosched.h"
#include "volume_fsops.h"
#include "xattr.h"
#include "inc_journal.h"

/**
 * Allocate an empty LTFS index.
 * @param[out] index The newly allocated index.
 * @param vol LTFS volume structure this index will be used with. This parameter is used to set
 *            a pointer from the index's dentries back to the volume. It may be NULL if that
 *            pointer is not needed.
 * @return 0 on success or a negative value on error.
 */
int ltfs_index_alloc(struct ltfs_index **index, struct ltfs_volume *vol)
{
	int ret;
	struct ltfs_index *newindex;

	CHECK_ARG_NULL(index, -LTFS_NULL_ARG);
	/* 'vol' is allowed to be NULL */

	newindex = calloc(1, sizeof(struct ltfs_index));
	if (!newindex) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	ret = ltfs_mutex_init(&newindex->dirty_lock);
	if (ret) {
		ltfsmsg(ALB0068E, ret);
		ltfs_index_free(&newindex);
		return -ret;
	}

	ret = ltfs_mutex_init(&newindex->refcount_lock);
	if (ret) {
		ltfsmsg(ALB0068E, ret);
		ltfs_index_free(&newindex);
		return -ret;
	}

	ret = ltfs_mutex_init(&newindex->rename_lock);
	if (ret) {
		ltfsmsg(ALB0068E, ret);
		ltfs_index_free(&newindex);
		return -ret;
	}

	newindex->generation = 0;
	newindex->refcount = 1;
	newindex->uid_number = 1;
	newindex->version = LTFS_INDEX_VERSION;
	newindex->write_version = LTFS_INDEX_VERSION;

	newindex->root = fs_allocate_dentry(NULL, "/", NULL, true, false, false, newindex);
	if (! newindex->root) {
		ltfsmsg(ALB0069E);
		ltfs_index_free(&newindex);
		return -LTFS_NO_MEMORY;
	}
	newindex->root->link_count++; /* Root dentry has an extra link from its implicit parent */
	newindex->root->vol = vol;

	newindex->symerr_count = 0;
	newindex->symlink_conflict = NULL;

	*index = newindex;
	return 0;
}

void _ltfs_index_free(bool force, struct ltfs_index **index)
{
	size_t i;

	if (! index || ! *index)
		return;

	ltfs_mutex_lock(&(*index)->refcount_lock);
	(*index)->refcount--;
	if ((*index)->refcount == 0 || force) {
		ltfs_mutex_unlock(&(*index)->refcount_lock);
		ltfs_mutex_destroy(&(*index)->refcount_lock);

		if ((*index)->root)
			fs_release_dentry((*index)->root);
		ltfs_mutex_destroy(&(*index)->dirty_lock);
		ltfs_mutex_destroy(&(*index)->rename_lock);

		if ((*index)->tag_count > 0) {
			for (i=0; i<(*index)->tag_count; ++i)
				free((*index)->preserved_tags[i]);
			free((*index)->preserved_tags);
		}
		index_criteria_free(&((*index)->original_criteria));
		index_criteria_free(&((*index)->index_criteria));
		if ((*index)->commit_message)
			free((*index)->commit_message);
		if ((*index)->volume_name.name)
			free((*index)->volume_name.name);
		if ((*index)->creator)
			free((*index)->creator);
		if ((*index)->symerr_count > 0)
			free((*index)->symlink_conflict);
		free(*index);
		*index = NULL;
	} else
		ltfs_mutex_unlock(&(*index)->refcount_lock);
}

/**
 * Read label from a tape, storing the information in a volume structure.
 * @param vol the volume
 * @return 0 on success or a negative value on error.
 */
int ltfs_read_labels(bool trial, struct ltfs_volume *vol)
{
	int ret;
	struct ltfs_label *label0 = NULL, *label1 = NULL;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	ret = label_alloc(&label0);
	if (ret < 0) {
		ltfsmsg(ALB0070E, ret);
		goto out_free;
	}
	ret = label_alloc(&label1);
	if (ret < 0) {
		ltfsmsg(ALB0070E, ret);
		goto out_free;
	}

	ret = ltfs_read_one_label(0, label0, vol);
	if (ret < 0) {
		if (! trial || ret != -LTFS_LABEL_INVALID)
			ltfsmsg(ALB0071E, ret);
		goto out_free;
	}
	ret = ltfs_read_one_label(1, label1, vol);
	if (ret < 0) {
		if (! trial || ret != -LTFS_LABEL_INVALID)
			ltfsmsg(ALB0072E, ret);
		goto out_free;
	}

	/* Check labels for consistency */
	ret = label_compare(label0, label1);
	if (ret < 0) {
		if (! trial || ret != -LTFS_LABEL_MISMATCH)
			ltfsmsg(ALB0073E, ret);
		goto out_free;
	}

	/* Clear label */
	if (vol->label->creator)
		free(vol->label->creator);

	/* Store label data in the supplied volume */
	vol->label->creator = label0->creator;
	label0->creator = NULL;
	strncpy(vol->label->barcode, label0->barcode, 6);
	vol->label->barcode[6] = '\0';
	strncpy(vol->label->vol_uuid, label0->vol_uuid, 36);
	vol->label->vol_uuid[36] = '\0';
	vol->label->format_time = label0->format_time;
	vol->label->blocksize = label0->blocksize;
	vol->label->enable_compression = label0->enable_compression;
	vol->label->partid_dp = label0->partid_dp;
	vol->label->partid_ip = label0->partid_ip;
	vol->label->part_num2id[0] = label0->this_partition;
	vol->label->part_num2id[1] = label1->this_partition;
	vol->label->version = label0->version;

out_free:
	if (label0)
		label_free(&label0);
	if (label1)
		label_free(&label1);

	return ret;
}

/**
 * Read one label from the given partition.
 * @param partition partition to read label from
 * @param label structure to populate with label contents
 * @param vol LTFS volume
 */
int ltfs_read_one_label(tape_partition_t partition, struct ltfs_label *label,
	struct ltfs_volume *vol)
{
	int ret;
	char *buf = NULL;
	unsigned int bufsize;
	struct tc_position seekpos;
	ssize_t nread;
	char ansi_sig[5];
	bool too_long = false, ansi_valid = false;

	ret = tape_get_max_blocksize(vol->device, &bufsize);
	if (ret < 0) {
		ltfsmsg(ALP0110E, "read label", ret);
		return ret;
	}

	if (bufsize < LTFS_LABEL_MAX) {
		ltfsmsg(ALB0250E, bufsize);
		return -LTFS_SMALL_BLOCKSIZE;
	} else
		bufsize = LTFS_LABEL_MAX;

	buf = calloc(1, bufsize + LTFS_CRC_SIZE);
	if (!buf) {
		ltfsmsg(ALC0002E, "ltfs_read_one_label: buffer");
		return -LTFS_NO_MEMORY;
	}

	/* seek to start of the partition */
	seekpos.partition = partition;
	seekpos.block = 0;
	ret = tape_seek(vol->device, &seekpos);
	if (ret < 0) {
		ltfsmsg(ALB0074E, ret, (unsigned long)partition);
		/* Simple heuristic to detect an unpartitioned tape: seeking to partition 1 fails.
		 * Note that the seek may fail for other reasons, which can't currently be distinguished
		 * by looking at the backend return codes. */
		if (ret <= -LTFS_ERR_MIN && partition == 1)
			ret = -LTFS_NOT_PARTITIONED;
		goto out_free;
	}

	/* read ANSI label */
	memset(buf, 0, 81);
	nread = tape_read(vol->device, buf, (size_t)bufsize, true, vol->kmi_handle);
	if (nread < 0) {
		ltfsmsg(ALB0075E, (int)nread);
		if (nread == -EDEV_EOD_DETECTED || nread == -EDEV_RECORD_NOT_FOUND)
			ret = -LTFS_LABEL_INVALID;
		else
			ret = nread;
		goto out_free;
	} else if (nread < 80) {
		ltfsmsg(ALB0076E, (int)nread);
		ret = -LTFS_LABEL_INVALID;
		goto out_free;
	} else if (nread > 80) {
		ltfsmsg(ALB0078E, (int)nread);
		too_long = true;
	}

	memcpy(label->barcode, buf+4, 6);
	label->barcode[6] = 0x00;

	/* check for LTFS signature */
	memcpy(ansi_sig, buf+24, 4);
	ansi_sig[4] = '\0';
	if (strcmp(ansi_sig, "LTFS")) {
		ltfsmsg(ALB0077E);
		ret = -LTFS_LABEL_INVALID;
		goto out_free;
	}
	ansi_valid = true;

	/* Check for file mark after ANSI label */
	nread = tape_read(vol->device, buf, (size_t)bufsize, true, vol->kmi_handle);
	if (nread < 0) {
		ltfsmsg(ALB0134E, (int)nread);
		if (nread == -EDEV_EOD_DETECTED)
			ret = -LTFS_LABEL_INVALID;
		else
			ret = nread;
		goto out_free;
	} else if (nread > 0) {
		/* no file mark after ANSI label */
		ltfsmsg(ALB0135E);
		ret = -LTFS_LABEL_INVALID;
		goto out_free;
	}

	/* Read XML label */
	nread = tape_read(vol->device, buf, (size_t)bufsize, true, vol->kmi_handle);
	if (nread < 0) {
		ltfsmsg(ALB0079E, (int)nread);
		if (nread == -EDEV_EOD_DETECTED)
			ret = -LTFS_LABEL_INVALID;
		else
			ret = nread;
		goto out_free;
	}
	ret = xml_label_from_mem(buf, nread, label);
	if (ret < 0) {
		ltfsmsg(ALB0080E, ret);
		goto out_free;
	}

	/* check for trailing file mark */
	nread = tape_read(vol->device, buf, (size_t)bufsize, true, vol->kmi_handle);
	if (nread < 0) {
		ltfsmsg(ALB0081E, (int)nread);
		if (nread == -EDEV_EOD_DETECTED)
			ret = -LTFS_LABEL_INVALID;
		else
			ret = nread;
		goto out_free;
	} else if (nread > 0) {
		/* no file mark after XML label */
		ltfsmsg(ALB0082E);
		ret = -LTFS_LABEL_INVALID;
		goto out_free;
	}

	ret = 0;

out_free:
	free(buf);

	if (ret && too_long && ansi_valid)
		return -LTFS_LABEL_POSSIBLE_VALID;

	return ret;
}

/**
 * Read an index file from tape at the current position, storing the result in the given volume.
 * The volume structure must already contain valid label data (blocksize and volume UUID).
 * This function does not read over another file mark
 * @param eod_pos EOD position for current partition, or 0 to assume that EOD will not be
 *                encountered during parsing.
 * @param recover_symlink recover symlink conflict
 * @param skip_dir skip parsing directory
 * @param vol the volume
 * @return 0 on success, 1 if index file does not end with a file mark (but is otherwise valid),
 *         or a negative value on error.
 */
int ltfs_read_index(uint64_t eod_pos, bool recover_symlink, bool skip_dir, struct ltfs_volume *vol)
{
	int ret, ret_sym;
	struct tc_position pos;
	bool end_fm = true;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	ret = tape_get_position(vol->device, &pos);
	if (ret < 0) {
		ltfsmsg(ALB0083E, ret);
		return ret;
	}

	ltfs_index_free(&vol->index);
	ret = ltfs_index_alloc(&vol->index, vol);
	if (ret < 0) {
		ltfsmsg(ALB0136E, ret);
		return ret;
	}

	/* Parse and validate the schema */
	ret = xml_schema_from_tape(eod_pos, skip_dir, vol);
	if ( vol->index->symerr_count ) {
		if ( recover_symlink ) {
			ret_sym = ltfs_split_symlink( vol );
			if (ret_sym < 0) {
				ret = ret_sym;
			} else if (ret == -LTFS_SYMLINK_CONFLICT) {
				ret = 0;
			}
		} else {
			ltfsmsg(ALB0147E);
		}
		free( vol->index->symlink_conflict );
		vol->index->symerr_count = 0;
	}

	if (ret < 0) {
		ltfsmsg(ALB0084W, ret);
		return ret;
	} else if (ret == LTFS_NO_TRAIL_FM)
		end_fm = false;

	/* The volume keeps its format version: write the indexes at the version read */
	vol->index->write_version = ltfs_index_write_version(vol->label ? vol->label->version : 0,
														 vol->index->version);

	/* check volume UUID */
	if (strncmp(vol->index->vol_uuid, vol->label->vol_uuid, 36)) {
		ltfsmsg(ALB0085W);
		return -LTFS_INDEX_INVALID;
	}

	/* check self pointer */
	if (vol->index->selfptr.partition != vol->label->part_num2id[pos.partition] ||
		vol->index->selfptr.block != pos.block) {
		ltfsmsg(ALB0086W);
		return -LTFS_INDEX_INVALID;
	}

	/* basic back pointer checks */
	if (vol->index->backptr.partition != 0 &&
		vol->index->backptr.partition != vol->label->partid_dp) {
		ltfsmsg(ALJ0034E);
		return -LTFS_INDEX_INVALID;
	} else if (vol->index->backptr.partition == vol->index->selfptr.partition &&
		vol->index->selfptr.block != 5 &&
		vol->index->backptr.block != vol->index->selfptr.block &&
		vol->index->backptr.block >= vol->index->selfptr.block - 2 ) {
		ltfsmsg(ALJ0034E);
		return -LTFS_INDEX_INVALID;
	} else if (vol->index->backptr.partition != 0 && vol->index->backptr.block < 5) {
		ltfsmsg(ALJ0034E);
		return -LTFS_INDEX_INVALID;
	}

	/* space forward 1 FM if possible */
	if (end_fm) {
		ret = tape_spacefm(vol->device, 1);
		if (ret < 0) {
			ltfsmsg(ALB0087E, ret);
			return ret;
		}
	}

	return end_fm ? 0 : 1;
}

/**
 * Read an index file from file, storing the result in the given volume.
 *
 * @param filename file name of index
 * @param recover_symlink recover symlink conflict
 * @param vol the volume
 * @return 0 on success, or a negative value on error.
 */
int ltfs_read_indexfile(char* filename, bool recover_symlink, struct ltfs_volume *vol)
{
	int ret, ret_sym;

	ltfs_index_free(&vol->index);
	ret = ltfs_index_alloc(&vol->index, vol);
	if (ret < 0) {
		ltfsmsg(ALB0136E, ret);
		return ret;
	}

	/* Parse and validate the schema */
	ret = xml_schema_from_file(filename, vol->index, vol);
	if (ret == 0)
		vol->index->write_version = ltfs_index_write_version(vol->label ? vol->label->version : 0,
															 vol->index->version);
	if ( vol->index->symerr_count ) {
		if ( recover_symlink ) {
			ret_sym = ltfs_split_symlink( vol );
			if (ret_sym < 0) {
				ret = ret_sym;
			} else if (ret == -LTFS_SYMLINK_CONFLICT) {
				ret = 0;
			}
		} else {
			ltfsmsg(ALB0147E);
		}
		free( vol->index->symlink_conflict );
		vol->index->symerr_count = 0;
	}

	if (ret < 0) {
		ltfsmsg(ALB0084W, ret);
	}

	return ret;
}

/**
 * Returns true iff a given char corresponds to a valid logical partition ID.
 */
bool ltfs_is_valid_partid(char id)
{
	return (id >= 'a' && id <= 'z');
}

#define check_err(cmd, msgid, label) \
	do { \
		ret = (cmd); \
		if (ret < 0) { \
			ltfsmsg(msgid, ret); \
			goto label; \
		} \
	} while (0)

/**
 * Search a partition for the latest index file.
 * @param partition partition to search
 * @param eod_pos on success, the EOD position on the partition
 * @param index_end_pos on success, the next block number after the end of the index file.
 * @param fm_after outputs true if the index file is correctly closed by a file mark. Undefined
 *                 if no index file is found.
 * @param blocks_after outputs true if the index file is not at EOD. Undefined if no index
 *                     file is found.
 * @param vol LTFS volume
 * @return 0 on success, 1 if no index was found, or a negative value on error.
 */
int ltfs_seek_index(char partition, tape_block_t *eod_pos, tape_block_t *index_end_pos,
	bool *fm_after, bool *blocks_after, bool recover_symlink, struct ltfs_volume *vol)
{
	int ret;
	struct tc_position eod, pos;
	bool have_index = false, keep_seeking = false;
	struct tc_coherency *coh;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(eod_pos, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(fm_after, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(blocks_after, -LTFS_NULL_ARG);

	/* find EOD */
	check_err(tape_seek_eod(vol->device, ltfs_part_id2num(partition, vol)), ALB0088E, out);
	check_err(tape_get_position(vol->device, &eod), ALB0089E, out);
	*eod_pos = eod.block;
	if (eod.block <= 4) { /* nothing on the partition except the label */
		return 1;
	}

	/* space back to the first candidate index file location */
	check_err(tape_spacefm(vol->device, -1), ALB0090E, out);
	check_err(tape_get_position(vol->device, &pos), ALB0089E, out);
	if (pos.block == 3) { /* is this the end of the label? */
		return 1;
	} else if (pos.block == eod.block - 1)
		check_err(tape_spacefm(vol->device, -1), ALB0090E, out);

	while (! have_index) {
		/* did we reach the end of the partition label? */
		check_err(tape_get_position(vol->device, &pos), ALB0089E, out);
		if (pos.block == 3) {
			return 1;
		}

		/* try to read an index file */
		check_err(tape_spacefm(vol->device, 1), ALB0091E, out);
		ret = ltfs_read_index(*eod_pos, recover_symlink, false, vol);
		if (ret < 0) { /* no index file found: go back 2 file marks and try again */
			ltfsmsg(ALB0093D);

			keep_seeking = false;
			switch (ret) {
				/* Stop seeking index when specific error happens */
				case -LTFS_NO_MEMORY:
				case -LTFS_ICU_ERROR:
				case -LTFS_INVALID_PATH:
				case -LTFS_NAMETOOLONG:
					ltfsmsg(ALB0260E, ret);
					break;
				/* Keep seeking index when ignoring wring version index */
				case -LTFS_UNSUPPORTED_INDEX_VERSION:
					if (vol->ignore_wrong_version)
						keep_seeking = true;
					break;
				/* Otherwise keep seeking index */
				default:
					keep_seeking = true;
					break;
			}

			if (keep_seeking)
				check_err(tape_spacefm(vol->device, -2), ALB0092E, out);
			else
				goto out;

		} else if (ret == 0 || ret == 1) { /* found an index file */
			have_index = true;
			*fm_after = (ret == 0);
			check_err(tape_get_position(vol->device, &pos), ALB0089E, out);
			*index_end_pos = pos.block;
			*blocks_after = ! (pos.block == eod.block);
		} else {
			/* Unexpected return codes */
			/* TODO: Need to add a message */
			goto out;
		}
	}

	/* Check that partition searched is correct */
	if (partition != vol->index->selfptr.partition) {
		ltfsmsg(ALB0149E, partition, vol->index->selfptr.partition);
		return -LTFS_INDEX_INVALID;
	}

	if (partition == ltfs_ip_id(vol))
		coh = &vol->ip_coh;
	else
		coh = &vol->dp_coh;
	strcpy(coh->uuid, vol->label->vol_uuid);
	coh->count = vol->index->generation;
	coh->set_id = vol->index->selfptr.block;

out:
	return ret;
}

/**
 * Perform a basic sanity check on the extents in an index structure. It checks that each extent's
 * blocks fall in an appropriate range (not in the label or past EOD).
 * @param d dentry to check. Its children are checked recursively.
 * @param ip_eod index partition EOD
 * @param dp_eod data partition EOD
 * @param vol LTFS volume. The label field must be populated with a block size and partition map.
 * @return 0 on success or a negative value on error.
 */
int _ltfs_check_extents(struct dentry *d, tape_block_t ip_eod, tape_block_t dp_eod,
	struct ltfs_volume *vol)
{
	int ret;
	struct extent_info *ext;
	tape_block_t ext_lastblock;
	struct name_list *list, *tmp;

	if (d->isdir && HASH_COUNT(d->child_list) != 0) {
		HASH_ITER(hh, d->child_list, list, tmp) {
			ret = _ltfs_check_extents(list->d, ip_eod, dp_eod, vol);
			if (ret < 0)
				return ret;
		}

	} else if (! TAILQ_EMPTY(&d->extentlist)) {
		TAILQ_FOREACH(ext, &d->extentlist, list) {
			ext_lastblock = ext->start.block + ext->bytecount / vol->label->blocksize;
			ext_lastblock += (ext->bytecount % vol->label->blocksize > 0) ? 1 : 0;
			if (ext->start.block < 4)
				return -LTFS_INDEX_INVALID;
			if ((ext->start.partition == vol->label->partid_ip && ext_lastblock >= ip_eod) ||
				(ext->start.partition == vol->label->partid_dp && ext_lastblock >= dp_eod))
				return -LTFS_INDEX_INVALID;
		}
	}

	return 0;
}

/**
 * Perform a quick check that the two given index files form a sane pointer chain. If necessary,
 * trace back to their common ancestor to verify that the back pointers are sane. This function
 * does NOT perform complete (or even extensive) verification.
 *  - It will not check for arbitrary breaks in the pointer chain.
 *  - It will not walk the back pointer chain past the common ancestor of the given index files.
 *  - It assumes that the basic checks performed by ltfs_read_index have passed.
 * @param ip index index file from the index partition, or NULL if none is available
 * @param dp_index index file from the data partition, or NULL if none is available
 * @param vol LTFS volume
 * @return 0 if IP index file is newer, 1 if DP index file is newer, 2 if both index files
 *         are NULL, or a negative value on error.
 */
int _ltfs_check_pointers(struct ltfs_index *ip_index, struct ltfs_index *dp_index,
	struct ltfs_volume *vol)
{
	int ret;
	tape_block_t ip_backptr, dp_backptr;
	struct tc_position seekpos;

	if (! ip_index) {
		if (dp_index) {
			/* DP index file is newer */
			return 1;
		} else {
			/* no index files, so nothing to do */
			return 2;
		}
	}

	if (! dp_index) {
		if (ip_index->backptr.partition != 0) {
			/* IP backpointer to nonexistent DP index file */
			ltfsmsg(ALB0094E);
			return -LTFS_INDEX_INVALID;
		} else {
			/* IP index file is newer */
			return 0;
		}

	/* have both index files */
	} else {
		if (ip_index->generation >= dp_index->generation &&
			ip_index->backptr.partition == dp_index->selfptr.partition &&
			ip_index->backptr.block == dp_index->selfptr.block) {
			/* IP index file is newer */
			return 0;
		} else if (ip_index->generation > dp_index->generation) {
			/* IP backpointer doesn't match DP index file */
			ltfsmsg(ALB0095E);
			return -LTFS_INDEX_INVALID;
		} else if (ip_index->generation == dp_index->generation &&
				   ip_index->backptr.partition == 0) {
			/* DP index file is newer */
			return 1;
		} else {
			/* Check only one previous back pinter */
			dp_backptr = dp_index->backptr.block;
			ip_backptr = ip_index->backptr.block;
			seekpos.partition = ltfs_part_id2num(vol->label->partid_dp, vol);
			if (dp_backptr > ip_backptr) {
				seekpos.block = dp_backptr;
				ret = tape_seek(vol->device, &seekpos);
				if (ret < 0)
					return ret;
				ret = ltfs_read_index(0, false, true, vol);
				if (ret < 0)
					return ret;
				dp_backptr = vol->index->backptr.block;
				if (ip_index->backptr.partition == 0 &&
					vol->index->generation < ip_index->generation) {
					/* IP index file is missing its back pointer */
					ltfsmsg(ALB0096E);
					ltfs_index_free(&vol->index);
					return -LTFS_INDEX_INVALID;
				}
				ltfs_index_free(&vol->index);
			}
			/* DP index file is newer */
			return 1;
		}
	}
}

void _ltfs_last_ref(struct dentry *d, tape_block_t *dp_last, tape_block_t *ip_last,
	struct ltfs_volume *vol)
{
	struct extent_info *ext;
	tape_block_t ext_lastblock;
	struct name_list *list, *tmp;

	if (d->isdir && HASH_COUNT(d->child_list) != 0) {
		HASH_ITER(hh, d->child_list, list, tmp) {
			_ltfs_last_ref(list->d, dp_last, ip_last, vol);
		}

	} else if (! TAILQ_EMPTY(&d->extentlist)) {
		TAILQ_FOREACH(ext, &d->extentlist, list) {
			ext_lastblock = ext->start.block + ext->bytecount / vol->label->blocksize;
			ext_lastblock += (ext->bytecount % vol->label->blocksize > 0) ? 1 : 0;
			if (ext->start.partition == vol->label->partid_ip && ext_lastblock > *ip_last)
				*ip_last = ext_lastblock;
			else if (ext->start.partition == vol->label->partid_dp && ext_lastblock > *dp_last)
				*dp_last = ext_lastblock;
		}
	}
}

/**
 * Read the given partition, placing each discovered extent into
 * /_ltfs_lostandfound/partitionN_blockM. Here N is the partition number and M is the block
 * where the extent starts.
 * @return 0 on success or a negative value on error.
 */
int _ltfs_populate_lost_found(char partition, tape_block_t part_lastref,
	tape_block_t part_eod, struct ltfs_volume *vol)
{
	int err, ret = 0;
	char *buf;
	bool dcache_enabled, lfdir_descend = false;
	struct tc_position seekpos;
	ssize_t nr;
	char *fname, *fname_path;
	struct dentry *lf_dir, *file, *root = NULL;
	struct extent_info *ext;

	dcache_enabled = dcache_initialized(vol);

	/* create lost and found directory */

	if (dcache_enabled) {
		err = dcache_open("/", &root, vol);
		if (err < 0)
			return ret;
		err = dcache_openat("/", root, LTFS_LOSTANDFOUND_DIR, &lf_dir, vol);
		if (err < 0) {
			dcache_close(root, true, true, vol);
			return err;
		} else if (! lf_dir) {
			err = dcache_create(LTFS_LOSTANDFOUND_DIR, root, vol);
			if (err < 0) {
				dcache_close(root, true, true, vol);
				return err;
			}
			err = dcache_open("/"LTFS_LOSTANDFOUND_DIR, &lf_dir, vol);
			if (err < 0) {
				dcache_close(root, true, true, vol);
				return err;
			}
			ret = -LTFS_NO_DENTRY;
			lfdir_descend = true;
		}
	} else {
		ret = fs_path_lookup("/"LTFS_LOSTANDFOUND_DIR, 0, &lf_dir, vol->index);
		if (ret == -LTFS_NO_DENTRY) {
			lf_dir = fs_allocate_dentry(vol->index->root, LTFS_LOSTANDFOUND_DIR, NULL, true, false, true,
					vol->index);
			if (! lf_dir) {
				ltfsmsg(ALB0097E);
				return -LTFS_NO_MEMORY;
			}
			++lf_dir->numhandles;
		} else if (ret < 0)
			return ret;
	}

	if (ret == -LTFS_NO_DENTRY) {
		get_current_timespec(&lf_dir->creation_time);
		lf_dir->modify_time = lf_dir->creation_time;
		lf_dir->access_time = lf_dir->creation_time;
		lf_dir->change_time = lf_dir->creation_time;
		lf_dir->backup_time = lf_dir->creation_time;
		lf_dir->readonly = true;
		ltfs_set_index_dirty(true, false, vol->index);
	}

	buf = malloc(vol->label->blocksize + LTFS_CRC_SIZE);
	if (! buf) {
		ltfsmsg(ALC0002E, "_ltfs_populate_lost_found: buffer");
		if (dcache_enabled)
			dcache_close(lf_dir, true, lfdir_descend, vol);
		else
			fs_release_dentry(lf_dir);
		return -LTFS_NO_MEMORY;
	}

	/* Seek to first unreferenced block */
	seekpos.partition = ltfs_part_id2num(partition, vol);
	seekpos.block = (part_lastref > 4) ? part_lastref : 4;
	check_err(tape_seek(vol->device, &seekpos), ALB0100E, out_free);

	/* Populate lost and found directory with index partition extents */
	ret = 0;
	while (seekpos.block < part_eod) {
		nr = tape_read(vol->device, buf, vol->label->blocksize, true, vol->kmi_handle);

		if (nr < 0) {
			/* TODO: for some errors (e.g. block too large), it might be possible
			 * to skip this block and continue on */
			break;
		} else if (nr == 0) {
			ltfsmsg(ALB0098W, (unsigned long)seekpos.partition);
		} else {
			/* generate a descriptive-but-probably-not-helpful filename */
			ret = asprintf(&fname_path, "/%s/partition%"PRIu32"_block%"PRIu64"_%zdbytes",
				LTFS_LOSTANDFOUND_DIR, seekpos.partition, seekpos.block, nr);
			if (ret < 0) {
				ltfsmsg(ALC0002E, "_ltfs_populate_lost_found: file name");
				ret = -LTFS_NO_MEMORY;
				goto out_free;
			}
			fname = strstr(&fname_path[1], "/") + 1;

			/* create a file containing this extent */
			ret = dcache_enabled ?
				dcache_open(fname_path, &file, vol) :
				fs_directory_lookup(lf_dir, fname, &file);
			if (ret < 0)
				goto out_free;
			if (! file) {
				if (dcache_enabled) {
					ret = dcache_create(fname, lf_dir, vol);
					if (ret < 0) {
						free(fname_path);
						goto out_free;
					}
					ret = dcache_open(fname_path, &file, vol);
					free(fname_path);
					if (ret < 0) {
						/* Cannot populate lost and found directory: failed to allocate file data */
						ltfsmsg(ALB0099E);
						goto out_free;
					}
				} else {
					file = fs_allocate_dentry(lf_dir, fname, NULL, false, true, true, vol->index);
					free(fname_path);
					if (! file) {
						/* Cannot populate lost and found directory: failed to allocate file data */
						ltfsmsg(ALB0099E);
						ret = -LTFS_NO_MEMORY;
						goto out_free;
					}
				}

				ext = calloc(1, sizeof(struct extent_info));
				if (! ext) {
					ltfsmsg(ALC0002E, "_ltfs_populate_lost_found: extent");
					ret = -LTFS_NO_MEMORY;
					goto out_free;
				}

				acquirewrite_mrsw(&file->contents_lock);
				acquirewrite_mrsw(&file->meta_lock);
				if (! dcache_enabled)
					++file->numhandles;
				get_current_timespec(&file->creation_time);
				file->modify_time = file->creation_time;
				file->access_time = file->creation_time;
				file->change_time = file->creation_time;
				file->backup_time = file->creation_time;
				lf_dir->modify_time = file->creation_time;
				lf_dir->change_time = file->creation_time;

				ltfs_set_index_dirty(true, false, vol->index);
				file->matches_name_criteria = false;
				file->readonly = true;
				file->size = nr;
				file->realsize = nr;

				ext->start.partition = partition;
				ext->start.block = seekpos.block;
				ext->byteoffset = 0;
				ext->bytecount = nr;
				ext->fileoffset = 0;
				TAILQ_INSERT_TAIL(&file->extentlist, ext, list);
				releasewrite_mrsw(&file->contents_lock);

				if (dcache_enabled)
					dcache_close(file, false, true, vol);
				else
					/* file->meta_lock is released by fs_release_dentry_unlocked() */
					fs_release_dentry_unlocked(file);
			} else {
				/* can this happen ?! */
				if (dcache_enabled)
					dcache_close(file, true, true, vol);
				else
					fs_release_dentry(file);
				free(fname_path);
			}
		}

		++seekpos.block;
	}

out_free:
	if (dcache_enabled) {
		if (root)
			dcache_close(root, true, true, vol);
		if (lf_dir)
			dcache_close(lf_dir, true, lfdir_descend, vol);
	} else
		fs_release_dentry(lf_dir);
	free(buf);
	return ret;
}

/**
 * Recover extra (unreferenced) blocks from the tape by creating a "lost and found" directory
 * with one file for each extra extent found at the end of each partition.
 */
int _ltfs_make_lost_found(tape_block_t ip_eod, tape_block_t dp_eod,
	tape_block_t ip_endofidx, tape_block_t dp_endofidx, struct ltfs_volume *vol)
{
	int ret;
	tape_block_t lastblock_d = 0, lastblock_i = 0;

	/* Find last referenced data block on each partition */
	_ltfs_last_ref(vol->index->root, &lastblock_d, &lastblock_i, vol);

	/* Populate the lost and found directory with unreferenced extents */
	if (ip_endofidx < ip_eod) {
		if (lastblock_i >= ip_endofidx)
			ret = _ltfs_populate_lost_found(ltfs_ip_id(vol), lastblock_i + 1, ip_eod, vol);
		else
			ret = _ltfs_populate_lost_found(ltfs_ip_id(vol), ip_endofidx, ip_eod, vol);
		if (ret < 0)
			return ret;
	}

	if (dp_endofidx < dp_eod) {
		if (lastblock_d >= dp_endofidx)
			ret = _ltfs_populate_lost_found(ltfs_dp_id(vol), lastblock_d + 1, dp_eod, vol);
		else
			ret = _ltfs_populate_lost_found(ltfs_dp_id(vol), dp_endofidx, dp_eod, vol);
		if (ret < 0)
			return ret;
	}

	ltfs_set_index_dirty(true, false, vol->index);
	return 0;
}

/**
 * Find the appropriate append address for a partition at which calling ltfs_write_index() will
 * correctly restore consistency to the partition.
 *
 * @param vol The ltfs volume to work on
 * @param partid The partition to examine
 * @param block The starting block of the final index on the partition
 * @param fix allow simple fixes to make the volume consistent?
 * @return 0 if eod is the appropriate append address, >0 for the absolute block address to append
 *         at, <0 on error
 */
static int _ltfs_find_append_blk_after_idx(struct ltfs_volume *vol, char partid, tape_block_t block, bool fix) {
	unsigned int n_fm_after = 0;
	struct tc_position idx_pos;
	struct tc_position final_fm_pos;
	int ret = 0;

	idx_pos.partition = ltfs_part_id2num(partid, vol);
	idx_pos.block = block;
	ret = tape_seek(vol->device, &idx_pos);
	if (ret != 0) {
		if (partid == vol->label->partid_ip)
			ltfsmsg(ALB0025E);
		else {
			ltfsmsg(ALB0022E);
		}
		goto out;
	}
	while(ret == 0) {
		ret = tape_spacefm(vol->device, 1);
		if (ret == 0) {
			tape_update_position(vol->device, &final_fm_pos);
			n_fm_after++;
		} else {
			if (ret != -EDEV_EOD_DETECTED) {
				goto out;
			}
		}
	}
	ret = 0;
	switch (n_fm_after){
	case 0:
	case 1:
		/* Append block does not need to be altered */
		break;
	case 2:
		/* (index | data | ... eod) - unexpected fm after data, possible incomplete index */
		if (fix) {
			ret = final_fm_pos.block-1;
		} else {
			ret = -LTFS_OP_TO_INV;
		}
		break;
	default:
		/* (index | data | ??? | ... eod) - invalid format*/
		ret = -LTFS_OP_TO_INV;
		break;
	}
out:
	return ret;
}

/**
 * Check a volume for physical consistency. This should be called when there is some doubt about
 * the validity of the MAM parameters; it reads index files from both partitions and verifies
 * that everything seems sane. This function does not check the partition labels; use
 * ltfs_read_labels() for that.
 *
 * This function restores the consistency of the cartridge if a simple fix is possible. If it
 * returns an error, ltfsck should be used to perform a more thorough analysis of the problem.
 *
 * @param fix allow simple fixes to make the tape consistent?
 *            Here, simple means writing an additional logically unmodified copy
 *            or copies of an index file already present on the tape. Also
 *            allows truncating incomplete index at the end of the partition.
 * @param deep Allow fancy recovery procedures? In particular, this flag enables recovery in the
 *             case where extra blocks (after the last index file on a partition) are found on the
 *             tape. The nature of this recovery is controlled by the recover_extra flag.
 * @param recover_extra If deep recovery is enabled, place extra blocks in a lost&found directory?
 *                      If this is disabled, the extra blocks will be erased instead.
 * @param vol LTFS volume. If the consistency check succeeds, its index is
 *            populated with the contents of the tape.
 * @return 0 on success or a negative value on error.
 */
int ltfs_check_medium(bool fix, bool deep, bool recover_extra, bool recover_symlink, struct ltfs_volume *vol)
{
	int ret;
	bool dp_have_index = false, ip_have_index = false;
	bool dp_blocks_after, ip_blocks_after;
	bool dp_fm_after, ip_fm_after;
	bool extra_blocks;
	tape_block_t dp_eod, ip_eod, dp_endofidx = 0, ip_endofidx = 0;
	tape_block_t lastblock_d = 0, lastblock_i = 0;
	tape_partition_t ip_num, dp_num;
	struct ltfs_index *dp_index = NULL, *ip_index = NULL;;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	ip_num = ltfs_part_id2num(ltfs_ip_id(vol), vol);
	dp_num = ltfs_part_id2num(ltfs_dp_id(vol), vol);

	/* look for index files */
	check_err(ltfs_seek_index(vol->label->partid_ip, &ip_eod, &ip_endofidx, &ip_fm_after,
		&ip_blocks_after, recover_symlink, vol), ALB0102E, out_unlock);
	ip_have_index = (ret == 0);
	if (ip_have_index) {
		ip_index = vol->index;
		vol->index = NULL;
	}

	check_err(ltfs_seek_index(vol->label->partid_dp, &dp_eod, &dp_endofidx, &dp_fm_after,
		&dp_blocks_after, recover_symlink, vol), ALB0101E, out_unlock);
	dp_have_index = (ret == 0);
	if (dp_have_index) {
		dp_index = vol->index;
		vol->index = NULL;
	}

	/* TODO: print more detailed diagnostic data here */
	if (! ip_have_index && ! dp_have_index) {
		ltfsmsg(ALB0123E);
		ret = -LTFS_NO_INDEX;
		goto out_unlock;
	}

	if (! ip_have_index)
		ltfsmsg(ALB0127I);
	if (! dp_have_index)
		ltfsmsg(ALB0128I);

	/* fill in missing file marks if necessary */
	if (dp_have_index && ! dp_blocks_after && ! dp_fm_after) {
		ltfsmsg(ALB0125I);
		check_err(tape_seek_eod(vol->device, dp_num), ALB0103E, out_unlock);
		check_err(tape_write_filemark(vol->device, 1, true, true, false), ALB0105E, out_unlock);
		dp_fm_after = true;
		++dp_eod;
	}
	if (ip_have_index && ! ip_blocks_after && ! ip_fm_after) {
		ltfsmsg(ALB0126I);
		check_err(tape_seek_eod(vol->device, ip_num), ALB0104E, out_unlock);
		check_err(tape_write_filemark(vol->device, 1, true, true, false), ALB0106E, out_unlock);
		ip_fm_after = true;
		++ip_eod;
	}

	extra_blocks =
		(dp_have_index && dp_blocks_after) || (! dp_have_index && dp_eod != 4) ||
		(ip_have_index && ip_blocks_after) || (! ip_have_index && ip_eod != 4);

	if (! deep && extra_blocks) {
		ltfsmsg(ALB0108E);
		ret = -LTFS_INCONSISTENT;
		goto out_unlock;
	}

	/* Verify sanity of back/self pointers and Decide which index file to use. */
	check_err(_ltfs_check_pointers(ip_index, dp_index, vol), ALB0107E, out_unlock);

	if (! dp_have_index && ! ip_have_index) {
		/* no index file on the tape. set up an empty index. */
		ltfs_index_free(&dp_index);
		ltfs_index_free(&ip_index);
		check_err(ltfs_index_alloc(&vol->index, vol), ALB0113E, out_unlock);
		/* The volume keeps the version its label carries */
		vol->index->write_version = ltfs_index_write_version(vol->label->version, vol->label->version);
		vol->index->version = vol->index->write_version;
		strcpy(vol->index->vol_uuid, vol->label->vol_uuid);
		vol->index->mod_time = vol->label->format_time;
		vol->index->root->creation_time = vol->index->mod_time;
		vol->index->root->change_time = vol->index->mod_time;
		vol->index->root->modify_time = vol->index->mod_time;
		vol->index->root->access_time = vol->index->mod_time;
		vol->index->root->backup_time = vol->index->mod_time;
		ltfs_set_index_dirty(true, false, vol->index);
		ret = 0;

	} else if (! ip_have_index || ! dp_have_index) {
		/* one partition is empty. check extent list for bad references. */
		if (ip_have_index)
			ret = _ltfs_check_extents(ip_index->root, ip_eod, dp_eod, vol);
		else
			ret = _ltfs_check_extents(dp_index->root, ip_eod, dp_eod, vol);
		if (ret == 0) {
			if (dp_index)
				vol->index = dp_index;
			else
				vol->index = ip_index;
			ltfs_set_index_dirty(true, false, vol->index);
		} else
			ltfsmsg(ALB0109E);

	} else {
		/* we have index files on both partitions. return the newer index file. */
		if (ret == 0)
			vol->index = ip_index;
		else { /* ret == 1 */
			vol->index = dp_index;
			ltfs_set_index_dirty(true, false, vol->index);
		}
		ret = 0;
	}
	if (ret < 0)
		goto out_unlock;

	/* Set append position for data partition to end of trailing data. */
	if (dp_have_index && dp_blocks_after) {
		/* Try incremental index recovery before treating extra blocks as stray data */
		if (fix) {
			ret = ltfs_incindex_recovery(dp_endofidx, dp_eod, vol);
			if (ret == 0) {
				/* Successfully applied inc indexes and wrote full index */
				dp_blocks_after = false;
				extra_blocks =
					(ip_have_index && ip_blocks_after) ||
					(! ip_have_index && ip_eod != 4);
				goto skip_dp_extra_blocks;
			} else if (ret < 0) {
				goto out_unlock;
			}
			/* ret == 1: no incremental indexes found — fall through to regular handling */
			ret = 0;
		}
		ret = _ltfs_find_append_blk_after_idx(vol, vol->label->partid_dp, dp_index->selfptr.block, fix);
		if (ret < 0) {
			goto out_unlock;
		} else {
			dp_eod = ret;
			check_err(tape_set_append_position(vol->device, dp_num, dp_eod),
				ALB0110E, out_unlock);
		}
	}
skip_dp_extra_blocks:;

	/* Set append position for index partition to end of trailing data or preceding data */
	if (ip_have_index && ip_blocks_after) {
		ret = _ltfs_find_append_blk_after_idx(vol, vol->label->partid_ip, ip_index->selfptr.block, fix);
		if (ret <0) {
			goto out_unlock;
		} else {
			ip_eod = ret;
			check_err(tape_set_append_position(vol->device, ip_num, ip_eod),
				ALB0110E, out_unlock);
		}
		check_err(tape_set_append_position(vol->device, ip_num, ip_index->selfptr.block - 1),
			ALB0110E, out_unlock);
	}

	/* Recover extra blocks or schedule them to be erased. */
	if (deep && extra_blocks) {
		if (recover_extra) {
			ltfsmsg(ALB0111I);
			ret = _ltfs_make_lost_found(ip_eod, dp_eod, ip_endofidx, dp_endofidx, vol);
			if (ret < 0) {
				ltfsmsg(ALB0112E, ret);
				goto out_unlock;
			}
		} else {
			_ltfs_last_ref(vol->index->root, &lastblock_d, &lastblock_i, vol);

			/* Set index partition append position. */
			if (ip_have_index && ip_blocks_after) {
				if (lastblock_i >= ip_endofidx && lastblock_i < ip_eod) {
					ltfsmsg(ALB0114I);
					check_err(tape_set_append_position(vol->device, ip_num, lastblock_i),
						ALB0117E, out_unlock);
				} else if (lastblock_i < ip_endofidx) {
					ltfsmsg(ALB0114I);
					check_err(tape_set_append_position(vol->device, ip_num,
						ip_index->selfptr.block - 1), ALB0117E, out_unlock);
				}
			} else if (! ip_have_index && ip_eod > 4) {
				ltfsmsg(ALB0114I);
				check_err(tape_set_append_position(vol->device, ip_num, 4), ALB0117E, out_unlock);
			}

			/* Set data partition append position. */
			if (dp_have_index && dp_blocks_after) {
				ltfsmsg(ALB0115I, (unsigned long long)dp_eod);
				check_err(tape_set_append_position(vol->device, dp_num, dp_eod), ALB0116E, out_unlock);
			} else if (! dp_have_index && dp_eod > 4) {
				ltfsmsg(ALB0115I, (unsigned long long)dp_eod);
				check_err(tape_set_append_position(vol->device, dp_num, dp_eod), ALB0116E, out_unlock);
			}
		}

		ltfs_set_index_dirty(true, false, vol->index);
	}

	if (ip_have_index && ! ip_blocks_after)
		vol->ip_index_file_end = true;
	if (dp_have_index && ! dp_blocks_after)
		vol->dp_index_file_end = true;

	/* If necessary, restore consistency by writing index files. */
	if (vol->index->dirty) {
		if (fix) {
			ltfsmsg(ALB0118I);
			/* Check index position written in Date Partition */
			/* The index position must be higher than position located by index */
			lastblock_d = 0;
			lastblock_i = 0;
			_ltfs_last_ref(vol->index->root, &lastblock_d, &lastblock_i, vol);
			if (vol->device->append_pos[dp_num] != 0) {
				if (lastblock_d > vol->device->append_pos[dp_num]) {
					ltfsmsg(ALB0150E, (unsigned long long)lastblock_d, (unsigned long long)vol->device->append_pos[dp_num], dp_num);
					ret = -LTFS_INDEX_INVALID;
					goto out_unlock;
				}
			}
			/* write to data partition if it doesn't end in an index file */
			ltfs_set_commit_message_reason(SYNC_RECOVERY, vol);
			if (! dp_have_index || dp_blocks_after) {
				ltfsmsg(ALB0261I, "DP", vol->index->selfptr.partition, (unsigned long long)vol->index->selfptr.block);
				ret = ltfs_write_index(vol->label->partid_dp, SYNC_RECOVERY, LTFS_FULL_INDEX, vol);
			}
			if (!ret) {
				ltfsmsg(ALB0261I, "IP", vol->index->selfptr.partition, (unsigned long long)vol->index->selfptr.block);
				ltfs_write_index(vol->label->partid_ip, SYNC_RECOVERY, LTFS_FULL_INDEX, vol);
			}
		} else {
			ltfsmsg(ALB0119E);
			ltfsmsg(ALB0120E);
			ret = -LTFS_INCONSISTENT;
		}

	} else {
		ltfsmsg(ALB0121I);
		ltfs_update_cart_coherency(vol);
	}

out_unlock:
	if (ip_have_index && vol->index != ip_index)
		ltfs_index_free(&ip_index);
	if (dp_have_index && vol->index != dp_index)
		ltfs_index_free(&dp_index);

	return ret;
}

/**
 * Write MAM parameters for all complete partitions.
 */
int ltfs_update_cart_coherency(struct ltfs_volume *vol)
{
	uint64_t current_vcr;
	tape_get_volume_change_reference(vol->device, &current_vcr);

	/* If the VCR is invalid, can't use MAM parameters */
	if (current_vcr == 0 || current_vcr == 0xffffffffffffffff)
		return 0;

	if (vol->ip_index_file_end) {
		if (vol->index->selfptr.partition == ltfs_ip_id(vol)) {
			vol->ip_coh.count = vol->index->generation;
			vol->ip_coh.set_id = vol->index->selfptr.block;
		}
		vol->ip_coh.version = 1; /* From PGA2 */
		vol->ip_coh.volume_change_ref = current_vcr;
		if (vol->ip_coh.uuid[0] == '\0')
			strcpy(vol->ip_coh.uuid, vol->label->vol_uuid);
		tape_set_cart_coherency(vol->device, ltfs_part_id2num(ltfs_ip_id(vol), vol),
			&vol->ip_coh);
	}

	if (vol->dp_index_file_end) {
		if (vol->index->selfptr.partition == ltfs_dp_id(vol)) {
			vol->dp_coh.count = vol->index->generation;
			vol->dp_coh.set_id = vol->index->selfptr.block;
		}
		vol->dp_coh.version = 1; /* From PGA2 */
		vol->dp_coh.volume_change_ref = current_vcr;
		if (vol->dp_coh.uuid[0] == '\0')
			strcpy(vol->dp_coh.uuid, vol->label->vol_uuid);
		tape_set_cart_coherency(vol->device, ltfs_part_id2num(ltfs_dp_id(vol), vol),
			&vol->dp_coh);
	}

	return 0;
}

/**
 * Write an index file to the given partition unless that partition already ends in an index file.
 * This function is called for a partition immediately before writing data blocks to the
 * other partition.
 * The caller must hold a write lock on the volume, as well as the device lock.
 * @param partition Partition to write to.
 * @param vol LTFS volume.
 * @return 0 on success or a negative value on error.
 */
int ltfs_write_index_conditional(char partition, struct ltfs_volume *vol)
{
	int ret = 0;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	if (partition == ltfs_ip_id(vol) && ! vol->ip_index_file_end) {
		ltfs_set_commit_message_reason(SYNC_CASCHE_PRESSURE, vol);
		ret = ltfs_write_index(partition, SYNC_CASCHE_PRESSURE, LTFS_FULL_INDEX, vol);
	} else if (partition == ltfs_dp_id(vol) &&
	         (! vol->dp_index_file_end ||
	          (vol->ip_index_file_end && vol->index->selfptr.partition == ltfs_ip_id(vol)))) {
		ltfs_set_commit_message_reason(SYNC_CASCHE_PRESSURE, vol);
		ret = ltfs_write_index(partition, SYNC_CASCHE_PRESSURE, LTFS_FULL_INDEX, vol);
	}

	return ret;
}

int ltfs_split_symlink(struct ltfs_volume *vol)
{
	size_t i, size;
	struct dentry *d, *workd;
	int ret=0;
	char *name, *lfdir, *path, *tok, *next_tok;
	bool basedir=true;
	char value[32];
	ltfs_file_id id;

	if (!iosched_initialized(vol)) {
		return -LTFS_IOSCHED_INIT;
	}

	/* check lost_and_found directory and make if it doesn't exist */
	asprintf( &lfdir, "/%s", LTFS_LOSTANDFOUND_DIR );
	ret = fs_path_lookup(lfdir, 0, &workd, vol->index);
	if ( ret==-LTFS_NO_DENTRY  ) {
		ret = volume_fsops_create( lfdir, true, false, false, &workd, vol);
		if ( ret<0 ) {
			free(lfdir);
			return ret;
		} else {
			basedir=false;
		}
	} else if ( ret<0 ) {
		free(lfdir);
		return ret;
	}
	ret = volume_fsops_close( workd, true, true, true, vol);
	path=strdup(lfdir);

	/* loop for conflicted files */
	for( i=0; i<(vol->index->symerr_count); i++ ){
		d = *(vol->index->symlink_conflict+i);

		ret = fs_dentry_lookup(d, &name);
		if (ret<0) goto out_func;

		tok=strtok( name+1, "/" );
		next_tok=strtok( NULL, "/" );

		/* check directory path and make if it doesn't exist */
		while( next_tok ){
			asprintf( &path, "%s/%s", path, tok );
			if ( basedir ) {
				ret = fs_path_lookup(path, 0, &workd, vol->index);
				if ( ret==-LTFS_NO_DENTRY  )
					basedir=false;
				else if ( ret<0 )
					goto err_out_func;
			}

			if( !basedir ) {
				ret = volume_fsops_create( path, true, false, false, &workd, vol);
				if ( ret<0 )
					goto err_out_func;

			}
			ret = volume_fsops_close( workd, true, true, true, vol);
			tok = next_tok;
			next_tok=strtok( NULL, "/" );
		}

		/* Make filename with path in lost_and_found */
		asprintf( &path, "%s/%s", path, tok);
		ret = fs_path_lookup(path, 0, &workd, vol->index);
		if ( ret == 0 ) {
			/* delete same name old symlink */
			ret = volume_fsops_unlink( path, &id, vol);
			if (ret<0)
				goto err_out_func;
		} else if ( ret != -LTFS_NO_DENTRY )
			goto err_out_func;

		ret = volume_fsops_symlink_path( (const char*)d->target.name, (const char*)path, &id, vol );
		if (ret<0)
			goto err_out_func;

		/* get old file's EA info then store it in the new file*/
		memset( value, 0, sizeof(value));
		ret = xattr_get(d, LTFS_LIVELINK_EA_NAME, value, sizeof(value), vol);
		if (ret>0) {
			size = ret;
			ret = fs_path_lookup(path, 0, &workd, vol->index);
			if (ret<0)
				goto err_out_func;
			ret = xattr_set_mountpoint_length( workd, value, size );
			if (ret<0)
				goto err_out_func;
			ret = xattr_do_remove(d, LTFS_LIVELINK_EA_NAME, true, vol);
			if (ret<0)
				goto err_out_func;
			ret = volume_fsops_close( workd, true, true, true, vol);
			if (ret<0)
				goto err_out_func;
		}

		d->isslink = false;
		free(d->target.name);
		free(name);
		strcpy(path,lfdir);
		basedir=true;
	}
	goto out_func;

err_out_func:
	free(name);
out_func:
	free(lfdir);
	free(path);
	return ret;
}

int ltfs_set_dentry_dirty(struct dentry *d, struct ltfs_volume *vol)
{
	int ret = 0;
	char *full_path = NULL;

	/* A dentry without a parent is no entry of the journal.
	 *  - The root directory: an incremental index always opens with it, and writes its fields
	 *    when it is dirty.
	 *  - A file that is unlinked but still open: it is gone from the tree, and its path would
	 *    be built without the directories it was in. */
	if (!d->dirty && d->parent) {
		ret = ltfs_build_fullpath(&full_path, d);
		if (!ret) {
			incj_modify(full_path, d, vol);
		} else {
			vol->journal_err = true;
		}
	}

	d->dirty = true;

	return ret;
}

/**
 * Find a dentry by UID in the filesystem tree (recursive search)
 * @param uid Object UID to search for
 * @param root Root directory to start search
 * @return dentry pointer or NULL if not found
 */
static struct dentry *_find_dentry_by_uid_recursive(uint64_t uid, struct dentry *root)
{
	struct name_list *entry, *tmp;
	struct dentry *result;

	if (root->uid == uid) {
		return root;
	}

	if (!root->isdir) {
		return NULL;
	}

	/* Search children recursively */
	HASH_ITER(hh, root->child_list, entry, tmp) {
		result = _find_dentry_by_uid_recursive(uid, entry->d);
		if (result) {
			return result;
		}
	}

	return NULL;
}

/**
 * Find a dentry by path in the filesystem tree
 * @param path Full path to the object
 * @param vol LTFS volume
 * @return dentry pointer or NULL if not found
 */
static struct dentry* _find_dentry_by_path(const char *path, struct ltfs_volume *vol)
{
	struct dentry *d;
	int ret;

	if (!path || !vol || !vol->index) {
		return NULL;
	}

	/* Use fs_path_lookup for robust path resolution */
	ret = fs_path_lookup(path, 0, &d, vol->index);
	if (ret < 0) {
		return NULL;
	}

	return d;
}

/**
 * Apply CREATE operation from incremental index
 * @param entry Incremental index entry
 * @param parent_path Parent directory path
 * @param vol LTFS volume
 * @return 0 on success, negative on error
 */
static int _apply_incindex_create(struct incindex_entry *entry,
								  const char *parent_path,
								  struct ltfs_volume *vol)
{
	struct dentry *parent, *new_dentry;
	char *full_path;
	int ret;

	CHECK_ARG_NULL(entry, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(parent_path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	/* Find parent directory */
	parent = _find_dentry_by_path(parent_path, vol);
	if (!parent) {
		ltfsmsg(ALB0169E, parent_path);
		return -LTFS_NO_DENTRY;
	}

	if (!parent->isdir) {
		ltfsmsg(ALB0170E, parent_path);
		return -LTFS_ISDIRECTORY;
	}

	/* Check if object already exists */
	ret = asprintf(&full_path, "%s/%s",
				   strcmp(parent_path, "/") == 0 ? "" : parent_path, entry->name);
	if (ret < 0) {
		ltfsmsg(ALC0002E, "_apply_incindex_create: full path");
		return -LTFS_NO_MEMORY;
	}

	if (_find_dentry_by_path(full_path, vol)) {
		ltfsmsg(ALB0171I, full_path);
		free(full_path);
		return 0; /* Not an error, just skip */
	}

	/* Create new dentry */
	new_dentry = fs_allocate_dentry(parent, entry->name, NULL, entry->is_directory,
									false, true, vol->index);
	if (!new_dentry) {
		ltfsmsg(ALB0172E, entry->name);
		free(full_path);
		return -LTFS_NO_MEMORY;
	}

	/* Set dentry properties */
	new_dentry->uid = entry->uid;
	new_dentry->creation_time = entry->modify_time;
	new_dentry->modify_time = entry->modify_time;
	new_dentry->access_time = entry->modify_time;
	new_dentry->change_time = entry->modify_time;

	/* fs_allocate_dentry already adds the dentry to the parent */

	ltfsmsg(ALX0003I, full_path);
	free(full_path);
	return 0;
}

/**
 * Apply MODIFY operation from incremental index
 * @param entry Incremental index entry
 * @param target_path Target object path
 * @param vol LTFS volume
 * @return 0 on success, negative on error
 */
static int _apply_incindex_modify(struct incindex_entry *entry,
								  const char *target_path,
								  struct ltfs_volume *vol)
{
	struct dentry *target;

	CHECK_ARG_NULL(entry, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(target_path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	/* Find target object by path first */
	target = _find_dentry_by_path(target_path, vol);
	if (!target) {
		/* Try to find by UID if path lookup failed */
		target = _find_dentry_by_uid_recursive(entry->uid, vol->index->root);
		if (!target) {
			ltfsmsg(ALB0173E, target_path);
			return -LTFS_NO_DENTRY;
		}
	}

	/* Verify UID matches */
	if (target->uid != entry->uid) {
		ltfsmsg(ALB0174E, target_path);
		return -LTFS_BAD_ARG;
	}

	/* Update timestamps and mark as dirty */
	target->modify_time = entry->modify_time;
	target->change_time = entry->modify_time;
	target->dirty = true;

	ltfsmsg(ALX0004I, target_path);
	return 0;
}

/**
 * Apply DELETE operation from incremental index
 * @param entry Incremental index entry
 * @param target_path Target object path
 * @param vol LTFS volume
 * @return 0 on success, negative on error
 */
static int _apply_incindex_delete(struct incindex_entry *entry,
								  const char *target_path,
								  struct ltfs_volume *vol)
{
	struct dentry *target, *parent;

	CHECK_ARG_NULL(entry, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(target_path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	/* Find target object */
	target = _find_dentry_by_path(target_path, vol);
	if (!target) {
		ltfsmsg(ALX0005I, target_path);
		return 0; /* Not an error if already deleted */
	}

	/* Verify UID matches if provided */
	if (entry->uid != 0 && target->uid != entry->uid) {
		ltfsmsg(ALB0164W, target_path);
		return 0; /* Don't delete if UIDs don't match */
	}

	parent = target->parent;
	if (!parent) {
		ltfsmsg(ALB0175E, target_path);
		return -LTFS_BAD_ARG;
	}

	/* Remove from parent and release dentry (recursively frees children for directories) */
	fs_release_dentry(target);

	ltfsmsg(ALX0006I, target_path);
	return 0;
}

/**
 * Build full path for incremental index entry
 * @param parent_path Parent directory path
 * @param entry_name Entry name
 * @param full_path Output full path (caller must free)
 * @return 0 on success, negative on error
 */
static int _build_entry_path(const char *parent_path, const char *entry_name, char **full_path)
{
	int ret;

	CHECK_ARG_NULL(parent_path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(entry_name, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(full_path, -LTFS_NULL_ARG);

	if (strcmp(parent_path, "/") == 0) {
		ret = asprintf(full_path, "/%s", entry_name);
	} else {
		ret = asprintf(full_path, "%s/%s", parent_path, entry_name);
	}

	if (ret < 0) {
		ltfsmsg(ALC0002E, "_build_entry_path: path construction");
		return -LTFS_NO_MEMORY;
	}

	return 0;
}

/**
 * Context structure for streaming incremental index processing callback
 */
struct incindex_callback_ctx {
	struct ltfs_volume *vol;        /**< LTFS volume */
	bool apply_changes;              /**< Whether to apply changes */
	int error_count;                 /**< Count of errors encountered */
	int processed_count;             /**< Count of entries processed */
};

/**
 * Callback function for processing each incremental index entry
 * Called by the streaming parser for each entry
 * @param entry The parsed entry
 * @param user_data Context data (struct incindex_callback_ctx*)
 * @return 0 on success, negative on error
 */
static int _process_incindex_entry_callback(struct incindex_entry *entry, void *user_data)
{
	struct incindex_callback_ctx *ctx = (struct incindex_callback_ctx *)user_data;
	char *full_path = NULL;
	int ret = 0;

	if (!entry || !ctx) {
		return -LTFS_NULL_ARG;
	}

	ctx->processed_count++;

	if (!entry->name) {
		ltfsmsg(ALB0166W, ctx->processed_count - 1);
		ctx->error_count++;
		return 0; /* Continue processing */
	}

	/* Build full path for the entry */
	ret = _build_entry_path("/", entry->name, &full_path);
	if (ret < 0) {
		ctx->error_count++;
		return 0; /* Continue processing */
	}

	/* Apply the operation based on entry type if requested */
	if (ctx->apply_changes) {
		if (entry->is_deleted) {
			ret = _apply_incindex_delete(entry, full_path, ctx->vol);
		} else {
			/* Check if object exists to determine CREATE vs MODIFY */
			struct dentry *existing = _find_dentry_by_path(full_path, ctx->vol);
			if (!existing) {
				ret = _apply_incindex_create(entry, "/", ctx->vol);
			} else {
				ret = _apply_incindex_modify(entry, full_path, ctx->vol);
			}
		}

		if (ret < 0) {
			ltfsmsg(ALB0167W, full_path);
			ctx->error_count++;
		}
	}

	free(full_path);
	return 0; /* Continue processing even if there was an error */
}

/**
 * Apply incremental index entries to in-memory filesystem metadata
 * Uses streaming approach to avoid memory limits on number of entries
 * @param incindex_data Buffer containing incremental index XML
 * @param data_size Size of the buffer
 * @param vol LTFS volume with existing metadata
 * @param apply_changes If true, actually apply changes; if false, just validate
 * @return 0 on success, negative on error
 */
int ltfs_apply_incindex_to_memory(const char *incindex_data, size_t data_size,
								  struct ltfs_volume *vol, bool apply_changes)
{
	struct incindex_callback_ctx ctx;
	int entry_count = 0;
	int ret = 0;
	xmlTextReaderPtr reader;
	xmlChar *name;
	int type;
	bool found_contents = false;

	CHECK_ARG_NULL(incindex_data, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	/* Initialize callback context */
	memset(&ctx, 0, sizeof(ctx));
	ctx.vol = vol;
	ctx.apply_changes = apply_changes;
	ctx.error_count = 0;
	ctx.processed_count = 0;

	/* Parse incremental index XML from provided data (already read from tape) */
	reader = xmlReaderForMemory(incindex_data, data_size, NULL, NULL,
								XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (!reader) {
		ltfsmsg(ALX0016E);
		return -LTFS_LIBXML2_FAILURE;
	}

	/* Find root element */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		if (type == XML_READER_TYPE_ELEMENT) {
			name = xmlTextReaderName(reader);
			if (xmlStrcmp(name, BAD_CAST "ltfsincrementalindex") == 0) {
				xmlFree(name);
				break;
			}
			xmlFree(name);
		}
	}

	if (ret != 1) {
		ltfsmsg(ALX0032E);
		xmlFreeTextReader(reader);
		return -LTFS_INDEX_INVALID;
	}

	/* Find contents section */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		if (type == XML_READER_TYPE_ELEMENT) {
			name = xmlTextReaderName(reader);
			if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				found_contents = true;
				xmlFree(name);
				break;
			}
			xmlFree(name);
		}
	}

	if (!found_contents) {
		/* No contents section - empty incremental index */
		xmlFreeTextReader(reader);
		ltfsmsg(ALB0177I);
		return 0;
	}

	/* Acquire volume write lock if applying changes */
	if (apply_changes) {
		acquirewrite_mrsw(&vol->lock);
	}

	/* Parse contents using streaming callback */
	ret = _xml_parse_incindex_contents(reader, _process_incindex_entry_callback,
									   &ctx, &entry_count, vol);
	xmlFreeTextReader(reader);

	/* Release volume lock */
	if (apply_changes) {
		releasewrite_mrsw(&vol->lock);
	}

	if (ret < 0) {
		ltfsmsg(ALB0176E, ret);
		return ret;
	}

	if (entry_count == 0) {
		ltfsmsg(ALB0177I);
		return 0;
	}

	ltfsmsg(ALB0178I, entry_count);

	/* Update index generation and timestamp if changes were applied successfully */
	if (apply_changes && ctx.error_count == 0) {
		vol->index->generation++;
		get_current_timespec(&vol->index->mod_time);
		ltfs_set_index_dirty(false, false, vol->index);
		ltfsmsg(ALB0179I, entry_count);
	}

	if (ctx.error_count > 0) {
		ltfsmsg(ALB0165W, ctx.error_count);
		return -LTFS_LIBXML2_FAILURE;
	}

	return 0;
}

/**
 * Validate incremental index against current filesystem state
 * @param incindex_data Buffer containing incremental index XML
 * @param data_size Size of the buffer
 * @param vol LTFS volume with existing metadata
 * @return 0 if valid, negative on error
 */
int ltfs_validate_incindex(const char *incindex_data, size_t data_size,
						   struct ltfs_volume *vol)
{
	return ltfs_apply_incindex_to_memory(incindex_data, data_size, vol, false);
}

/**
 * Read and apply incremental index from tape to in-memory filesystem metadata
 * Uses streaming approach to avoid memory limits on number of entries
 * @param eod_pos End of data position of the current partition
 * @param vol LTFS volume with existing metadata
 * @param apply_changes If true, actually apply changes; if false, just validate
 * @return 0 on success, LTFS_NO_TRAIL_FM if parsing succeeded but no file mark was encountered,
 *         or a negative value on error.
 */
int ltfs_apply_incindex_from_tape(uint64_t eod_pos, struct ltfs_volume *vol,
								  bool apply_changes)
{
	int entry_count = 0;
	int ret = 0;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	/* Acquire volume write lock */
	acquirewrite_mrsw(&vol->lock);

	if (apply_changes) {
		/* Use the direct recursive apply path: handles extents, nested dirs,
		 * all timestamps — correctly manipulates the dentry tree. */
		ret = xml_apply_incindex_from_tape(eod_pos, &entry_count, vol);
	} else {
		/* Validation path: use the callback-based parser (no tree changes). */
		struct incindex_callback_ctx ctx;
		memset(&ctx, 0, sizeof(ctx));
		ctx.vol = vol;
		ctx.apply_changes = false;
		ret = xml_incindex_from_tape(eod_pos, _process_incindex_entry_callback,
									 &ctx, &entry_count, vol);
		if (ctx.error_count > 0) {
			releasewrite_mrsw(&vol->lock);
			ltfsmsg(ALB0168W, ctx.error_count);
			return -LTFS_LIBXML2_FAILURE;
		}
	}

	releasewrite_mrsw(&vol->lock);

	if (ret < 0) {
		ltfsmsg(ALB0180E, ret);
		return ret;
	}

	if (entry_count == 0) {
		ltfsmsg(ALB0181I);
		return ret;
	}

	ltfsmsg(ALB0182I, entry_count);

	/* Update index generation and timestamp */
	if (apply_changes) {
		acquirewrite_mrsw(&vol->lock);
		vol->index->generation++;
		get_current_timespec(&vol->index->mod_time);
		ltfs_set_index_dirty(false, false, vol->index);
		releasewrite_mrsw(&vol->lock);
		ltfsmsg(ALB0183I, entry_count);
	}

	return ret;
}

/**
 * Validate incremental index from tape against current filesystem state
 * @param eod_pos End of data position of the current partition
 * @param vol LTFS volume with existing metadata
 * @return 0 if valid, LTFS_NO_TRAIL_FM if parsing succeeded but no file mark was encountered,
 *         or a negative value on error.
 */
int ltfs_validate_incindex_from_tape(uint64_t eod_pos, struct ltfs_volume *vol)
{
	return ltfs_apply_incindex_from_tape(eod_pos, vol, false);
}

struct uid_seen {
	uint64_t uid;
	UT_hash_handle hh;
};

static int _ltfs_validate_uids(struct dentry *dir, struct uid_seen **seen, bool report,
							   struct ltfs_volume *vol)
{
	int ret = 0;
	struct name_list *nl, *tmp;
	struct uid_seen *ent;

	HASH_ITER(hh, dir->child_list, nl, tmp) {
		struct dentry *d = nl->d;

		HASH_FIND(hh, *seen, &d->uid, sizeof(d->uid), ent);
		if (ent || d->uid <= 1 || d->uid > vol->index->uid_number) {
			if (report)
				ltfsmsg(ALB0285E, d->name.name, (unsigned long long)d->uid);
			return -LTFS_INDEX_INVALID;
		}

		ent = calloc(1, sizeof(*ent));
		if (! ent) {
			ltfsmsg(ALC0002E, "_ltfs_validate_uids");
			return -LTFS_NO_MEMORY;
		}
		ent->uid = d->uid;
		HASH_ADD(hh, *seen, uid, sizeof(ent->uid), ent);

		if (d->isdir) {
			ret = _ltfs_validate_uids(d, seen, report, vol);
			if (ret < 0)
				return ret;
		}
	}

	return 0;
}

/**
 * Check the invariants of a tree that is about to be written as a full index: the root has
 * UID 1 and every other object has a unique UID that is not above the highest UID of the
 * index. The index parser only enforces a part of them (UID 1 is reserved for the root), so
 * a tree that breaks them can end up on the tape and fail to mount later.
 *
 * @param report log the object that breaks an invariant
 */
static int _ltfs_validate_recovered_tree(bool report, struct ltfs_volume *vol)
{
	int ret;
	struct uid_seen *seen = NULL, *ent, *tmp;

	if (vol->index->root->uid != 1) {
		if (report)
			ltfsmsg(ALB0285E, "/", (unsigned long long)vol->index->root->uid);
		return -LTFS_INDEX_INVALID;
	}

	ret = _ltfs_validate_uids(vol->index->root, &seen, report, vol);

	HASH_ITER(hh, seen, ent, tmp) {
		HASH_DEL(seen, ent);
		free(ent);
	}

	return ret;
}

/**
 * Recover filesystem state by applying incremental indexes found on the data partition
 * after the last full index, then writing a new full index to both partitions.
 *
 * @param dp_full_idx_end Block position just after the last full index's filemark on DP
 * @param dp_eod End of data position on DP
 * @param vol LTFS volume with vol->index already populated from the last full index
 * @return 0 on success, 1 if no incremental indexes were found, or a negative value on error.
 */
int ltfs_incindex_recovery(tape_block_t dp_full_idx_end, tape_block_t dp_eod,
						   struct ltfs_volume *vol)
{
	static const char inc_toptag[] = "<ltfsincrementalindex";
	int ret;
	int inc_count = 0;
	ssize_t nr;
	char *buf = NULL;
	bool tree_was_consistent;
	struct tc_position seek_pos, cur_pos;
	tape_partition_t dp_num;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	dp_num = ltfs_part_id2num(ltfs_dp_id(vol), vol);

	buf = malloc(vol->label->blocksize + LTFS_CRC_SIZE);
	if (! buf) {
		ltfsmsg(ALC0002E, "ltfs_incindex_recovery: buffer");
		return -LTFS_NO_MEMORY;
	}

	tree_was_consistent = (_ltfs_validate_recovered_tree(false, vol) == 0);

	/* Seek to the first block after the last full index's filemark */
	seek_pos.partition = dp_num;
	seek_pos.block = dp_full_idx_end;
	ret = tape_seek(vol->device, &seek_pos);
	if (ret < 0) {
		ltfsmsg(ALB0184E, ret);
		goto out;
	}

	/* Apply all incremental indexes found between the full index and EOD.
	 * Between the full index and each inc index there may be data blocks separated
	 * by filemarks. Index constructs are always preceded by a filemark, so only the first
	 * block of each filemark-delimited section is inspected: data is never handed to the
	 * XML parser.
	 *
	 * The recovery is all or nothing. When an incremental index cannot be applied, or the
	 * resulting tree is not consistent, nothing is written and the volume keeps its last
	 * full index. */
	while (true) {
		ret = tape_get_position(vol->device, &cur_pos);
		if (ret < 0)
			goto out;
		if (cur_pos.block >= dp_eod)
			break;

		nr = tape_read(vol->device, buf, vol->label->blocksize, true, vol->kmi_handle);
		if (nr == 0)
			continue; /* a filemark, the next section starts right here */
		if (nr < 0) {
			/* Cannot tell what this section is, it might be an incremental index */
			ltfsmsg(ALB0284E, (unsigned long long)cur_pos.block, (int)nr);
			ret = (int)nr;
			goto out;
		}
		if (memmem(buf, nr < 512 ? (size_t)nr : 512, inc_toptag, sizeof(inc_toptag) - 1)) {
			/* The XML declaration and top tag always sit at the head of the block */
			ret = tape_seek(vol->device, &cur_pos);
			if (ret < 0)
				goto out;

			ret = ltfs_apply_incindex_from_tape(dp_eod, vol, true);
			if (ret < 0) {
				ltfsmsg(ALB0284E, (unsigned long long)cur_pos.block, ret);
				goto out;
			}

			inc_count++;
			if (ret == LTFS_NO_TRAIL_FM)
				break; /* no trailing filemark — at end of data */
		} else {
			/* Not an inc index (data) — skip to next FM section */
			ret = tape_spacefm(vol->device, 1);
			if (ret < 0)
				break; /* no more filemarks before EOD: trailing data, nothing to apply */
		}
	}
	ret = 0;

	if (inc_count == 0) {
		ltfsmsg(ALB0185I);
		ret = 1;
		goto out;
	}

	/* The recovery must not break a tree that was consistent before. A last full index
	 * that does not hold the invariants itself (written by someone else) is not a reason
	 * to refuse the recovery. */
	if (tree_was_consistent) {
		ret = _ltfs_validate_recovered_tree(true, vol);
		if (ret < 0)
			goto out;
	}

	ltfsmsg(ALB0186I, inc_count);

	/* Write recovered full index to DP (appended after inc indexes) */
	ltfs_set_commit_message_reason(SYNC_RECOVERY, vol);
	ret = ltfs_write_index(vol->label->partid_dp, SYNC_RECOVERY, LTFS_FULL_INDEX, vol);
	if (ret < 0) {
		ltfsmsg(ALB0187E, ret);
		goto out;
	}

	/* Write recovered full index to IP */
	ret = ltfs_write_index(vol->label->partid_ip, SYNC_RECOVERY, LTFS_FULL_INDEX, vol);
	if (ret < 0) {
		ltfsmsg(ALB0188E, ret);
		goto out;
	}

	ltfsmsg(ALB0189I);
	ret = 0;

out:
	free(buf);
	return ret;
}
